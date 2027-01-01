// main.cpp
#include "systems/A0Measurement.h"
#if FASTBEE_BOARD_OSPTEK_4PRO && FASTBEE_OSPTEK_ACCEPTANCE
#include "core/AudioService.h"
#include "screen/ScreenRuntime.h"
#endif
#include "core/FastBeeFramework.h"
#include "core/ChipConfig.h"
#include "core/MemoryBudget.h"
#include "systems/RestartDiagnostics.h"
#include "systems/SystemRebooter.h"
#include "systems/OtaSelfCheck.h"
#include "network/TlsMemory.h"
#include "systems/LoggerSystem.h"
#include <esp_heap_caps.h>
#if FASTBEE_HIWONDER_CAMERA_TRIAL || FASTBEE_JC_V3_APP
#include <esp_log.h>
#endif
#if CONFIG_SOC_BT_SUPPORTED
#include <esp_bt.h>
#endif
#include <esp_chip_info.h>
#if FASTBEE_ROBOT_PROFILE == 5 || FASTBEE_ROBOT_PROFILE == 6
#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <esp_psram.h>
static bool robotSlotReady() {
    uint32_t size = 0;
    if (esp_flash_get_physical_size(nullptr, &size) != ESP_OK || size != (4u << 20)) return false;
#if FASTBEE_ROBOT_PROFILE == 6
    if (!esp_psram_is_initialized() || esp_psram_get_size() != (2u << 20) || !ESP.getFreePsram()) return false;
#else
    // Do not probe uninitialized external RAM on an R0 build.
    if (esp_psram_is_initialized()) return false;
#endif
    const auto* app = esp_ota_get_running_partition();
    const auto* fs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
    const auto* nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    const auto* ota = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, "otadata");
    return app && app->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 &&
           app->address == 0x10000 && app->size == 0x340000 &&
           nvs && nvs->address == 0x9000 && nvs->size == 0x5000 &&
           ota && ota->address == 0xe000 && ota->size == 0x2000 &&
           fs && fs->address == 0x350000 && fs->size == 0x0b0000;
}
#endif
#if FASTBEE_JC_V3_APP
#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <esp_psram.h>
#if FASTBEE_ENABLE_OTA || FASTBEE_ENABLE_OTA_FS || FASTBEE_ENABLE_CAMERA || FASTBEE_ENABLE_VOICE_CHAT
#error "JC factory slot has no OTA, remote camera or voice endpoint"
#endif
static bool jcSlotReady() {
    esp_chip_info_t info{};
    esp_chip_info(&info);
    uint32_t size = 0;
    const auto* app = esp_ota_get_running_partition();
    const auto* nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    const auto* fs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
    return info.model == CHIP_ESP32P4 && info.revision == 302 &&
           esp_flash_get_size(nullptr, &size) == ESP_OK && size == (16U << 20) &&
           esp_psram_get_size() == (32U << 20) &&
           app && app->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY &&
           app->address == 0x20000 && app->size == 0x580000 &&
           nvs && nvs->address == 0x5a0000 && nvs->size == 0x10000 &&
           fs && fs->address == 0x5b0000 && fs->size == 0x170000;
}
#endif
#include <esp_task_wdt.h>
#include <esp_idf_version.h>
#include <exception>
#include <cstdlib>

FastBeeFramework* framework;

// ----------------------------------------------------------------------------
// 覆盖 Arduino-ESP32 框架的 weak 符号：提升 loopTask 栈到 24KB
// 原因：Arduino-ESP32 框架的 main.cpp 被 PlatformIO 预编译为 libFrameworkArduino.a，
//       platformio.ini 里的 -DARDUINO_LOOP_STACK_SIZE 对已编译的 main.o 无效。
//       框架在 cores/esp32/main.cpp 把 getArduinoLoopTaskStackSize() 标记为 __attribute__((weak))，
//       在用户代码里重新实现即可覆盖，真正放大 loopTask 栈。
// 场景：Modbus JSON 模式 registerModbusSubDevices 循环注册多个子设备，
//       每次 addPeripheral -> initHardware -> setupHardware 调用链深，
//       默认 8KB 栈不够 → Double Exception (EXCCAUSE=2, EXCVADDR=0x00fffffc)。
// 24KB 预留足够裕度，以 ~16KB DRAM 换栈溢出防护，值得。
// ----------------------------------------------------------------------------
extern "C++" size_t getArduinoLoopTaskStackSize(void);
size_t getArduinoLoopTaskStackSize(void) {
    return 24 * 1024;  // 24KB (默认 8KB)
}

// 全局异常终止处理器：作为最后防线，防止 uncaught exception → abort()
// 场景：库代码（FS/NVS/ArduinoJson）抛出异常但未被捕获时触发
// 保留 Serial 直出（D5 白名单）：崩溃/异常路径系统状态不可信，不经过
// LoggerSystem（互斥锁/环形缓冲可能已损坏），与 RestartDiagnostics 同策略。
static void fastbee_terminate_handler() {
    Serial.println();
    Serial.println("===== FATAL: Uncaught Exception =====");
    Serial.printf("Free heap: %lu bytes\n", (unsigned long)ESP.getFreeHeap());
    
    // 保存重启前状态快照到 RTC 内存
    RestartDiagnostics::savePreRestartState(
        RestartReason::UNCAUGHT_EXCEPTION,
        "std::terminate() — uncaught exception");
    
    Serial.println("System will reboot in 3 seconds...");
    Serial.println("=====================================");
    Serial.flush();
    delay(3000);
    ESP.restart();
}

void setup() {
#if CHIP_IS_ESP32S3 && ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
    // Production panels enter the ROM bootloader with BOOT + RESET. Ignore
    // host CDC line-state probes so serial discovery cannot reboot the device.
    Serial.enableReboot(false);
#endif
    Serial.begin(115200);
#if FASTBEE_ROBOT_PROFILE == 5 || FASTBEE_ROBOT_PROFILE == 6
    if (!robotSlotReady()) {
        Serial.println("ROBOT_F4_SLOT_REJECTED");
        for (;;) delay(1000);
    }
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL || FASTBEE_JC_V3_APP
    // Route both ROM putc (including ets_printf) and IDF logging to the
    // existing HWCDC queue before any application output. The staged EP1
    // guard covers HWCDC callers, not direct ROM/IDF writes to the FIFO.
    // HWCDC uses this timeout per debug character while a host is attached.
    // Keep a congested debug pipe from consuming the supervisor deadline.
    Serial.setTxTimeoutMs(1);
    Serial.setDebugOutput(true);
    esp_log_set_vprintf([](const char* format, va_list args) -> int {
        return static_cast<int>(Serial.vprintf(format, args));
    });
#endif
#if FASTBEE_JC_V3_APP
    if (!jcSlotReady()) {
        Serial.println("JC_V3_SLOT_REJECTED");
        for (;;) delay(1000);
    }
    Serial.println("JC_V3_SLOT_READY");
#endif
    delay(100);  // 115200 波特率下 100ms 足够输出 ~1150 字节

    // 安装全局异常终止处理器（必须在任何可能抛异常的代码之前）
    std::set_terminate(fastbee_terminate_handler);

    // 释放蓝牙控制器内存（~30KB），BLE配网需要时重启后启用
    // 通过 device.json 的 "bleReserve":true 可保留BT内存
    // ESP32-C6 只有 BLE 无 Classic
    // FASTBEE_ENABLE_BLE=1 时保留 BT 内存供 BLE 配网使用
#if CONFIG_SOC_BT_SUPPORTED && !FASTBEE_ENABLE_BLE
// 芯片 BT 能力差异（经典 BTDM vs 仅 BLE）统一由 ChipConfig.h 提供
#if CHIP_HAS_CLASSIC_BT
    esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);
#else
    esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
#endif
#endif

    // ======== 启动诊断：检测重启原因 ========
    // 必须在 Serial 初始化后尽早调用，输出上次重启的完整诊断信息
    RestartDiagnostics::logBootDiagnostics();

    // OTA 自检：检测是否处于升级后首次启动的待确认状态（尽早启动计时窗口）
    OtaSelfCheck::begin();

    // 启动诊断：输出芯片信息和可用内存，快速判断 PSRAM / 堆是否正常
    // 保留 Serial 直出（D5 白名单）：此段位于 LoggerSystem 初始化之前，且发布构建
    // LOG_INFO 被编译期剔除，迁移会使启动关键诊断在发布固件中丢失。
    Serial.printf("[BOOT] Chip: %s Rev%d\n", ESP.getChipModel(), ESP.getChipRevision());
    Serial.printf("[BOOT] Flash: %luKB, PSRAM: %luKB\n",
                  (unsigned long)(ESP.getFlashChipSize() / 1024),
                  (unsigned long)(ESP.getPsramSize() / 1024));
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    Serial.printf("[BOOT] Cores: %d, Features: WiFi%s%s\n",
                  chip_info.cores,
                  (chip_info.features & CHIP_FEATURE_BT) ? "/BT" : "",
                  (chip_info.features & CHIP_FEATURE_BLE) ? "/BLE" : "");
    Serial.printf("[BOOT] Free heap: %lu bytes\n", (unsigned long)ESP.getFreeHeap());
    Serial.printf("[BOOT] Max alloc: %lu bytes\n", (unsigned long)ESP.getMaxAllocHeap());
#ifdef BOARD_HAS_PSRAM
    const uint32_t psramSize = ESP.getPsramSize();
    const uint32_t psramFree = ESP.getFreePsram();
    const uint32_t psramBlock = ESP.getMaxAllocPsram();
    Serial.printf("[BOOT] PSRAM size: %lu bytes\n", (unsigned long)psramSize);
    Serial.printf("[BOOT] Free PSRAM: %lu bytes\n", (unsigned long)psramFree);
    // 总线或初始化异常时，板卡宏甚至 psramFound() 均不能证明外部堆已注册。
    // IDF 将大于 256 B 的默认分配优先放在 PSRAM，保留内部 DRAM 给任务栈和 DMA。
    if (psramFound() && psramSize > 0 && psramFree > 256 && psramBlock > 256) {
        heap_caps_malloc_extmem_enable(256);
        Serial.println("[BOOT] PSRAM malloc enabled (threshold=256)");
    } else {
        Serial.printf("[BOOT] PSRAM unavailable for threshold=256, largest=%lu\n", (unsigned long)psramBlock);
    }
#else
    Serial.println("[BOOT] PSRAM: disabled (no-PSRAM build)");
#endif

    // 重新配置任务看门狗（Task Watchdog Timer）
    // Install before framework/network startup so MQTT and HTTPS share the
    // same allocator from their first TLS allocation.
    FastBee::TlsMemory::ensureAllocator();
    // ESP-IDF v5 框架默认启用 TWDT（5s超时），AsyncTCP 库内部会调用 esp_task_wdt_reset()
    // 不能 deinit（否则库调用 reset 会报错），只需加大超时防止长操作触发复位
    // 保留 Serial 直出（D5 白名单）：WDT 启动配置位于 LoggerSystem 初始化之前。
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    esp_task_wdt_config_t wdt_cfg = {
        .timeout_ms = 60000,       // 60秒超时（默认5秒太短）
        .idle_core_mask = 0,       // 不监控空闲任务
        .trigger_panic = false     // 超时不触发panic，只打印警告
    };
    esp_err_t err = esp_task_wdt_reconfigure(&wdt_cfg);
    if (err == ESP_OK) {
        Serial.println("[WDT] Task watchdog reconfigured: 60s timeout");
    } else {
        Serial.printf("[WDT] Reconfigure failed (0x%x), deinit fallback\n", err);
        esp_task_wdt_deinit();
    }
#else
    esp_task_wdt_init(60, false);  // false = 不触发 panic
    Serial.println("[WDT] Task watchdog timeout set to 60s");
#endif

    framework = FastBeeFramework::getInstance();

    // 使用 try/catch 包裹初始化，防止库代码异常导致 abort()
    try {
        if (!framework->initialize()) {
#if FASTBEE_JC_V3_APP
            if (framework->jcLocalPanelOnly()) return;
#endif
            LOG_ERROR("[FATAL] Failed to initialize FastBee framework!");
            LOG_ERRORF("[FATAL] Remaining heap: %lu bytes", (unsigned long)ESP.getFreeHeap());
            // OTA 后首次启动即初始化失败：标记新固件无效，由 bootloader 回滚到上一稳定分区
            OtaSelfCheck::markInvalidAndRollback("framework initialize failed");
            while (1) { delay(1000); }
        }
    } catch (const std::bad_alloc& e) {
        // 保留 Serial 直出（D5 白名单）：OOM 路径与 NewOverride 同策略，不经过
        // LoggerSystem（互斥锁/环形缓冲），避免极低内存下二次分配风险。
        Serial.println("[FATAL] Out of memory during initialization!");
        Serial.printf("[FATAL] Free heap: %lu bytes\n", (unsigned long)ESP.getFreeHeap());
        OtaSelfCheck::markInvalidAndRollback("init OOM");
        while (1) { delay(1000); }
    } catch (const std::exception& e) {
        LOG_ERRORF("[FATAL] Exception during init: %s", e.what());
        LOG_ERRORF("[FATAL] Free heap: %lu bytes", (unsigned long)ESP.getFreeHeap());
        OtaSelfCheck::markInvalidAndRollback("init exception");
        while (1) { delay(1000); }
    } catch (...) {
        LOG_ERROR("[FATAL] Unknown exception during initialization!");
        LOG_ERRORF("[FATAL] Free heap: %lu bytes", (unsigned long)ESP.getFreeHeap());
        OtaSelfCheck::markInvalidAndRollback("init unknown exception");
        while (1) { delay(1000); }
    }
}

void loop() {
#if FASTBEE_JC_V3_APP
    if (framework && framework->jcLocalPanelOnly()) {
        delay(25);
        return;
    }
#endif
    // OTA 自检窗口到期后确认新固件有效（非 OTA 后启动时空转）
    OtaSelfCheck::handle();

    // 运行框架主循环（异常保护：捕获非致命异常避免整个设备重启）
    try {
        framework->run();
#if FASTBEE_BOARD_OSPTEK_4PRO && FASTBEE_OSPTEK_ACCEPTANCE
        // Local bring-up only. No credentials, user content, or raw samples.
        static uint32_t checkedAt = 0;
        static unsigned checks = 0;
        static uint32_t sampledAt = 0;
        static const char* lastAudioState = nullptr;
        const uint32_t now = millis();
        if (checks < 90 && now - sampledAt >= 100U) {
            sampledAt = now;
            auto& audio = FastBee::AudioService::instance();
            const char* state = audio.toneState();
            if (state != lastAudioState) {
                lastAudioState = state;
                Serial.printf("[OSPTEST] up=%lu state=%s permit=%u\n",
                              (unsigned long)now, state, audio.micPermitRemainingMs() != 0);
            }
        }
        if (checks < 90 && now - checkedAt >= 4000U) {
            checkedAt = now;
            ++checks;
            auto& screen = FastBee::Screen::ScreenRuntime::instance();
            auto& audio = FastBee::AudioService::instance();
            const auto caps = screen.systemActionCapabilities();
            String reason;
            screen.getLastError(reason);
            const char* error = audio.error();
            Serial.printf("[OSPTEST] up=%lu screen=%u display=%u touch=%u sleep=%u audio=%u state=%s err=%s panel=%.48s internal=%u largest=%u psram=%u\n",
                          (unsigned long)now, screen.running(), caps.displayReady, caps.touchReady, screen.sleeping(),
                          audio.enabled(), audio.toneState(), error ? error : "-", reason.c_str(),
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                          (unsigned)ESP.getFreePsram());
        }
#endif
#if defined(FASTBEE_A0_MEASURE) && FASTBEE_A0_MEASURE
        FastBee::A0::poll();
#endif
    } catch (const std::bad_alloc& e) {
        // 内存分配失败：跳过本周期，让 MemGuard 处理内存恢复
        static unsigned long _badAllocWarn = 0;
        if (millis() - _badAllocWarn > 30000) {
            _badAllocWarn = millis();
            // 保留 Serial 直出（D5 白名单）：OOM 路径不经过 LoggerSystem。
            Serial.printf("[LOOP] bad_alloc caught, heap=%lu — skipping cycle\n",
                          (unsigned long)ESP.getFreeHeap());
        }
    } catch (const std::exception& e) {
        // 标准异常：记录日志并计数，连续异常触发安全重启
        static uint32_t _loopExceptionCount = 0;
        _loopExceptionCount++;
        static unsigned long _excWarn = 0;
        if (millis() - _excWarn > 10000) {
            _excWarn = millis();
            LOG_ERRORF("[LOOP] Exception in run() (#%lu): %s",
                       (unsigned long)_loopExceptionCount, e.what());
        }
        // 连续 10 次异常说明系统性故障，调度安全重启
        if (_loopExceptionCount >= 10 && !SystemRebooter::isScheduled()) {
            LOG_ERROR("[LOOP] 10 consecutive exceptions, scheduling safe reboot");
            SystemRebooter::scheduleReboot("loop_exception_loop", 3000,
                                            RestartReason::UNCAUGHT_EXCEPTION);
        }
    } catch (...) {
        // 未知异常：最危险的情况，立即调度重启
        static uint32_t _unknownExcCount = 0;
        _unknownExcCount++;
        LOG_ERRORF("[LOOP] Unknown exception in run() (#%lu)",
                   (unsigned long)_unknownExcCount);
        if (_unknownExcCount >= 3 && !SystemRebooter::isScheduled()) {
            LOG_ERROR("[LOOP] 3 consecutive unknown exceptions, scheduling reboot");
            SystemRebooter::scheduleReboot("loop_unknown_exception", 3000,
                                            RestartReason::UNCAUGHT_EXCEPTION);
        }
    }
    
// Heap integrity forensics: concurrent HTTP load crashes with DRAM
    // exhaustion signature; validate heap headers every 2s to catch the
    // corruption window (aborts with panic + backtrace when corrupted).
    // 仅在压测/调试时通过 FASTBEE_HEAP_FORENSICS=1 开启，生产环境禁用以节省栈和 CPU。
#if FASTBEE_HEAP_FORENSICS
    {
        static unsigned long _heapCheckAt = 0;
        unsigned long nowMs = millis();
        if (nowMs - _heapCheckAt >= 2000UL) {
            _heapCheckAt = nowMs;
            heap_caps_check_integrity(MALLOC_CAP_8BIT, true);
        }
    }
#else
    // 生产环境堆完整性巡检：每 5 分钟校验一次 DRAM 堆头。
    // 长期运行场景下野指针/越界写可能先破坏堆头再引发随机崩溃，
    // 主动巡检可在破坏扩散前定位并带诊断快照重启（防变砖：重启即自愈）。
    // 单次全量校验耗时数毫秒，5 分钟周期对实时性无感知影响。
    {
        static unsigned long _heapPatrolAt = 0;
        unsigned long nowMs = millis();
        if (nowMs - _heapPatrolAt >= 300000UL) {
            _heapPatrolAt = nowMs;
            if (!heap_caps_check_integrity(MALLOC_CAP_8BIT, true)) {
                ets_printf("[HEAP-PATROL] integrity FAILED: heap corruption detected, rebooting\n");
                RestartDiagnostics::savePreRestartState(
                    RestartReason::HEAP_CORRUPTION, "heap integrity patrol");
                Serial.flush();
                ESP.restart();
            }
        }
    }
#endif

    // 启动稳定后（120s），将 TWDT 升级为 trigger_panic=true
    // 启动阶段允许 WDT 超时仅告警（库初始化可能耗时），稳定后死锁必须触发重启
    static bool _wdtPanicUpgraded = false;
    if (!_wdtPanicUpgraded && millis() > 120000) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
        esp_task_wdt_config_t wdt_cfg_panic = {
            .timeout_ms = 60000,
            .idle_core_mask = 0,
            .trigger_panic = true
        };
        if (esp_task_wdt_reconfigure(&wdt_cfg_panic) == ESP_OK) {
            LOG_INFO("[WDT] Upgraded to trigger_panic=true (stable boot confirmed)");
            _wdtPanicUpgraded = true;
        }
#else
        esp_task_wdt_init(60, true);
        LOG_INFO("[WDT] Upgraded to trigger_panic=true (stable boot confirmed)");
        _wdtPanicUpgraded = true;
#endif
    }

    // 周期性确认 loop 运行
    static unsigned long _loopDbg = 0;
    if (millis() - _loopDbg > 15000) {
        _loopDbg = millis();
        // 与 METRICS dram8 同口径：只统计内部 8-bit DRAM，避免 PSRAM 掩盖内存压力。
        ets_printf("[LOOP-ALIVE] heap=%lu\n", (unsigned long)FastBee::MemoryBudget::dram8Free());
    }
    
    // 让出 CPU 时间，平衡响应和功耗，提升稳定性
    delay(10); 
}
