/**
 * @file RuntimeFeatureManager.cpp
 * @brief 运行时功能配置管理器实现
 *
 * 注册所有 B/C/D 类功能（compiled 字段反映当前编译宏取值），
 * 用户配置持久化于 /config/features.json，驱动侧通过 shouldEnable() 门控。
 */

#include "core/RuntimeFeatureManager.h"
#include "core/ChipConfig.h"
#include "network/FixedJsonField.h"

#include <string.h>
#include <time.h>

#include <LittleFS.h>

#include "core/FeatureBudget.h"
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_WIFI_CSI
#include "network/WifiCsiService.h"
#elif FASTBEE_ENABLE_ESP_NOW
#include "network/EspNowService.h"
#endif
#if FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_SD_AUDIO
#include "core/AudioService.h"
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
#include "screen/SdBackground.h"
#endif
#include "systems/ConfigStorage.h"
#include "systems/ConfigTransaction.h"
#include "systems/LoggerSystem.h"

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

namespace {
constexpr const char* kConfigPath = "/config/features.json";

struct FeatureBundle {
    const char* primary;
    const char* member;
};

// 保留旧键用于配置兼容，但每组只向用户展示 primary。
constexpr FeatureBundle kFeatureBundles[] = {
    {"ruleScript", "commandScript"},
    {"logViewer", "fileLogging"},
};
}  // namespace

namespace FastBee {

// ── 注册与查找 ─────────────────────────────────────────────────────────

bool factoryDefaultEnabled(const RuntimeFeatureManager::FeatureMeta& meta) {
    return meta.compiled && meta.defaultEnabled;
}

void RuntimeFeatureManager::registerFeature(const FeatureMeta& meta) {
    if (count_ >= kMaxFeatures) return;
    FeatureState& st = features_[count_++];
    st.meta = meta;
    st.userEnabled = meta.compiled && meta.defaultEnabled;
    st.explicitlyConfigured = false;
    st.budgetPassed = true;
    st.runtimeDisabled = false;
#if FASTBEE_CUSTOM_FEATURES
    st.runtimeReason = nullptr;
    if (meta.compiled) {
        size_t index = 0;
        for (size_t i = 0; i + 1 < count_; ++i) index += features_[i].meta.compiled;
        if (index < kReasonSlots) st.runtimeReason = reasons_[index];
    }
#endif
    st.clearReason();
    runtimeDegraded_ = false;
}

RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(const char* key) {
    if (!key) return nullptr;
    for (size_t i = 0; i < count_; ++i) {
        if (strcmp(features_[i].meta.key, key) == 0) return &features_[i];
    }
    return nullptr;
}

void RuntimeFeatureManager::cancelRadioTrial() {
#if FASTBEE_ENABLE_WIFI_CSI
    WifiCsiService::cancel();
#elif FASTBEE_ENABLE_ESP_NOW
    EspNowService::cancel();
#endif
}

void RuntimeFeatureManager::setRuntimeDisabled(const char* key, const char* reason) {
    auto* feature = findFeature(key);
    if (!feature) return;
#if FASTBEE_CUSTOM_FEATURES
    if (!feature->meta.compiled) return;
#endif
    feature->runtimeDisabled = true;
#if FASTBEE_ENABLE_SD_BACKGROUND
    if (!strcmp(key, "sdBackground") || !strcmp(key, "screenPanel"))
        FastBee::Screen::SdBackground::requestStop();
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    if (!strcmp(key, "sdAudio")) AudioService::instance().stopSdPlayback();
#endif
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    if (isRadioTrial(key) || !strcmp(key, "webServer")) cancelRadioTrial();
#endif
#if FASTBEE_ENABLE_AUDIO
    if (!strcmp(key, "audio")) AudioService::instance().setSuspended(true);
#if FASTBEE_ENABLE_VOICE_CHAT
    if (!strcmp(key, "voiceChat")) AudioService::instance().configureVoice(false);
#endif
#endif
    feature->clearReason();
    char* destination = feature->runtimeReason;
    if (destination && reason && reason[0] != '\0') {
        strncpy(destination, reason, kReasonBytes - 1);
        destination[kReasonBytes - 1] = '\0';
    }
    runtimeDegraded_ = true;
}

void RuntimeFeatureManager::clearRuntimeDisabled(const char* key) {
    auto* feature = findFeature(key);
    if (!feature) return;
    feature->runtimeDisabled = false;
#if FASTBEE_ENABLE_AUDIO
    if (!strcmp(key, "audio")) {
#if FASTBEE_BOARD_JC1060P470C && !FASTBEE_JC_V3_APP
        AudioService::instance().setSuspended(true);
#else
        AudioService::instance().setSuspended(!feature->budgetPassed);
#endif
    }
#if FASTBEE_ENABLE_VOICE_CHAT
    if (!strcmp(key, "voiceChat")) AudioService::instance().configureVoice(shouldEnable(key));
#endif
#endif
    feature->clearReason();
    runtimeDegraded_ = false;
    for (size_t i = 0; i < count_; ++i) {
        if (features_[i].runtimeDisabled) {
            runtimeDegraded_ = true;
            break;
        }
    }
}

bool RuntimeFeatureManager::isRuntimeDisabled(const char* key) const {
    const auto* feature = findFeature(key);
    return feature && feature->runtimeDisabled;
}

const char* RuntimeFeatureManager::runtimeDisableReason(const char* key) const {
    const auto* feature = findFeature(key);
    return feature ? feature->runtimeReason : nullptr;
}

const RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(const char* key) const {
    if (!key) return nullptr;
    for (size_t i = 0; i < count_; ++i) {
        if (strcmp(features_[i].meta.key, key) == 0) return &features_[i];
    }
    return nullptr;
}

// ── 功能注册表（A/B/C/D 类全量注册，compiled 由编译宏决定）────────────────

void RuntimeFeatureManager::generateDefaults() {
    count_ = 0;
    dormantExtensions_ = dormantEnabled_ = 0;

    // 出厂默认策略：webServer 默认启用（管理入口），mDNS 仅在 PSRAM 构建默认启用，
    // 其余功能 defaultEnabled=false。用户可按需在功能配置页调整，已有显式配置不受影响。
    // webServer 在 STA 生产模式下禁用时跳过启动（AP 配置模式豁免，避免失去配置入口）；
    // mDNS 开关与网络模式无关，任何模式下均可启停；两者均支持通过外设执行规则
    // （ACTION_FEATURE_ENABLE/DISABLE，MQTT/GPIO 触发）动态切换并自动重启生效。

    // ═══ A 类: 核心 Web 服务（默认启用，可在功能配置页禁用省内存）═══
    registerFeature({"webServer", "Web 服务 (HTTP/API)", "network", 60, 36864,
                     FASTBEE_ENABLE_WEB_SERVER != 0, true,
                     "AsyncWebServer + routes (~35KB DRAM)", nullptr, 30, false, true});
    registerFeature({"mdns", "mDNS 发现 (.local)", "network", 5, 8192,
                     FASTBEE_ENABLE_MDNS != 0, FASTBEE_USE_PSRAM != 0,
                     "mode-independent switch", nullptr, 8});

    // ═══ B 类：常用外设（出厂默认禁用，按需启用）═══
    registerFeature({"lcd", "OLED/LCD 显示屏", "peripheral", 20, 1200,
                     FASTBEE_ENABLE_LCD != 0, false,
                     "I2C SSD1306/SH1106", nullptr, 19, false, true});
    registerFeature({"neopixel", "NeoPixel LED", "peripheral", 12, 212,
                     FASTBEE_ENABLE_NEOPIXEL != 0, false,
                     "GPIO (WS2812)", nullptr, 18, false, true});
    registerFeature({"sevenSegment", "TM1637 七段数码管", "peripheral", 3, 32,
                     FASTBEE_ENABLE_SEVEN_SEGMENT != 0, false,
                     "GPIO (2-wire)", nullptr, 0, false, true});
    registerFeature({"ds18b20", "DS18B20 温度传感器", "peripheral", 5, 100,
                     (FASTBEE_ENABLE_SENSOR_DRIVER != 0 && FASTBEE_ENABLE_DS18B20 != 0), false,
                     "OneWire 数据引脚 + 外部上拉", nullptr, 0, false, true});
#if FASTBEE_MODBUS_SLAVE_ENABLE
    registerFeature({"modbus", "Modbus RTU 总开关", "protocol", 20, 1024,
#else
    registerFeature({"modbus", "Modbus 主站", "protocol", 20, 1024,
#endif
                     FASTBEE_ENABLE_MODBUS != 0, false,
                     "UART/RS485", nullptr, 20, true, true});
    registerFeature({"ruleScript", "规则引擎（含命令脚本）", "system", 8, 2048,
                     FASTBEE_ENABLE_RULE_SCRIPT != 0, false,
                     nullptr, nullptr, 22, true});

    // ═══ C 类：高级外设与系统功能（出厂默认禁用）═══
    registerFeature({"lcdGb2312", "GB2312 中文字库", "peripheral", 248, 0,
                     FASTBEE_ENABLE_LCD_GB2312 != 0, false,
                     nullptr, "lcd", 0});
    registerFeature({"irRemote", "红外遥控", "peripheral", 8, 300,
                     FASTBEE_ENABLE_IR_REMOTE != 0, false,
                     "IR receiver + GPIO", nullptr, 25, true, true});
    registerFeature({"rfid", "RFID MFRC522", "peripheral", 12, 200,
                     FASTBEE_ENABLE_RFID != 0, false,
                     "SPI MFRC522", nullptr, 24, true, true});
    registerFeature({"ioExpander", "通用 IO 扩展器", "peripheral", 6, 1024,
                     FASTBEE_ENABLE_IO_EXPANDER != 0, false,
                     "I2C PCF8574/MCP23017 · 按父设备共享实例（估算）", nullptr, 12, false, true});
    registerFeature({"i2cSensors", "I2C 传感器采集", "peripheral", 15, 500,
                     FASTBEE_ENABLE_I2C_SENSORS != 0, false,
                     "I2C 温湿度/光照/气压/姿态/电压电流功率 · 按需采样", nullptr, 23, true, true});
    registerFeature({"rfLearn", "433MHz RF 学习", "peripheral", 4, 300,
                     FASTBEE_ENABLE_RF_LEARN != 0, false,
                     "RF receiver + GPIO", nullptr, 12, false, true});
    registerFeature({"ds1302", "DS1302 RTC", "peripheral", 2, 100,
                     FASTBEE_ENABLE_DS1302 != 0, false,
                     "3-wire (CE/IO/SCLK)", nullptr, 0, false, true});
    registerFeature({"lcd1602", "LCD1602 字符屏", "peripheral", 3, 100,
                     FASTBEE_ENABLE_LCD1602 != 0, false,
                     "I2C PCF8574", nullptr, 0, false, true});
    // commandScript 是规则引擎的附属能力，不再作为独立用户功能展示。
    registerFeature({"commandScript", nullptr, "system", 3, 500,
                     FASTBEE_ENABLE_COMMAND_SCRIPT != 0, false,
                     nullptr, "ruleScript", 20, true});
    // MQTTS 随 MQTT 栈编入（mbedtls 已链接，Flash 增量为 0）；RAM 为 TLS
    // 握手实测 ~42KB（16KB in + 16KB out + ~10KB 上下文），无 PSRAM 时
    // 准入需 ~52KB 空闲（MemoryBudget::MQTTS_NO_PSRAM_MIN_DRAM_FREE）。
    // 出厂默认禁用：scheme=mqtts 的用户需在功能配置页手动启用。
    registerFeature({"mqtts", "MQTTS (加密传输)", "protocol", 0, 43008,
                     FASTBEE_ENABLE_MQTT != 0, false,
                     "TLS handshake ~42KB DRAM (~52KB without PSRAM)", nullptr, 45, false, true});
    registerFeature({"deviceControl", "设备大屏", "system", 27, 0,
                     FASTBEE_ENABLE_DEVICE_CONTROL != 0, false,
                     "No resident device RAM; browser assets streamed; API heap is transient/on-demand", nullptr, 0});
#if FASTBEE_JC_P4_DISPLAY
    registerFeature({"screenPanel", "设备屏幕", "peripheral", 80, 1318912,
                     FASTBEE_ENABLE_SCREEN_PANEL != 0, false,
                     "JC 待核验。估算含 DMA PSRAM 单帧 1228800 B、16 行条带 32768 B、快照与内部任务栈",
                     nullptr, 20, false});
#else
    registerFeature({"screenPanel", "设备屏幕", "peripheral", 80, 69632,
                     FASTBEE_ENABLE_SCREEN_PANEL != 0, false,
                     "SPI display + optional I2C touch; ~48KB snapshot and stripe prefer PSRAM; 8KB task stack remains internal",
                     nullptr, 20, false});
#endif
    registerFeature({"ota", "OTA 固件升级", "system", 10, 1024,
                     FASTBEE_ENABLE_OTA != 0, false,
                     "Dual partition + LittleFS support", nullptr, 20, false, true});
    // Preserve the legacy key/intent; no filesystem OTA writer is implemented.
    // FASTBEE_ENABLE_OTA_FS remains a partition/release declaration, not support.
    registerFeature(FeatureMeta{"otaFs", nullptr, "system", 3, 500,
                     false, false,
                     nullptr, "ota", 0, false});
    registerFeature({"logViewer", "设备日志", "system", 4,
                     static_cast<uint32_t>(LoggerSystem::recentLogOptionalBytes()),
                     FASTBEE_ENABLE_LOG_VIEWER != 0, false,
                     "32 recent lines allocated on demand; 8 critical lines remain resident", nullptr, 0});
    // fileLogging 与日志查看器共用一个用户开关，仍保留独立运行态供内存保护降级。
    registerFeature({"fileLogging", nullptr, "system", 3,
                     static_cast<uint32_t>(LoggerSystem::fileLoggingBudgetBytes()),
                     FASTBEE_ENABLE_FILE_LOGGING != 0, false,
                     nullptr, "logViewer", 0});
    registerFeature({"userAdmin", "多用户管理", "system", 5, 500,
                     FASTBEE_ENABLE_USER_ADMIN != 0, false,
                     nullptr, nullptr, 0});

    // ═══ D 类：网络扩展（出厂默认禁用，以太网/4G 需按硬件配置手动启用）═══
#if FASTBEE_ENABLE_BLE
    registerFeature({"ble", "蓝牙配网（限时）", "network", 512, 65536,
                     FASTBEE_ENABLE_BLE != 0, false,
                     "S3 专用定制，登录后手动启动，手机需完成安全配对", "webServer", 104, false, true});
#else
    registerFeature({"ble", "BLE Bluetooth", "network", 80, 10240,
                     FASTBEE_ENABLE_BLE != 0, false,
                     "NimBLE-Arduino", nullptr, 35, false, true});
#endif
    registerFeature({"ethernet", "以太网 W5500", "network", 8, 2048,
                     FASTBEE_ENABLE_ETHERNET != 0, false,
                     "SPI W5500", nullptr, 15, false, true});
    registerFeature({"cellular", "4G Cellular", "network", 15, 4096,
                     FASTBEE_ENABLE_CELLULAR != 0, false,
                     "UART2 EC801E-CN", nullptr, 30, false, true});
    // Append options so existing snapshot bit positions remain stable.
    registerFeature({"audio", "音频播放与采集", "peripheral", 0, 16384,
                     FASTBEE_ENABLE_AUDIO != 0, false,
#if FASTBEE_BOARD_JC1060P470C && !FASTBEE_JC_V3_APP
                     "JC 离线编译。ES8311 与功放极性待核验，禁止采录和播放", nullptr, 32, false});
#else
                     "ES8311 本地录放，麦克风仅由屏幕短时授权", nullptr, 32, false});
#endif
    registerFeature({"voiceChat", "AI 语音助手", "system", 0, 16384,
                     FASTBEE_ENABLE_VOICE_CHAT != 0, false,
                     "复用企业配对，实屏按住说话、松开发送", "audio", 0, true});
#if FASTBEE_JC_V3_GB
    // Board estimate. CSI and H.264 resources are admitted separately at play time.
    registerFeature({"jcGb", "国标接入", "protocol", 160, 20480, true, false,
                     "仅可信局域网，平台点播时摄像头开启，可在大屏停止", "screenPanel", 80, true});
#endif
#if FASTBEE_ENABLE_CAMERA
    registerFeature({"camera", "摄像头", "peripheral", FASTBEE_CAMERA_FLASH_KB,
                     FASTBEE_CAMERA_RAM_BYTES, true, false,
                     "需绑定已验证的摄像头插槽，布防后无人观看也会采集",
                     nullptr, FASTBEE_CAMERA_MIN_DRAM_KB, false});
#endif
#if FASTBEE_ENABLE_WIFI_CSI
    // Trial ceilings, not measurements. Admission alone never starts a capture.
    registerFeature({"wifiCsi", "WiFi 感知（试验）", "network", 96, 16384,
                     true, false, "S3-F16R8 连接自有 WiFi，需在网络页单独确认", "webServer", 48, true});
#elif FASTBEE_ENABLE_ESP_NOW
    registerFeature({"espNow", "ESP-NOW 只读接收（试验）", "network", 32, 8192,
                     true, false, "S3-F16R8 需连接 WiFi（STA），通过本地 USB 临时配对", "webServer", 48, true});
#endif
    // Estimated envelopes. The 30 factory slots leave two available.
#if FASTBEE_EXT_PROTOCOL || FASTBEE_EXT_MEDIA
    static_assert(30 + FASTBEE_MODBUS_SLAVE_ENABLE + FASTBEE_ENABLE_UART_FRAMES +
                  FASTBEE_ENABLE_LORA_UART + FASTBEE_ENABLE_SD_BACKGROUND + FASTBEE_ENABLE_SD_AUDIO
                  <= kMaxFeatures, "feature registry overflow");
#endif
#if FASTBEE_MODBUS_SLAVE_ENABLE
    registerFeature({"modbusSlave", "Modbus RTU 从站（只读）", "protocol", 24, 4096, true, false,
                     "独占 RS485 串口，须绑定采样源并切换为从站", "modbus", 40, false, true});
#endif
#if FASTBEE_ENABLE_UART_FRAMES
    registerFeature({"uartFrames", "自定义串口帧", "protocol", 16, 8192, true, false,
                     "独占已配置的 UART，限制接收帧长及处理时间", nullptr, 36, false, true});
#endif
#if FASTBEE_ENABLE_LORA_UART
    registerFeature({"loraUart", "LoRa 串口接收", "protocol", 8, 2048, true, false,
                     "外接透明传输模块，单节点 T1 温度帧", "uartFrames", 40, false, true});
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
    registerFeature({"sdBackground", "SD 卡屏幕背景", "peripheral", 16, 9216, true, false,
                     "须挂载 SD 卡并预留整帧 PSRAM", "screenPanel", 52});
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    registerFeature({"sdAudio", "SD 卡 WAV 播放", "peripheral", 32, 16384, true, false,
                     "须挂载 SD 卡和显式指定 I²S 输出", nullptr, 52});
#endif
#if FASTBEE_ENABLE_ROBOT_CONSOLE
    // Keep the local drivers independent of network and Agent availability.
    // The console owns the remaining slots, the read-only preview owns none.
#if FASTBEE_ENABLE_CAMERA || FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW || FASTBEE_EXT_PROTOCOL || FASTBEE_EXT_MEDIA
#error "Robot console requires dedicated optional feature slots"
#endif
    registerFeature({"robot", "机器人", "peripheral", 64, 20480, true, false,
                     "按板卡和实例配置。启用不授权运动，传感器另核预算", nullptr, 45, false, true});
#if FASTBEE_ENABLE_MICRO_ROS
    registerFeature({"microRos", "micro-ROS", "protocol", 512, 65536, true, false,
#if FASTBEE_ENABLE_MICRO_ROS_UDP
                     "需连接 STA 并配置 Agent 和话题", "robot", 109, true, true});
#else
                     "需独占串口并配置 Agent 和话题", "robot", 109, false, true});
#endif
#endif
#elif FASTBEE_ENABLE_MICRO_ROS
#error "micro-ROS requires a robot console"
#endif
}

bool RuntimeFeatureManager::mergeLegacyFeatureBundles() {
    bool changed = false;
    for (const auto& bundle : kFeatureBundles) {
        auto* primary = findFeature(bundle.primary);
        auto* member = findFeature(bundle.member);
        if (!primary || !member || !primary->meta.compiled || !member->meta.compiled) continue;

        const bool enabled = primary->userEnabled || member->userEnabled;
        const bool explicitlyConfigured =
            primary->explicitlyConfigured || member->explicitlyConfigured;
        if (primary->userEnabled != enabled ||
            primary->explicitlyConfigured != explicitlyConfigured) {
            changed = true;
        }
        primary->userEnabled = enabled;
        primary->explicitlyConfigured = explicitlyConfigured;
    }
    return changed;
}

bool RuntimeFeatureManager::applyDependencyRules() {
    const auto before = captureUserConfig();
    auto next = before;
    normalizeDependencies(next);
    if (next.enabledMask == before.enabledMask && next.explicitMask == before.explicitMask) return false;
    return restoreUserConfig(next);
}

void RuntimeFeatureManager::normalizeDependencies(UserConfigSnapshot& state) const {
    for (size_t i = 0; i < count_; ++i) {
        if (features_[i].meta.dependsOn) {
            const auto* parent = findFeature(features_[i].meta.dependsOn);
            // Keep dormant choices intact across smaller builds. A trimmed
            // dependency still denies admission until it is compiled again.
            if (!parent || !parent->meta.compiled || !features_[i].meta.compiled) continue;

            // 无显示名称表示内部附属能力（otaFs、commandScript、fileLogging），
            // 其用户期望状态必须与页面上唯一可见的父功能保持一致。
            const size_t index = parent - features_;
            if (!features_[i].meta.displayName) {
                state.set(i, state.enabled(index), state.isExplicit(index));
            } else if (!state.enabled(index)) {
                state.set(i, false, state.isExplicit(i));
            }
        }
    }
}

void RuntimeFeatureManager::syncBudgetState() {
    auto& budgetReg = FeatureBudgetRegistry::instance();
    for (size_t i = 0; i < count_; ++i) {
        features_[i].budgetPassed = !budgetReg.isDenied(features_[i].meta.key);
    }
#if FASTBEE_ENABLE_SD_BACKGROUND
    const auto* background = findFeature("sdBackground");
    if (!background || strcmp(admissionState(*background), "admitted") != 0)
        FastBee::Screen::SdBackground::requestStop();
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    const auto* playback = findFeature("sdAudio");
    if (!playback || strcmp(admissionState(*playback), "admitted") != 0)
        AudioService::instance().stopSdPlayback();
#endif
#if FASTBEE_ENABLE_AUDIO
#if FASTBEE_BOARD_JC1060P470C && !FASTBEE_JC_V3_APP
    AudioService::instance().setSuspended(true);
#else
    const auto* audio = findFeature("audio");
    AudioService::instance().setSuspended(!audio || !audio->meta.compiled ||
                                           !audio->budgetPassed || audio->runtimeDisabled);
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    if (loaded_) AudioService::instance().configureVoice(shouldEnable("voiceChat") && shouldEnable("audio"));
#endif
#endif
}

// ── 配置加载 / 保存 ────────────────────────────────────────────────────

namespace {
constexpr const char* optionalKeys[]{
    "modbusSlave", "uartFrames", "loraUart", "sdBackground", "sdAudio",
#if FASTBEE_ENABLE_ROBOT_CONSOLE || (CHIP_IS_ESP32S3 && CHIP_HAS_EXPLICIT_TARGET)
    // Preserve local choices across S3 image changes without registering
    // trimmed features or expanding the runtime registry.
    "robot", "microRos",
#endif
};
static_assert(sizeof(optionalKeys) / sizeof(*optionalKeys) <= 8, "dormant feature mask overflow");
uint8_t optionalBit(const char* key) {
    for (size_t i = 0; i < sizeof(optionalKeys) / sizeof(*optionalKeys); ++i)
        if (!strcmp(key, optionalKeys[i])) return uint8_t(1U << i);
    return 0;
}
}

bool RuntimeFeatureManager::isLocalExtension(const char* key) {
    return key && (!strcmp(key, "ble") || optionalBit(key));
}

bool RuntimeFeatureManager::matchesDormantExtensionChoice(const char* key, bool enabled) const {
    const auto bit = key ? optionalBit(key) : 0;
    return (dormantExtensions_ & bit) && bool(dormantEnabled_ & bit) == enabled;
}

void RuntimeFeatureManager::buildConfigDoc(JsonDocument& doc, const UserConfigSnapshot& state) const {
    doc["version"] = 1;
    time_t now = time(nullptr);
    if (now > 1577836800) {  // NTP 已同步时才写入时间戳
        char ts[24];
        struct tm tmv;
#if defined(ESP_PLATFORM)
        gmtime_r(&now, &tmv);
#else
        tmv = *gmtime(&now);
#endif
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tmv);
        doc["updatedAt"] = ts;
    }
    JsonObject features = doc["features"].to<JsonObject>();
    
    // 保存完整的用户期望状态。配置导出、Web 功能页和 LittleFS 文件因而
    // 使用同一份可读快照；运行期预算/自动降级状态仍只通过状态 API 暴露，
    // 不会覆盖用户选择。
    for (size_t i = 0; i < count_; ++i) {
        // Leave a legacy slot absent while the network file is unavailable.
        if (!state.isExplicit(i) && !strcmp(features_[i].meta.key, "mdns")) continue;
        JsonObject entry = features[features_[i].meta.key].to<JsonObject>();
        entry["enabled"] = state.enabled(i);
    }
#if !FASTBEE_ENABLE_CAMERA
    // A firmware without a camera slot must not erase a prior local choice
    // when saving an unrelated option. Never register or activate the slot.
    if (savedCameraIntent_ >= 0) features["camera"]["enabled"] = savedCameraIntent_ != 0;
#endif
#if !FASTBEE_ENABLE_WIFI_CSI
    if (savedWifiCsiIntent_ >= 0) features["wifiCsi"]["enabled"] = savedWifiCsiIntent_ != 0;
#endif
#if !FASTBEE_ENABLE_ESP_NOW
    if (savedEspNowIntent_ >= 0) features["espNow"]["enabled"] = savedEspNowIntent_ != 0;
#endif
    for (size_t i = 0; i < sizeof(optionalKeys) / sizeof(*optionalKeys); ++i) {
        const uint8_t bit = 1U << i;
        if (dormantExtensions_ & bit) features[optionalKeys[i]]["enabled"] = bool(dormantEnabled_ & bit);
    }
}

bool RuntimeFeatureManager::saveConfig(const JsonDocument& doc) {
    const bool saved = ConfigStorage::getInstance().saveJSONConfig(kConfigPath, doc);
    if (saved) LOGGER.info("[FeatureCfg] Config saved successfully");
    else LOGGER.error("[FeatureCfg] Failed to save verified config and backup");
    return saved;
}

bool RuntimeFeatureManager::saveCurrentConfig() {
    return saveUserConfig(captureUserConfig());
}

bool RuntimeFeatureManager::saveUserConfig(const UserConfigSnapshot& state) {
    if (configReadBlocked_) return false;
    JsonDocument doc;
    buildConfigDoc(doc, state);
    if (doc.overflowed()) return false;
    if (saveConfig(doc)) return true;
    // 写入失败: 重试一次（计划 5.7 文件保护机制）
    LOGGER.warning("[FeatureCfg] Config save failed, retrying once");
    return saveConfig(doc);
}

void RuntimeFeatureManager::latchBootFeatures() {
    if (bootFeaturesLatched_) {
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
        retainExtensionPermits(captureUserConfig().enabledMask);
#endif
        return;
    }
    bootEnabledMask_ = captureUserConfig().enabledMask;
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
    extensionPermits_.store(bootEnabledMask_);
#endif
    bootFeaturesLatched_ = true;
}

bool RuntimeFeatureManager::hasPendingRestart() const {
    for (size_t i = 0; i < count_; ++i) {
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
        if (pendingRestart(i)) return true;
#else
        const auto& st = features_[i];
        if (st.meta.compiled && st.meta.requiresRestart &&
            st.userEnabled != bootEnabled(i)) return true;
#endif
    }
    return false;
}

bool RuntimeFeatureManager::loadConfig() {
    // A configuration reload cannot carry over a previous local confirmation.
    if (loaded_) cancelRadioTrial();
    JsonDocument doc;
    const auto result = ConfigStorage::getInstance().loadJSONConfigChecked(kConfigPath, doc);
    configReadBlocked_ = result == ConfigStorage::JsonLoad::Unavailable;
    if (configReadBlocked_) {
        LOGGER.warning("[FeatureCfg] Config temporarily unreadable, automatic writes blocked");
        if (!loaded_) {
            generateDefaults();
            loaded_ = true;
            syncBudgetState();
            applyDependencyRules();
        }
        latchBootFeatures();
        return false;
    }
    generateDefaults();
    if (result != ConfigStorage::JsonLoad::Ok) {
        if (result == ConfigStorage::JsonLoad::Invalid) {
            LOGGER.warning("[FeatureCfg] Primary and backup JSON invalid, repairing safe defaults");
            loaded_ = true;
            syncBudgetState();
            applyDependencyRules();
            // The status API must never diverge from the persisted feature
            // snapshot. Both stored generations are already unusable, so
            // rebuild the complete factory document and discard corrupt
            // history instead of leaving an empty/broken file on LittleFS.
            if (!resetToDefaults()) {
                LOGGER.error("[FeatureCfg] Safe defaults active in memory but config repair failed");
            }
            latchBootFeatures();
            return false;
        }
        // A missing feature file can also be an upgrade from network.json
        // or NVS. Leave mDNS implicit until NetworkManager loads that source.
        // Explicit factory reset still writes a complete authoritative snapshot.
        LOGGER.info("[FeatureCfg] No config file, generating defaults");
        loaded_ = true;
        savedCameraIntent_ = -1;
        savedWifiCsiIntent_ = -1;
        savedEspNowIntent_ = -1;
#if FASTBEE_ENABLE_AUDIO
        AudioService::instance().configure(false);
#endif
        syncBudgetState();
        applyDependencyRules();
        if (!saveCurrentConfig()) {
            LOGGER.error("[FeatureCfg] Initial config save failed; registered defaults remain active");
        }
        latchBootFeatures();
        return true;
    }

    // 用文件中的值覆盖默认配置。旧版允许只保存少量覆盖项；缺失项继续
    // 使用当前安全默认值，并在本次加载末尾一次性改写为完整快照。
    JsonObjectConst features = doc["features"];
    bool needsCanonicalRewrite = features.isNull() || doc["version"].as<int>() != 1;
    // network.json.enableMDNS was the legacy source of truth.  Do not persist
    // the new default into a missing mdns slot until NetworkManager has had a
    // chance to migrate that legacy value.  Otherwise a reset between the two
    // startup stages turns the generated default into an explicit user value.
    const bool needsLegacyMDNSMigration =
        features.isNull() || !features["mdns"]["enabled"].is<bool>();
    size_t recognizedEntries = 0;
#if !FASTBEE_ENABLE_CAMERA
    savedCameraIntent_ = -1;
#endif
    savedWifiCsiIntent_ = -1;
    savedEspNowIntent_ = -1;
    for (JsonPairConst kv : features) {
        const char* key = kv.key().c_str();
        if (kv.key().size() != strlen(key) ||
#if FASTBEE_ENABLE_ROBOT_CONSOLE
            (kv.value().size() != 1 && (!strcmp(key, "robot") || !strcmp(key, "microRos"))) ||
#endif
            (isRadioTrial(key) && kv.value().size() != 1)) {
            needsCanonicalRewrite = true;
            continue;
        }
        auto* f = findFeature(key);
        if (!f && kv.value().size() == 1 && kv.value()["enabled"].is<bool>()) {
            if (const auto bit = optionalBit(kv.key().c_str())) {
                dormantExtensions_ |= bit;
                if (kv.value()["enabled"].as<bool>()) dormantEnabled_ |= bit;
                continue;
            }
        }
        if (f && kv.value()["enabled"].is<bool>()) {
            f->userEnabled = kv.value()["enabled"].as<bool>();
            f->explicitlyConfigured = true;
            ++recognizedEntries;
#if !FASTBEE_ENABLE_CAMERA
        } else if (strcmp(kv.key().c_str(), "camera") == 0 && kv.value()["enabled"].is<bool>()) {
            savedCameraIntent_ = kv.value()["enabled"].as<bool>();
            if (kv.value().size() != 1) needsCanonicalRewrite = true;
#endif
#if !FASTBEE_ENABLE_WIFI_CSI
        } else if (!strcmp(kv.key().c_str(), "wifiCsi") && kv.value()["enabled"].is<bool>()) {
            savedWifiCsiIntent_ = kv.value()["enabled"].as<bool>();
#endif
#if !FASTBEE_ENABLE_ESP_NOW
        } else if (!strcmp(kv.key().c_str(), "espNow") && kv.value()["enabled"].is<bool>()) {
            savedEspNowIntent_ = kv.value()["enabled"].as<bool>();
#endif
        } else {
            // 丢弃未知旧键和无效值，避免它们永久污染导出配置。
            needsCanonicalRewrite = true;
        }
    }

    if (recognizedEntries != count_) {
        needsCanonicalRewrite = true;
    }

    loaded_ = true;
    syncBudgetState();
    if (mergeLegacyFeatureBundles()) needsCanonicalRewrite = true;
    if (applyDependencyRules()) needsCanonicalRewrite = true;
    latchBootFeatures();

    if (needsCanonicalRewrite && !needsLegacyMDNSMigration) {
        LOGGER.info("[FeatureCfg] Normalizing legacy sparse config to full snapshot");
        if (!saveCurrentConfig()) {
            LOGGER.warning("[FeatureCfg] Legacy config loaded but canonical rewrite failed");
        }
    } else if (needsCanonicalRewrite) {
        LOGGER.info("[FeatureCfg] Deferring sparse config rewrite until legacy mDNS migration");
    }
    return true;
}

// ── 状态查询 ───────────────────────────────────────────────────────────

bool RuntimeFeatureManager::shouldEnable(const char* key) const {
    // 安全回退: 若尚未从文件加载（如早期调用），先在内存中注册默认状态，
    // 避免 count_==0 导致所有功能被误禁用
    if (!loaded_) {
        auto* self = const_cast<RuntimeFeatureManager*>(this);
        self->generateDefaults();
        self->syncBudgetState();
        self->applyDependencyRules();
        self->loaded_ = true;
    }
    const auto* f = findFeature(key);
    if (!f) return false;
    return strcmp(admissionState(*f), "admitted") == 0;
}

const char* RuntimeFeatureManager::admissionState(const FeatureState& feature) const {
    const FeatureState* current = &feature;
    bool ownState = true;
    // At most one visit per registered feature. No recursion, allocation, or
    // fail-open result for a missing/cyclic dependency.
    for (size_t depth = 0; depth < count_; ++depth) {
        if (!current->meta.compiled) return ownState ? "not_compiled" : "dependency_blocked";
        // These shared I2C owners keep their original gate until reboot.
        // Other drivers can deny new work now even if old instances survive.
        const bool bootGate = strcmp(current->meta.key, "ioExpander") == 0 ||
                              strcmp(current->meta.key, "i2cSensors") == 0;
        const bool effectiveEnabled = bootGate ? bootEnabled(current - features_) : bool(current->userEnabled);
        if (!effectiveEnabled) {
            if (!ownState) return "dependency_blocked";
            return current->userEnabled ? "restart_required" : "user_disabled";
        }
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
        if (extensionNeedsRestart(current - features_))
            return ownState ? "restart_required" : "dependency_blocked";
#endif
        if (!current->budgetPassed) return ownState ? "budget_denied" : "dependency_blocked";
        if (current->runtimeDisabled) return ownState ? "runtime_disabled" : "dependency_blocked";
#if FASTBEE_BOARD_JC1060P470C && !FASTBEE_JC_V3_APP
        // The board gate must survive save-only changes and memory recovery.
        // A pending hardware check is not a low-memory override.
        if (strcmp(current->meta.key, "audio") == 0) return "dependency_blocked";
#endif
        if (current->meta.requiresNetwork && !networkReady_) {
            return ownState ? "waiting_for_network" : "dependency_blocked";
        }
        if (!current->meta.dependsOn) return "admitted";
        current = findFeature(current->meta.dependsOn);
        if (!current) return "dependency_missing";
        ownState = false;
    }
    return "dependency_cycle";
}

bool RuntimeFeatureManager::isUserEnabled(const char* key) const {
    const auto* feature = findFeature(key);
    return feature && feature->userEnabled;
}

bool RuntimeFeatureManager::hasExplicitSetting(const char* key) const {
    const auto* feature = findFeature(key);
    return feature && feature->explicitlyConfigured;
}

bool RuntimeFeatureManager::migrateLegacyMDNS(bool enabled) {
    auto* feature = findFeature("mdns");
    if (!feature || feature->explicitlyConfigured || configReadBlocked_) return false;
    // As with an explicit features.json value, preserve intent across builds.
    // The regular API setter and shouldEnable() keep their compile-time gates.
    feature->userEnabled = enabled;
    feature->explicitlyConfigured = true;
    return true;
}

bool RuntimeFeatureManager::setUserEnabled(const char* key, bool enabled, bool* changed) {
    if (changed) *changed = false;

    // 兼容旧调用方：无论传入组合主键还是旧成员键，都修改整组功能。
    for (const auto& bundle : kFeatureBundles) {
        if (strcmp(key ? key : "", bundle.primary) != 0 &&
            strcmp(key ? key : "", bundle.member) != 0) {
            continue;
        }
        auto* primary = findFeature(bundle.primary);
        auto* member = findFeature(bundle.member);
        if (!primary || !member) return false;
        if (enabled && (!primary->meta.compiled || !member->meta.compiled)) return false;

        const bool didChange = primary->userEnabled != enabled || member->userEnabled != enabled;
        primary->userEnabled = enabled;
        primary->explicitlyConfigured = true;
        member->userEnabled = enabled;
        member->explicitlyConfigured = true;
        applyDependencyRules();
        if (changed) *changed = didChange;
        return true;
    }

    auto* feature = findFeature(key);
    if (!feature) return false;
    if (enabled && !feature->meta.compiled) return false;
    if (enabled && feature->meta.displayName && feature->meta.dependsOn &&
        !isUserEnabled(feature->meta.dependsOn)) return false;

    const bool didChange = feature->userEnabled != enabled;
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
    if (!enabled) retainExtensionPermits(~(uint32_t{1} << (feature - features_)));
#endif
    feature->userEnabled = enabled;
    feature->explicitlyConfigured = true;
#if FASTBEE_ENABLE_SD_BACKGROUND
    if (didChange && !enabled && (!strcmp(key, "sdBackground") || !strcmp(key, "screenPanel")))
        FastBee::Screen::SdBackground::requestStop();
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    if (didChange && !enabled && !strcmp(key, "sdAudio")) AudioService::instance().stopSdPlayback();
#endif
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    if (didChange && !enabled && isRadioTrial(key)) cancelRadioTrial();
#endif
    if (didChange) applyDependencyRules();
    if (changed) *changed = didChange;
    return true;
}

bool RuntimeFeatureManager::resetToDefaults() {
    if (count_ == 0) generateDefaults();

    // Stage the complete default document without changing live state.  A
    // failed flash write must not make the status API claim that reset worked.
    JsonDocument defaults;
    defaults["version"] = 1;
    JsonObject values = defaults["features"].to<JsonObject>();
    for (size_t i = 0; i < count_; ++i) {
        values[features_[i].meta.key]["enabled"] =
            factoryDefaultEnabled(features_[i].meta);
    }
    if (defaults.overflowed()) return false;
    if (!saveConfig(defaults)) {
        LOGGER.warning("[FeatureCfg] Default config save failed, retrying once");
        if (!saveConfig(defaults)) return false;
    }

#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
    extensionPermits_.store(0);
#endif
    for (size_t i = 0; i < count_; ++i) {
        features_[i].userEnabled =
            factoryDefaultEnabled(features_[i].meta);
        features_[i].explicitlyConfigured = true;
        features_[i].runtimeDisabled = false;
        features_[i].clearReason();
    }
    loaded_ = true;
    configReadBlocked_ = false;
    runtimeDegraded_ = false;
    savedCameraIntent_ = -1;
    savedWifiCsiIntent_ = -1;
    savedEspNowIntent_ = -1;
    dormantExtensions_ = dormantEnabled_ = 0;
    cancelRadioTrial();
#if FASTBEE_ENABLE_AUDIO
    AudioService::instance().configure(false);
#endif
    syncBudgetState();
    applyDependencyRules();

    // Factory defaults must not retain a previous generation containing user
    // choices; ConfigStorage normally keeps .bak for ordinary edits.
    const String backupPath = String(kConfigPath) + ".bak";
    const String tmpPath = String(kConfigPath) + ".tmp";
    bool historyRemoved = true;
    if (LittleFS.exists(backupPath) && !LittleFS.remove(backupPath)) historyRemoved = false;
    if (LittleFS.exists(tmpPath) && !LittleFS.remove(tmpPath)) historyRemoved = false;
    if (!historyRemoved) {
        LOGGER.error("[FeatureCfg] Defaults saved but old config history could not be removed");
    }
    return historyRemoved;
}

bool RuntimeFeatureManager::updateFromJson(const JsonDocument& doc) {
    auto next = captureUserConfig();
    return stageUserConfig(doc, next) && restoreUserConfig(next);
}

bool RuntimeFeatureManager::stageUserConfig(const JsonDocument& doc, UserConfigSnapshot& next,
                                            bool managedPreview) const {
    JsonObjectConst features = doc["features"];
    if (doc.overflowed() || features.isNull()) return false;
    // Check both entries before applying any changes, independent of JSON order.
    if (features["voiceChat"]["enabled"].is<bool>() && features["voiceChat"]["enabled"].as<bool>()) {
        const auto* voice = findFeature("voiceChat");
        const bool audioRequested = features["audio"]["enabled"].is<bool>()
            ? features["audio"]["enabled"].as<bool>() : isUserEnabled("audio");
        // A full snapshot may carry a dormant choice on a smaller build.
        // When disabling audio, only the managed preview can additionally
        // carry the old live voice selection. normalizeDependencies turns
        // that selection off before validation and the actual save.
        if (!voice) return false;
        if (!voice->meta.compiled) {
            if (!voice->userEnabled) return false;
        } else if (!audioRequested &&
                   !(managedPreview && voice->userEnabled && isUserEnabled("audio"))) {
            return false;
        }
    }
    bool changed = false;
    for (JsonPairConst kv : features) {
        if (kv.key().size() != strlen(kv.key().c_str())) return false;
        auto* f = findFeature(kv.key().c_str());
        if (isLocalExtension(kv.key().c_str())) {
            if (kv.value().size() != 1 || !kv.value()["enabled"].is<bool>()) return false;
            const bool enabled = kv.value()["enabled"].as<bool>();
            if (!f && !matchesDormantExtensionChoice(kv.key().c_str(), enabled)) return false;
            if (f && managedPreview && enabled != f->userEnabled) return false;
        }
        if (isRadioTrial(kv.key().c_str())) {
            if (kv.value().size() != 1 || !kv.value()["enabled"].is<bool>()) return false;
            const bool requested = kv.value()["enabled"].as<bool>();
            if (!f && !matchesDormantRadioChoice(kv.key().c_str(), requested)) return false;
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
            if (f && (!f->meta.compiled || (managedPreview && requested != f->userEnabled))) return false;
            if (f && requested) {
                const bool web = features["webServer"]["enabled"].is<bool>()
                    ? features["webServer"]["enabled"].as<bool>() : isUserEnabled("webServer");
                if (!web) return false;
            }
#endif
        }
        if (!f) continue;
        // A trimmed image may carry dormant choices from the full image.
        // Never partially apply a mixed request trying to newly enable one.
        if (!f->meta.compiled) {
#if FASTBEE_CUSTOM_FEATURES
            if (!f->userEnabled && kv.value()["enabled"].is<bool>() && kv.value()["enabled"].as<bool>())
                return false;
#endif
            continue;
        }
        if (kv.value()["enabled"].is<bool>()) {
            next.set(f - features_, kv.value()["enabled"].as<bool>());
            changed = true;
        }
    }
    if (changed) {
#if FASTBEE_ENABLE_MICRO_ROS
        // Reject a contradictory request atomically, regardless of JSON order.
        // Turning the parent off alone still clears its child via normalization.
        if (features["microRos"]["enabled"].as<bool>()) {
            const auto* robot = findFeature("robot");
            if (!robot || !robot->meta.compiled || !next.enabled(robot - features_)) return false;
        }
#endif
        // 新页面提交主键；旧调用方可能只提交成员键。主键存在时以主键为准，
        // 否则把成员值提升为整组状态，再同步所有附属能力。
        for (const auto& bundle : kFeatureBundles) {
            JsonObjectConst primaryEntry = features[bundle.primary];
            JsonObjectConst memberEntry = features[bundle.member];
            const bool hasPrimary = !primaryEntry.isNull() &&
                                    primaryEntry["enabled"].is<bool>();
            const bool hasMember = !memberEntry.isNull() &&
                                   memberEntry["enabled"].is<bool>();
            if (!hasPrimary && !hasMember) continue;

            auto* primary = findFeature(bundle.primary);
            const auto* member = findFeature(bundle.member);
            if (!primary || !primary->meta.compiled || !member || !member->meta.compiled) continue;
            next.set(primary - features_, hasPrimary
                ? primaryEntry["enabled"].as<bool>()
                : memberEntry["enabled"].as<bool>());
        }
        normalizeDependencies(next);
    }
    return changed;
}

RuntimeFeatureManager::UserConfigSnapshot RuntimeFeatureManager::captureUserConfig() const {
    UserConfigSnapshot snapshot;
    snapshot.featureCount = static_cast<uint8_t>(count_);
    for (size_t i = 0; i < count_; ++i) {
        const uint32_t bit = uint32_t{1} << i;
        if (features_[i].userEnabled) snapshot.enabledMask |= bit;
        if (features_[i].explicitlyConfigured) snapshot.explicitMask |= bit;
    }
    return snapshot;
}

bool RuntimeFeatureManager::restoreUserConfig(const UserConfigSnapshot& snapshot) {
    if (snapshot.featureCount != count_) return false;
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
    // Revoke before publication so OFF -> ON between worker polls cannot
    // resurrect a pairing window, a UART receive batch or a slave session.
    retainExtensionPermits(snapshot.enabledMask);
#endif
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    bool revokeTrial = false;
#endif
    for (size_t i = 0; i < count_; ++i) {
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
        if (features_[i].userEnabled && !snapshot.enabled(i) && isRadioTrial(features_[i].meta.key))
            revokeTrial = true;
#endif
        features_[i].userEnabled = snapshot.enabled(i);
        features_[i].explicitlyConfigured = snapshot.isExplicit(i);
    }
#if FASTBEE_ENABLE_SD_BACKGROUND
    if (!isUserEnabled("sdBackground") || !isUserEnabled("screenPanel"))
        FastBee::Screen::SdBackground::requestStop();
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    if (!isUserEnabled("sdAudio")) AudioService::instance().stopSdPlayback();
#endif
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    if (revokeTrial) cancelRadioTrial();
#endif
    return true;
}

RuntimeFeatureManager::ConfigUpdateResult RuntimeFeatureManager::updateAndSave(
    const JsonDocument& doc, UserConfigSnapshot* previousState) {
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    if (previousState) *previousState = captureUserConfig();
    UserConfigSnapshot next;
    const auto result = savePendingUpdate(doc, next);
    if (result != ConfigUpdateResult::SAVED) return result;
    return restoreUserConfig(next) ? ConfigUpdateResult::SAVED : ConfigUpdateResult::SAVE_FAILED;
}

RuntimeFeatureManager::ConfigUpdateResult RuntimeFeatureManager::savePendingUpdate(
    const JsonDocument& doc, UserConfigSnapshot& pending, bool* pendingMDNS) {
    // Admission readers do not take the file transaction lock. Keep the
    // candidate private through retries and any network compatibility write.
    pending = captureUserConfig();
    if (!stageUserConfig(doc, pending)) return ConfigUpdateResult::NO_VALID_ENTRIES;
    if (pendingMDNS) {
        const auto* mdns = findFeature("mdns");
        *pendingMDNS = mdns && pending.enabled(mdns - features_);
    }
    if (!saveUserConfig(pending)) return ConfigUpdateResult::SAVE_FAILED;
    return ConfigUpdateResult::SAVED;
}

uint32_t RuntimeFeatureManager::estimateFlashKB() const {
    uint32_t total = 0;
    for (size_t i = 0; i < count_; ++i) {
        if (features_[i].meta.compiled) {
            total += features_[i].meta.flashKB;
        }
    }
    return total;
}

uint32_t RuntimeFeatureManager::estimateRamB() const {
    uint32_t total = 0;
    for (size_t i = 0; i < count_; ++i) {
        if (features_[i].meta.compiled && features_[i].userEnabled) {
            total += features_[i].meta.ramB;
        }
    }
    return total;
}

void RuntimeFeatureManager::estimateFromJson(const JsonDocument& doc, uint32_t& flashKB,
                                             uint32_t& ramB) const {
    // Preview uses the same bundle and dependency rules as a save, without
    // publishing the candidate or charging its mixed-pool estimate to DRAM.
    auto next = captureUserConfig();
    if (!stageUserConfig(doc, next)) next = captureUserConfig();
    flashKB = 0;
    ramB = 0;
    for (size_t i = 0; i < count_; ++i) {
        const auto& meta = features_[i].meta;
        if (!meta.compiled) continue;
        flashKB += meta.flashKB;
        if (next.enabled(i)) ramB += meta.ramB;
    }
}

bool RuntimeFeatureManager::getFeatureStatusJson(size_t index, JsonObject obj) const {
    if (index >= count_ || obj.isNull()) return false;

    const auto& st = features_[index];
    FastBee::setFixedJsonField(obj, "key", st.meta.key);
    FastBee::setFixedJsonField(obj, "name", st.meta.displayName);
    FastBee::setFixedJsonField(obj, "group", st.meta.group);
    FastBee::setFixedJsonField(obj, "compiled", st.meta.compiled);
    FastBee::setFixedJsonField(obj, "userEnabled", bool(st.userEnabled));
    FastBee::setFixedJsonField(obj, "budgetPassed", bool(st.budgetPassed));
#if FASTBEE_ENABLE_SD_BACKGROUND || FASTBEE_ENABLE_SD_AUDIO
    obj.remove("sdMediaState");
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
    if (!strcmp(st.meta.key, "sdBackground"))
        FastBee::setFixedJsonField(obj, "sdMediaState", FastBee::Screen::SdBackground::status());
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    obj.remove("sdPlaybackActive");
    if (!strcmp(st.meta.key, "sdAudio")) {
        auto& service = AudioService::instance();
        FastBee::setFixedJsonField(obj, "sdMediaState", service.sdPlaybackState());
        FastBee::setFixedJsonField(obj, "sdPlaybackActive", service.sdPlaybackActive());
    }
#endif
#if FASTBEE_ENABLE_AUDIO
    obj.remove("toneState");
    obj.remove("busyDrops");
    obj.remove("lastError");
    if (!strcmp(st.meta.key, "audio")) {
        const auto& audio = AudioService::instance();
        FastBee::setFixedJsonField(obj, "onDemand", true);
        FastBee::setFixedJsonField(obj, "toneState", audio.toneState());
        FastBee::setFixedJsonField(obj, "busyDrops", audio.busyDrops());
        if (const char* lastError = audio.error())
            FastBee::setFixedJsonField(obj, "lastError", lastError);
    }
#endif
    if (st.meta.requiresRestart) {
        const bool initial = bootEnabled(index);
        const bool onDemand = strcmp(st.meta.key, "ioExpander") == 0 ||
                              strcmp(st.meta.key, "i2cSensors") == 0;
        FastBee::setFixedJsonField(obj, "requiresRestart", true);
        FastBee::setFixedJsonField(obj, "bootEnabled", initial);
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
        FastBee::setFixedJsonField(obj, "pendingRestart", pendingRestart(index));
#else
        FastBee::setFixedJsonField(obj, "pendingRestart", st.meta.compiled && st.userEnabled != initial);
#endif
        FastBee::setFixedJsonField(obj, "onDemand", onDemand);
    } else {
        obj.remove("requiresRestart");
        obj.remove("bootEnabled");
        obj.remove("pendingRestart");
        if (strcmp(st.meta.key, "audio") != 0) obj.remove("onDemand");
    }
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    if (isRadioTrial(st.meta.key)) FastBee::setFixedJsonField(obj, "onDemand", true);
#endif
    // Report the same effective state that the initialization gates use.
    // A feature can be compiled and user-enabled while still being held
    // back by the startup budget, a dependency, network deferral, or a
    // runtime memory-recovery override. Counting it as active in that
    // situation makes the Web resource summary overstate live usage.
    const bool active = shouldEnable(st.meta.key);
    FastBee::setFixedJsonField(obj, "active", active);
    // Keep the legacy field for menu/API compatibility, but make its scope
    // explicit. No driver observation means unknown, not initialized or idle.
    FastBee::setFixedJsonField(obj, "activeMeaning", "admission_only");
    FastBee::setFixedJsonField(obj, "admissionState", admissionState(st));
    auto observed = FeatureInstanceRegistry::instance().observe(st.meta.key);
    if (observed.state == FeatureInstanceState::Unobserved && observed.reason == FeatureInstanceReason::ObserverMissing)
        observed.scope = missingFeatureInstanceScope(st.meta.key);
    FastBee::setFixedJsonField(obj, "instanceState", observed.name());
    FastBee::setFixedJsonField(obj, "instanceObserved", observed.observed());
    FastBee::setFixedJsonField(obj, "instanceScope", observed.scopeName());
    FastBee::setFixedJsonField(obj, "instanceReason", observed.state == FeatureInstanceState::Unobserved &&
            observed.reason == FeatureInstanceReason::ObserverMissing
        ? missingFeatureInstanceReason(st.meta.key, st.meta.compiled) : observed.reasonName());
    if (strcmp(st.meta.key, "otaFs") == 0) FastBee::setFixedJsonField(obj, "instanceReason", "implementation_missing");
    obj.remove("initializedInstances"); // Objects may be reused for a different feature.
    if (observed.countKnown()) FastBee::setFixedJsonField(obj, "initializedInstances", observed.initializedCount);
    FastBee::setFixedJsonField(obj, "runtimeDisabled", bool(st.runtimeDisabled));
    const char* reason = st.runtimeReason;
    if (st.runtimeDisabled && reason && reason[0] != '\0') {
        // Both layouts own the buffer for the lifetime of the manager.
        // Preserve the const-array serializer's ownership and OOM behavior.
        FastBee::setFixedJsonLinkedString(FastBee::fixedJsonFieldForWrite(obj, "runtimeDisableReason"),
                                         reason, kReasonBytes - 1);
    }
#if FASTBEE_BOARD_JC1060P470C && !FASTBEE_JC_V3_APP
    else if (strcmp(st.meta.key, "audio") == 0 && st.meta.compiled && st.userEnabled && st.budgetPassed) {
        FastBee::setFixedJsonField(obj, "runtimeDisableReason", "JC_BOARD_UNVERIFIED");
    }
#endif
    uint32_t displayFlashKB = st.meta.flashKB;
    uint32_t displayRamB = st.meta.ramB;
    if (!st.meta.displayName && st.meta.dependsOn) {
        // 附属项仍保留在状态 API 中供诊断，但资源归入可见父项，避免前端
        // 在组合功能行中重复统计。
        displayFlashKB = 0;
        displayRamB = 0;
    } else if (st.meta.displayName) {
        for (size_t i = 0; i < count_; ++i) {
            const auto& child = features_[i];
            if (!child.meta.displayName && child.meta.dependsOn &&
                strcmp(child.meta.dependsOn, st.meta.key) == 0 && child.meta.compiled) {
                displayFlashKB += child.meta.flashKB;
                displayRamB += child.meta.ramB;
            }
        }
    }
    FastBee::setFixedJsonField(obj, "flashKB", displayFlashKB);
    FastBee::setFixedJsonField(obj, "ramB", displayRamB);
    if (st.meta.hwDep) FastBee::setFixedJsonField(obj, "hwDep", st.meta.hwDep);
    if (st.meta.dependsOn) FastBee::setFixedJsonField(obj, "dependsOn", st.meta.dependsOn);
    bool bundleRequired = false;
    for (const auto& bundle : kFeatureBundles)
        if (strcmp(st.meta.key, bundle.member) == 0) bundleRequired = true;
    FastBee::setFixedJsonField(obj, "bundleRequired", bundleRequired);
    // 延迟初始化标记：true 表示该功能在网络就绪后才激活（错峰启动）
    if (st.meta.requiresNetwork) FastBee::setFixedJsonField(obj, "deferred", true);
    if (!st.meta.compiled) {
        FastBee::setFixedJsonField(obj, "locked", true);
        // OTA 在 4MB 单 app 分区中是硬件/分区能力限制，不是统一代码
        // 缺失；将原因透传给页面，避免误导用户重新编译无效固件。
        if (st.meta.key && strcmp(st.meta.key, "ota") == 0) {
            FastBee::setFixedJsonField(obj, "lockReason", "当前分区不支持 OTA（需要带 ota_1 的 A/B 双分区）");
        } else if (strcmp(st.meta.key, "otaFs") == 0) {
            FastBee::setFixedJsonField(obj, "lockReason", "未实现文件系统 OTA 写入");
        } else {
            FastBee::setFixedJsonField(obj, "lockReason", "Not compiled into firmware");
        }
    }
    return true;
}

void RuntimeFeatureManager::getStatusSummaryJson(JsonObject summary) const {
    if (summary.isNull()) return;

    uint32_t totalFlashKB = 0;
    uint32_t activeFlashKB = 0;
    uint32_t activeRamB = 0;
    for (size_t i = 0; i < count_; ++i) {
        const auto& st = features_[i];
        if (st.meta.compiled) totalFlashKB += st.meta.flashKB;
        const bool active = shouldEnable(st.meta.key);
        if (active) {
            activeFlashKB += st.meta.flashKB;
            activeRamB += st.meta.ramB;
        }
    }

    FastBee::setFixedJsonField(summary, "totalFlashKB", totalFlashKB);
    FastBee::setFixedJsonField(summary, "activeFlashKB", activeFlashKB);
    FastBee::setFixedJsonField(summary, "activeRamB", activeRamB);
    FastBee::setFixedJsonField(summary, "resourceAccounting", "static_estimate");
    FastBee::setFixedJsonField(summary, "instanceMemoryMeasured", false);
    FastBee::setFixedJsonField(summary, "runtimeDegraded", runtimeDegraded_);
#if defined(ESP_PLATFORM)
    FastBee::setFixedJsonField(summary, "free8KB", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
    FastBee::setFixedJsonField(summary, "largest8KB", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
#endif
}

void RuntimeFeatureManager::getStatusJson(JsonVariant dst) const {
    dst.to<JsonObject>();
    JsonArray arr = dst["features"].to<JsonArray>();
    for (size_t i = 0; i < count_; ++i) {
        getFeatureStatusJson(i, arr.add<JsonObject>());
    }
    getStatusSummaryJson(dst["summary"].to<JsonObject>());
}

}  // namespace FastBee
