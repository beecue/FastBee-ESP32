/**
 * @file FeatureFlags.h
 * @brief 功能编译开关配置
 * @author kerwincui
 * @date 2025-12-02
 * 
 * 通过条件编译控制各功能的启用/禁用，优化 Flash 占用。
 * 所有功能默认全量编入，运行时通过 Web UI 功能配置页面开关控制。
 */

#ifndef FEATURE_FLAGS_H
#define FEATURE_FLAGS_H

// No shipping profile has measured camera costs yet. The independent IDF
// component probe does not advertise a FastBee camera capability.
#ifndef FASTBEE_ENABLE_CAMERA
#define FASTBEE_ENABLE_CAMERA 0
#endif
#ifndef FASTBEE_ENABLE_CAMERA_PERSON
#define FASTBEE_ENABLE_CAMERA_PERSON 0
#endif
#if FASTBEE_ENABLE_CAMERA_PERSON && !FASTBEE_ENABLE_CAMERA
#error "FASTBEE_ENABLE_CAMERA_PERSON requires FASTBEE_ENABLE_CAMERA"
#endif
#if FASTBEE_ENABLE_CAMERA
#if !FASTBEE_CAMERA_PROFILE_VERIFIED || FASTBEE_CAMERA_MIN_DRAM_KB <= 0 || \
    FASTBEE_CAMERA_FLASH_KB <= 0 || FASTBEE_CAMERA_RAM_BYTES <= 0
#error "Camera requires a verified board profile and measured resource costs"
#endif
#endif

#ifndef FASTBEE_ENABLE_AI
#define FASTBEE_ENABLE_AI 0
#endif

// Only the dedicated panel builds supply a codec, amplifier and reserved pins.
// A voice trial additionally requires a live enterprise pairing handoff.
#ifndef FASTBEE_ENABLE_AUDIO
#define FASTBEE_ENABLE_AUDIO 0
#endif
#ifndef FASTBEE_ENABLE_VOICE_CHAT
#define FASTBEE_ENABLE_VOICE_CHAT 0
#endif
#if FASTBEE_ENABLE_VOICE_CHAT && !FASTBEE_ENABLE_AUDIO
#error "FASTBEE_ENABLE_VOICE_CHAT requires FASTBEE_ENABLE_AUDIO"
#endif
#if FASTBEE_ENABLE_VOICE_CHAT && !defined(UNIT_TEST) && !defined(FASTBEE_VOICE_SERVER_HOST)
#define FASTBEE_VOICE_SERVER_HOST "ca.fastbee.cn"
#endif
#if FASTBEE_ENABLE_AUDIO && !defined(UNIT_TEST)
#include "core/ChipConfig.h"
#if FASTBEE_BOARD_JC1060P470C && CHIP_IS_ESP32P4
#if FASTBEE_ENABLE_VOICE_CHAT && !FASTBEE_JC_V3_APP
#error "JC1060 voice requires the V3 application, never the offline probe"
#endif
#elif !FASTBEE_BOARD_OSPTEK_4PRO || !CHIP_IS_ESP32S3
#error "Audio requires the ESP32-S3 OSPTEK 4 Pro board profile"
#endif
#endif

#ifndef FASTBEE_ENABLE_MCP_CONFIG
#define FASTBEE_ENABLE_MCP_CONFIG 1
#endif
#ifndef FASTBEE_ENABLE_MCP_MAINTENANCE
#define FASTBEE_ENABLE_MCP_MAINTENANCE 1
#endif

// Device screens are supported on ESP32-S3. Host tests retain the generic
// model; production targets explicitly set these capabilities in platformio.ini.
// Runtime enablement is independent: buffers are allocated only when enabled.
#ifndef FASTBEE_ENABLE_SCREEN_PANEL
#define FASTBEE_ENABLE_SCREEN_PANEL 1
#endif
#ifndef FASTBEE_ENABLE_SCREEN_UI
#define FASTBEE_ENABLE_SCREEN_UI FASTBEE_ENABLE_SCREEN_PANEL
#endif
// Generic S3 panels share the existing screenPanel lifetime. Evaluate after
// ChipConfig.h is in scope. Each optional driver can be compiled out with =0.
#define FASTBEE_GENERIC_S3_DISPLAY (FASTBEE_ENABLE_SCREEN_UI && CHIP_IS_ESP32S3 && !FASTBEE_BOARD_OSPTEK_4PRO)
#ifndef FASTBEE_ENABLE_CST816D
#define FASTBEE_ENABLE_CST816D FASTBEE_GENERIC_S3_DISPLAY
#endif
#ifndef FASTBEE_ENABLE_ST7796
#define FASTBEE_ENABLE_ST7796 FASTBEE_GENERIC_S3_DISPLAY
#endif
#ifndef FASTBEE_ENABLE_RGB_800X480
#define FASTBEE_ENABLE_RGB_800X480 (FASTBEE_GENERIC_S3_DISPLAY && FASTBEE_USE_PSRAM)
#endif
#ifndef FASTBEE_JC_V3_GB
#define FASTBEE_JC_V3_GB 0
#endif
#if FASTBEE_JC_V3_GB && (!FASTBEE_JC_V3_APP || FASTBEE_ENABLE_CAMERA || !FASTBEE_ENABLE_SCREEN_PANEL)
#error "Native JC video requires the V3 screen and exclusive ownership of its CSI camera"
#endif
#ifndef FASTBEE_JC_V3_APP
#define FASTBEE_JC_V3_APP 0
#endif
#if FASTBEE_JC_V3_APP && (!FASTBEE_JC_P4_DISPLAY || !CHIP_IS_ESP32P4 || !FASTBEE_ENABLE_AUDIO)
#error "JC V3 requires the P4 panel and local audio"
#endif

#if FASTBEE_JC_P4_DISPLAY && (!FASTBEE_BOARD_JC1060P470C || !FASTBEE_ENABLE_SCREEN_UI)
#error "JC display requires the JC1060 board and screen UI"
#endif
#ifndef FASTBEE_ENABLE_POINT_HISTORY
#define FASTBEE_ENABLE_POINT_HISTORY 1
#endif
// Larger wqy16 face for big screen cards (text scale tiers 3/4 in
// StripeRenderer.h). The GB2312 face costs ~150KB Flash, so only the 16MB
// RGB touch environment enables it; other targets degrade tier 3/4 requests
// to the wqy12 tiers with zero Flash and pixel changes.
#ifndef FASTBEE_SCREEN_LARGE_FONT
#define FASTBEE_SCREEN_LARGE_FONT 0
#endif
#if FASTBEE_ENABLE_SCREEN_UI && !FASTBEE_ENABLE_SCREEN_PANEL
#error "FASTBEE_ENABLE_SCREEN_UI requires FASTBEE_ENABLE_SCREEN_PANEL"
#endif
#ifndef FASTBEE_ENABLE_REMOTE_RESOURCES
#define FASTBEE_ENABLE_REMOTE_RESOURCES 1
#endif

// ============================================================================
// 协议功能开关
// ============================================================================

/**
 * @brief MQTT 协议支持
 * 默认：启用
 * 占用：约 15KB Flash
 */
#ifndef FASTBEE_ENABLE_MQTT
#define FASTBEE_ENABLE_MQTT 1
#endif

/**
 * @brief Modbus 协议支持
 * 默认：启用
 * 占用：约 20KB Flash
 */
#ifndef FASTBEE_ENABLE_MODBUS
#define FASTBEE_ENABLE_MODBUS 1
#endif

/**
 * @brief Modbus 从站模式支持
 * 默认关闭。仅在专用协议构建中开放只读映射。
 * 依赖 FASTBEE_ENABLE_MODBUS 和 FASTBEE_ENABLE_PERIPH_EXEC。
 */
#ifndef FASTBEE_MODBUS_SLAVE_ENABLE
#define FASTBEE_MODBUS_SLAVE_ENABLE 0
#endif

// ============================================================================
// 网络功能开关
// ============================================================================

// 兼容性宏：AP_MODE/DNS 当前由 NetworkManager 的运行时状态机统一处理，
// 不参与固件条件编译。保留宏是为了兼容旧 env/外部集成；新增代码不得
// 依赖这些宏做 #if 分支，若需要裁剪必须先补齐真实的编译边界和矩阵测试。

/**
 * @brief mDNS 支持（本地域名访问）
 * 默认：启用
 * 占用：约 5KB Flash
 */
#ifndef FASTBEE_ENABLE_MDNS
#define FASTBEE_ENABLE_MDNS 1
#endif

/**
 * @brief DNS 服务器支持
 * 默认：启用
 * 占用：约 3KB Flash
 */
#ifndef FASTBEE_ENABLE_DNS
#define FASTBEE_ENABLE_DNS 1
#endif

/**
 * @brief AP 模式支持
 * 默认：启用
 * 占用：约 2KB Flash
 */
#ifndef FASTBEE_ENABLE_AP_MODE
#define FASTBEE_ENABLE_AP_MODE 1
#endif

/**
 * @brief 以太网 W5500 SPI 支持
 * 默认：禁用（Lite/Standard 为稳定性默认关闭；Full 构建按需启用）
 * 占用：约 8KB Flash
 * 需要：硬件连接 W5500 芯片到 SPI2 接口
 */
#ifndef FASTBEE_ENABLE_ETHERNET
    #define FASTBEE_ENABLE_ETHERNET 0
#endif

/**
 * @brief 4G 蜂窝模块支持 (EC801E-CN)
 * 默认：禁用（Lite/Standard 为稳定性默认关闭；Full 构建按需启用）
 * 占用：约 15KB Flash
 * 需要：硬件连接 EC801E-CN 模块到 UART2
 * 依赖：TinyGSM 库
 */
#ifndef FASTBEE_ENABLE_CELLULAR
    #define FASTBEE_ENABLE_CELLULAR 0
#endif

/**
 * @brief ESP32-S3 F16R8 通用板可选的限时 WiFi 配网。
 * 推荐预设均关闭。依赖 SDK 的 NimBLE、受保护 AP 和已认证的本地手动开启。
 * 需单独测量镜像增量和控制器内部 RAM 预留。
 */
#ifndef FASTBEE_ENABLE_BLE
    #define FASTBEE_ENABLE_BLE 0
#endif

#ifndef FASTBEE_ENABLE_SERIAL_PROVISION
    #define FASTBEE_ENABLE_SERIAL_PROVISION 1
#endif

// ============================================================================
// Web 服务开关
// ============================================================================

// WEB_STATIC/WEB_API 同样是历史兼容宏。Web 路由与静态资源当前按统一镜像
// 编译，是否暴露能力由认证、运行时功能和资源门控决定。

/**
 * @brief Web 管理界面支持
 * 默认：启用
 * 占用：约 25KB Flash（不含静态资源）
 */
#ifndef FASTBEE_ENABLE_WEB_SERVER
#define FASTBEE_ENABLE_WEB_SERVER 1
#endif

/**
 * @brief Web 静态资源服务
 * 默认：启用
 * 需要：FASTBEE_ENABLE_WEB_SERVER=1
 */
#ifndef FASTBEE_ENABLE_WEB_STATIC
#define FASTBEE_ENABLE_WEB_STATIC 1
#endif

/**
 * @brief REST API 支持
 * 默认：启用
 * 需要：FASTBEE_ENABLE_WEB_SERVER=1
 */
#ifndef FASTBEE_ENABLE_WEB_API
#define FASTBEE_ENABLE_WEB_API 1
#endif

/**
 * @brief Web 服务提前启动
 * 默认：启用
 * 说明：为1时，Web服务器在WiFi连接完成前就启动（AP模式下直接可用），
 *       STA连接非阻塞发起，由 update() 状态机轮询连接结果；
 *       为0时，保持原有行为（等WiFi连接后再启动Web服务器）
 * 需要：FASTBEE_ENABLE_WEB_SERVER=1
 */
#ifndef FASTBEE_WEB_START_EARLY
#define FASTBEE_WEB_START_EARLY 1
#endif

// ============================================================================
// 安全功能开关
// ============================================================================

// SESSION 保留用于旧构建参数兼容；会话能力与 AUTH 共用运行时安全链路，
// 当前没有独立的条件编译边界。

/**
 * @brief 用户认证系统
 * 默认：启用
 * 占用：约 8KB Flash
 */
#ifndef FASTBEE_ENABLE_AUTH
#define FASTBEE_ENABLE_AUTH 1
#endif

/**
 * @brief 会话管理
 * 默认：启用
 * 需要：FASTBEE_ENABLE_AUTH=1
 */
#ifndef FASTBEE_ENABLE_SESSION
#define FASTBEE_ENABLE_SESSION 1
#endif

// Web admin surface switches. Keep auth/session available, but allow small
// ESP32 production builds to remove rarely used management APIs and pages.
#ifndef FASTBEE_ENABLE_USER_ADMIN
#define FASTBEE_ENABLE_USER_ADMIN 1
#endif

#ifndef FASTBEE_ENABLE_FILE_MANAGER
#define FASTBEE_ENABLE_FILE_MANAGER 0
#endif

#ifndef FASTBEE_ENABLE_CONFIG_TRANSFER
#define FASTBEE_ENABLE_CONFIG_TRANSFER 1
#endif

#ifndef FASTBEE_SINGLE_ADMIN_MODE
#define FASTBEE_SINGLE_ADMIN_MODE 0
#endif

// ============================================================================
// OTA升级开关
// ============================================================================

// OTA_FS 保留用于分区矩阵兼容和发布脚本校验。当前 OTA 实现只以
// FASTBEE_ENABLE_OTA 作为代码编译边界，文件系统更新没有独立实现。

/**
 * @brief OTA 固件升级
 * 默认：关闭；由目标环境的 A/B 分区能力显式启用
 * 占用：约 10KB Flash
 */
#ifndef FASTBEE_ENABLE_OTA
#define FASTBEE_ENABLE_OTA 0
#endif

/**
 * @brief OTA 文件系统更新
 * 默认：关闭；仅随 OTA 固件升级环境启用
 * 需要：FASTBEE_ENABLE_OTA=1
 */
#ifndef FASTBEE_ENABLE_OTA_FS
#define FASTBEE_ENABLE_OTA_FS 0
#endif

// ============================================================================
// 调试与诊断开关
// ============================================================================

/**
 * @brief 堆完整性取证
 * 默认：禁用（仅压测/调试时开启）
 * 每 2s 调用 heap_caps_check_integrity 遍历堆头链表，
 * 低内存设备消耗 ~1-2KB 栈且触发全量扫描输出
 */
#ifndef FASTBEE_HEAP_FORENSICS
#define FASTBEE_HEAP_FORENSICS 0
#endif

// ============================================================================
// 系统服务开关
// ============================================================================

/**
 * @brief 任务调度器
 * 默认：启用
 * 占用：约 5KB Flash
 */
#ifndef FASTBEE_ENABLE_TASK_MANAGER
#define FASTBEE_ENABLE_TASK_MANAGER 1
#endif

/**
 * @brief 健康监控
 * 默认：启用
 * 占用：约 4KB Flash
 */
#ifndef FASTBEE_ENABLE_HEALTH_MONITOR
#define FASTBEE_ENABLE_HEALTH_MONITOR 1
#endif

/**
 * @brief 日志系统
 * 默认：启用
 * 占用：约 6KB Flash
 */
#ifndef FASTBEE_ENABLE_LOGGER
#define FASTBEE_ENABLE_LOGGER 1
#endif

#ifndef FASTBEE_ENABLE_LOG_VIEWER
#define FASTBEE_ENABLE_LOG_VIEWER 0
#endif

#ifndef FASTBEE_ENABLE_FILE_LOGGING
#define FASTBEE_ENABLE_FILE_LOGGING 0
#endif

/**
 * @brief 外设执行规则系统
 * 默认：启用
 * 占用：约 8KB Flash
 * 说明：包含外设执行定时器、设备触发轮询、按键事件检测等
 */
#ifndef FASTBEE_ENABLE_PERIPH_EXEC
    #define FASTBEE_ENABLE_PERIPH_EXEC 1
#endif

/**
 * @brief 规则脚本系统（RuleScript + ScriptEngine）
 * 默认：启用
 * 占用：约 8KB Flash
 * 说明：包含规则管理、模板引擎、命令序列脚本执行
 */
#ifndef FASTBEE_ENABLE_RULE_SCRIPT
  #define FASTBEE_ENABLE_RULE_SCRIPT 0
#endif

/**
 * @brief Command script action for PeriphExec ACTION_SCRIPT.
 * This is independent from RuleScript pages/API so lite builds can keep
 * local command scripts without restoring the full rule-script module.
 */
#ifndef FASTBEE_ENABLE_COMMAND_SCRIPT
  #define FASTBEE_ENABLE_COMMAND_SCRIPT FASTBEE_ENABLE_RULE_SCRIPT
#endif

/**
 * @brief GPIO 管理
 * 默认：启用
 * 占用：约 3KB Flash
 */
#ifndef FASTBEE_ENABLE_GPIO
#define FASTBEE_ENABLE_GPIO 1
#endif

/**
 * @brief 传感器驱动支持（DHT11/DHT22/DS18B20）
 * 默认：启用
 * 占用：约 8KB Flash（DHT 库 ~3KB + OneWire ~2KB + DallasTemperature ~3KB）
 * RAM：约 200B（驱动实例 + 缓存）
 * 需要：Adafruit DHT sensor library, OneWire, DallasTemperature
 * 说明：支持通过 ACTION_SENSOR_READ 读取温湿度传感器数据
 */
#ifndef FASTBEE_ENABLE_SENSOR_DRIVER
#define FASTBEE_ENABLE_SENSOR_DRIVER 1
#endif

/**
 * @brief 设备大屏可视化控制面板
 * 默认：禁用（需要 PSRAM 支持，解压需 ~106KB DRAM）
 * 占用：Web JS 21.5KB gz + CSS ~5.7KB gz
 * DRAM：加载时约 106KB（3 个 JS bundle 解压 + DOM 节点）
 * 需要：PSRAM 或大容量 DRAM（ESP32-S3 等）
 * 说明：启用后 Web 前端显示"设备大屏"菜单，支持可视化设备控制面板
 */
#ifndef FASTBEE_ENABLE_DEVICE_CONTROL
    #define FASTBEE_ENABLE_DEVICE_CONTROL 0
#endif

/**
 * @brief OLED GB2312 中文字体（U8g2 WQY 字库）
 * 默认：禁用（wqy12/wqy15 两个字库分别占 ~107KB/~141KB Flash）
 * 说明：禁用后 OLED 仅使用 ASCII 字体，中文/大字体档位回退为 ASCII 小字体；
 *      Lite/Standard 默认关闭以控制 Flash 占用，Full 保留中文显示，
 *      需要中文显示的设备可通过 env 覆盖 -DFASTBEE_ENABLE_LCD_GB2312=1
 */
#ifndef FASTBEE_ENABLE_LCD_GB2312
    #define FASTBEE_ENABLE_LCD_GB2312 0
#endif

/**
 * @brief LCD/OLED 显示屏支持（SSD1306/SH1106 等）
 * 默认：禁用（需硬件支持）
 * 占用：约 20KB Flash（U8g2 库 ~15KB + 管理器 ~5KB）
 * RAM：1KB 帧缓冲区 + ~200B 管理器开销
 * 需要：U8g2 库
 * 说明：独立于 LED_SCREEN（NeoPixel），用于 I2C/SPI 接口的字符/图形显示屏
 */
#ifndef FASTBEE_ENABLE_LCD
    #define FASTBEE_ENABLE_LCD 0
#endif

/**
 * @brief TM1637 4位数码管支持
 * 默认：禁用（需硬件支持）
 * 占用：约 3KB Flash（自写 bit-bang 驱动，无外部库依赖）
 * RAM：约 32B × 实例数
 * 说明：通过 ACTION_DISPLAY_NUMBER / ACTION_DISPLAY_TEXT / ACTION_DISPLAY_CLEAR 驱动显示
 */
#ifndef FASTBEE_ENABLE_SEVEN_SEGMENT
    #define FASTBEE_ENABLE_SEVEN_SEGMENT 0
#endif

/**
 * @brief WS2812/NeoPixel RGB LED 灯带支持
 * 默认：启用（使用 Adafruit_NeoPixel 库，跨芯片兼容）
 * 占用：约 12KB Flash
 * RAM：约 3B × 灯珠数 + 2KB（库开销），64 颗约 212B
 * 需要：Adafruit NeoPixel Library
 * 说明：支持通过 ACTION_CALL_PERIPHERAL 控制（color/off/rainbow/brightness）
 * 兼容：ESP32/S3/C3/C6（统一使用新版 RMT 驱动）
 */
#ifndef FASTBEE_ENABLE_NEOPIXEL
    #define FASTBEE_ENABLE_NEOPIXEL 1
#endif

/**
 * @brief WS2812/NeoPixel 最大灯珠数
 * 默认：64（可在 platformio.ini 中覆盖）
 * 说明：内存受限芯片可设为 32 以节省内存
 */
#ifndef FASTBEE_NEOPIXEL_MAX_LEDS
    #define FASTBEE_NEOPIXEL_MAX_LEDS 64
#endif

/**
 * @brief DS18B20 数字温度传感器支持 (OneWire)
 * 默认：启用（依赖 OneWire + DallasTemperature 库）
 * 占用：约 5KB Flash
 * 说明：统一固件始终编译该驱动；是否实际初始化由功能配置中的 ds18b20
 *       开关控制。C3/C6 使用兼容 GPIO 寄存器访问的 OneWire 版本。
 */
#ifndef FASTBEE_ENABLE_DS18B20
    #define FASTBEE_ENABLE_DS18B20 1
#endif

/**
 * @brief I2C 高级传感器支持（BMP280 气压/MPU6050 陀螺仪等）
 * 默认：禁用（仅 ESP32-S3 full 构建启用）
 * 占用：约 15KB Flash（BMP280 ~5KB + MPU6050 ~10KB）
 * RAM：约 500B（驱动实例 + 数据缓存）
 * 需要：Adafruit BMP280 Library, Adafruit MPU6050 Library
 * 说明：支持通过 ACTION_SENSOR_READ 读取气压/温度/海拔/加速度/角速度数据
 */
#ifndef FASTBEE_ENABLE_I2C_SENSORS
    #define FASTBEE_ENABLE_I2C_SENSORS 0
#endif

/**
 * @brief I2C GPIO expander support (PCF8574 in the first implementation)
 * Default: disabled unless the build profile includes the capability.
 * Runtime instances are additionally gated by the ioExpander feature switch.
 */
#ifndef FASTBEE_ENABLE_IO_EXPANDER
    #define FASTBEE_ENABLE_IO_EXPANDER 0
#endif

/**
 * @brief MFRC522 RFID 射频卡模块支持
 * 默认：禁用（仅 ESP32-S3 full 构建启用）
 * 占用：约 12KB Flash
 * RAM：约 200B
 * 需要：MFRC522 Library (SPI)
 * 说明：支持卡片 UID 读取、事件触发（刷卡事件）
 */
#ifndef FASTBEE_ENABLE_RFID
    #define FASTBEE_ENABLE_RFID 0
#endif

/**
 * @brief 红外遥控收发支持
 * 默认：禁用（仅 ESP32-S3 full 构建启用）
 * 占用：约 8KB Flash
 * RAM：约 300B（接收缓冲区）
 * 需要：IRremoteESP8266 Library
 * 说明：支持 NEC/RC5/SONY 等协议的红外解码，可作为事件触发源
 */
#ifndef FASTBEE_ENABLE_IR_REMOTE
    #define FASTBEE_ENABLE_IR_REMOTE 0
#endif

/**
 * @brief 433MHz RF OOK 遥控学习支持
 * 默认：禁用（Standard 及以上构建启用）
 * 占用：约 4KB Flash
 * RAM：约 300B（脉冲缓冲区）
 * 需要：无外部库（纯 GPIO 中断解码）
 * 说明：支持 EV1527/PT2262 风格 OOK 编码的学习、存储和事件触发
 */
#ifndef FASTBEE_ENABLE_RF_LEARN
    #define FASTBEE_ENABLE_RF_LEARN 0
#endif

/**
 * @brief DS1302 实时时钟模块支持
 * 默认：禁用
 * 占用：约 2KB Flash
 * RAM：约 100B
 * 说明：3线接口（CE/IO/SCLK），支持时间读取/设置、涓流充电、31字节RAM
 */
#ifndef FASTBEE_ENABLE_DS1302
    #define FASTBEE_ENABLE_DS1302 0
#endif

/**
 * @brief LCD1602 I2C 字符液晶支持
 * 默认：禁用
 * 占用：约 3KB Flash
 * RAM：约 100B
 * 需要：Wire 库（内置）
 * 说明：通过 PCF8574/PCF8574A 扩展板，支持 16x2 和 20x4 液晶
 */
#ifndef FASTBEE_ENABLE_LCD1602
    #define FASTBEE_ENABLE_LCD1602 0
#endif

// ============================================================================
// 调试功能开关
// ============================================================================

/**
 * @brief 调试日志输出
 * 默认：启用（DEBUG 版本）
 * 建议：发布版本禁用
 */
#ifndef FASTBEE_DEBUG_LOG
#ifdef DEBUG
#define FASTBEE_DEBUG_LOG 1
#else
#define FASTBEE_DEBUG_LOG 0
#endif
#endif

/**
 * @brief 剥离 INFO 级别日志字符串
 * 默认：禁用（保留 INFO 日志）
 * 建议：minimal 配置启用以节省 Flash
 * 节省：约 2-5KB Flash（取决于 INFO 日志数量）
 */
#ifndef FASTBEE_STRIP_INFO_LOGS
#define FASTBEE_STRIP_INFO_LOGS 0
#endif

/**
 * @brief 详细错误信息
 * 默认：启用（DEBUG 版本）
 * 建议：发布版本禁用以节省空间
 */
#ifndef FASTBEE_VERBOSE_ERROR
#ifdef DEBUG
#define FASTBEE_VERBOSE_ERROR 1
#else
#define FASTBEE_VERBOSE_ERROR 0
#endif
#endif

// ============================================================================
// 性能优化选项
// ============================================================================

/**
 * @brief 使用 PSRAM
 * 默认：启用
 * 说明：ESP32 带 PSRAM 的设备可启用
 */
#ifndef FASTBEE_USE_PSRAM
#define FASTBEE_USE_PSRAM 1
#endif

#if FASTBEE_JC_V3_APP && FASTBEE_ENABLE_VOICE_CHAT && !defined(UNIT_TEST)
#if !FASTBEE_USE_PSRAM || !defined(BOARD_HAS_PSRAM) || !FASTBEE_ENABLE_MCP_CONFIG || \
    !FASTBEE_ENABLE_WEB_SERVER || !FASTBEE_ENABLE_WEB_API || !FASTBEE_ENABLE_WEB_STATIC || \
    !FASTBEE_ENABLE_AUTH || !FASTBEE_ENABLE_SESSION || FASTBEE_BOARD_OSPTEK_4PRO
#error "JC V3 voice requires PSRAM and authenticated MCP pairing on the dedicated panel"
#endif
#endif

// Both renderers share the same bounded image and local editing path.
#if FASTBEE_ENABLE_SCREEN_UI && FASTBEE_USE_PSRAM
#include "core/ChipConfig.h"
#endif
#if FASTBEE_ENABLE_SCREEN_UI && FASTBEE_USE_PSRAM && CHIP_HAS_EXPLICIT_TARGET && (CHIP_IS_ESP32S3 || CHIP_IS_ESP32P4)
#define FASTBEE_SCREEN_DESKTOP_EDIT 1
#else
#define FASTBEE_SCREEN_DESKTOP_EDIT 0
#endif

// Optional custom desktop builds only. Screen enablement still belongs to screenPanel.
#ifndef FASTBEE_SCREEN_LVGL
#define FASTBEE_SCREEN_LVGL 0
#endif
#if FASTBEE_SCREEN_LVGL
#include "core/ChipConfig.h"
#if (!FASTBEE_ENABLE_SCREEN_UI || !FASTBEE_USE_PSRAM || \
    (!CHIP_IS_ESP32S3 && !CHIP_IS_ESP32P4))
#error "LVGL desktop requires a P4 or S3 screen with PSRAM"
#endif
#endif

// C1 仅限通用 S3-F16R8 定制镜像。目标和 SDK 的 CSI 支持在采集器中复核。
#ifndef FASTBEE_ENABLE_WIFI_CSI
#define FASTBEE_ENABLE_WIFI_CSI 0
#endif
#ifndef FASTBEE_ENABLE_ESP_NOW
#define FASTBEE_ENABLE_ESP_NOW 0
#endif
#ifndef FASTBEE_ENABLE_UART_FRAMES
#define FASTBEE_ENABLE_UART_FRAMES 0
#endif
#ifndef FASTBEE_ENABLE_LORA_UART
#define FASTBEE_ENABLE_LORA_UART 0
#endif
#ifndef FASTBEE_ENABLE_SD_BACKGROUND
#define FASTBEE_ENABLE_SD_BACKGROUND 0
#endif
#ifndef FASTBEE_ENABLE_SD_AUDIO
#define FASTBEE_ENABLE_SD_AUDIO 0
#endif
#define FASTBEE_EXT_PROTOCOL (FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_LORA_UART)
#define FASTBEE_EXT_MEDIA (FASTBEE_ENABLE_SD_BACKGROUND || FASTBEE_ENABLE_SD_AUDIO)
#if FASTBEE_EXT_PROTOCOL || FASTBEE_EXT_MEDIA || FASTBEE_ENABLE_BLE
// Independent custom images only. The CLI also verifies the named capacity profile.
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ENABLE_WEB_SERVER || !FASTBEE_ENABLE_WEB_API || \
    !FASTBEE_ENABLE_WEB_STATIC || !FASTBEE_ENABLE_AUTH || !FASTBEE_ENABLE_SESSION || \
    FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_BOARD_JC1060P470C || FASTBEE_ENABLE_WIFI_CSI || \
    FASTBEE_ENABLE_ESP_NOW || FASTBEE_ENABLE_CAMERA || FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_VOICE_CHAT
#error "Optional I/O requires a dedicated authenticated general-purpose image"
#endif
#if (FASTBEE_EXT_PROTOCOL + FASTBEE_EXT_MEDIA + FASTBEE_ENABLE_BLE) != 1
#error "Build media, serial protocols and BLE separately"
#endif
#if FASTBEE_MODBUS_SLAVE_ENABLE && FASTBEE_ENABLE_LORA_UART
#error "Modbus slave and LoRa need separate profiles (32 feature slots)"
#endif
#if FASTBEE_EXT_PROFILE == 1
#if FASTBEE_USE_PSRAM || !FASTBEE_ENABLE_UART_FRAMES || FASTBEE_MODBUS_SLAVE_ENABLE
#error "ESP32-F8R0 only admits the serial frame profile"
#endif
#elif FASTBEE_EXT_PROFILE == 2
#if !FASTBEE_USE_PSRAM || !FASTBEE_EXT_MEDIA
#error "S3-F8R8 only admits the media profile"
#endif
#elif FASTBEE_EXT_PROFILE != 3 || !FASTBEE_USE_PSRAM
#error "Missing or inconsistent device extension profile"
#endif
#if !defined(UNIT_TEST)
#include "sdkconfig.h"
#include "core/ChipConfig.h"
#if !CHIP_HAS_EXPLICIT_TARGET || (FASTBEE_EXT_PROFILE == 1 && !CHIP_IS_CLASSIC_ESP32) || \
    (FASTBEE_EXT_PROFILE != 1 && !CHIP_IS_ESP32S3)
#error "Wrong target for this device extension"
#endif
#endif
#if (FASTBEE_EXT_PROTOCOL && !FASTBEE_ENABLE_PERIPH_EXEC) || \
    (FASTBEE_MODBUS_SLAVE_ENABLE && !FASTBEE_ENABLE_MODBUS) || \
    (FASTBEE_ENABLE_LORA_UART && !FASTBEE_ENABLE_UART_FRAMES)
#error "Serial protocol dependencies not compiled"
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND && (!FASTBEE_ENABLE_SCREEN_PANEL || !FASTBEE_ENABLE_SCREEN_UI)
#error "SD backgrounds require the panel renderer and editor"
#endif
#if FASTBEE_ENABLE_SD_AUDIO && (!defined(FASTBEE_SD_I2S_BCLK) || !defined(FASTBEE_SD_I2S_WS) || !defined(FASTBEE_SD_I2S_DOUT))
#error "SD playback requires explicit I2S pins"
#endif
#if FASTBEE_ENABLE_BLE && (!defined(CORE_DEBUG_LEVEL) || CORE_DEBUG_LEVEL > 1)
#error "Disable verbose Arduino BLE library logs before building provisioning"
#endif
#endif
#if FASTBEE_ENABLE_WIFI_CSI && !FASTBEE_CSI_S3_F16R8
#error "WiFi CSI requires the S3-F16R8 profile"
#endif
#if FASTBEE_ENABLE_ESP_NOW && (!FASTBEE_ESPNOW_S3_F16R8 || FASTBEE_ENABLE_WIFI_CSI || !FASTBEE_ENABLE_SERIAL_PROVISION)
#error "ESP-NOW collector requires the dedicated S3-F16R8 profile, local serial and CSI disabled"
#endif
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_USE_PSRAM || \
    !FASTBEE_ENABLE_WEB_SERVER || !FASTBEE_ENABLE_WEB_API || !FASTBEE_ENABLE_WEB_STATIC || \
    !FASTBEE_ENABLE_AUTH || !FASTBEE_ENABLE_SESSION || FASTBEE_BOARD_OSPTEK_4PRO || \
    FASTBEE_ENABLE_CAMERA || FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_VOICE_CHAT || FASTBEE_ENABLE_LORA_UART
#error "Radio trials require the dedicated S3-F16R8 custom profile and authenticated Web UI"
#endif
#endif

/**
 * @brief 日志缓冲区大小（字节）
 * 默认：256
 * 说明：减小可节省 RAM，但可能影响长日志
 */
#ifndef FASTBEE_LOG_BUFFER_SIZE
#define FASTBEE_LOG_BUFFER_SIZE 256
#endif

/**
 * @brief JSON 文档最大大小（字节）
 * 默认：4096
 * 说明：根据实际需求调整
 * 注意：此大小用于 StaticJsonDocument，在栈上分配，避免堆内存碎片
 */
#ifndef FASTBEE_JSON_DOC_SIZE
#define FASTBEE_JSON_DOC_SIZE 4096
#endif

/**
 * @brief 大型 JSON 文档大小（用于配置文件加载等）
 * 默认：8192
 * 说明：用于加载较大的配置文件如 peripherals.json
 */
#ifndef FASTBEE_JSON_DOC_SIZE_LARGE
#define FASTBEE_JSON_DOC_SIZE_LARGE 8192
#endif

/**
 * @brief 安全的 JSON 文档类型
 * ArduinoJson v7 中 JsonDocument 自动管理内存，无需模板参数
 * FASTBEE_JSON_DOC_SIZE 宏仅保留供业务层手动分配缓冲区时参考
 */
#include <ArduinoJson.h>
using FastBeeJsonDoc = JsonDocument;
using FastBeeJsonDocLarge = JsonDocument;

// ============================================================================
// 配置缓存
// ============================================================================

/**
 * @brief ConfigStorage 内存缓存层
 * 默认：启用
 * 说明：避免重复文件 I/O 和 JSON 反序列化，含 LRU 淘汰和 debounce 写入
 */
#ifndef FASTBEE_ENABLE_STORAGE_CACHE
    #define FASTBEE_ENABLE_STORAGE_CACHE 1
#endif

// ============================================================================
// 国际化支持
// ============================================================================

// I18N 是前端兼容宏；固件源码没有对应的条件编译实现，勿将其当作
// 固件裁剪开关使用。

/**
 * @brief Web UI 多语言(中英文切换)支持
 * 默认：禁用（仅显示中文）
 * 启用后：前端显示语言切换选择器，支持中/英文切换
 */
#ifndef FASTBEE_ENABLE_I18N
#define FASTBEE_ENABLE_I18N 0
#endif

// Independent opt-ins for development images. The read-only preview never
// implies a driver, a runtime feature slot or a middleware dependency.
#ifndef FASTBEE_ENABLE_ROBOT_PREVIEW
#define FASTBEE_ENABLE_ROBOT_PREVIEW 0
#endif
#ifndef FASTBEE_ENABLE_ROBOT_CONSOLE
#define FASTBEE_ENABLE_ROBOT_CONSOLE 0
#endif
#ifndef FASTBEE_ENABLE_DC_MOTOR
#define FASTBEE_ENABLE_DC_MOTOR 0
#endif
#ifndef FASTBEE_ENABLE_PCNT
#define FASTBEE_ENABLE_PCNT 0
#endif
#ifndef FASTBEE_ENABLE_PID_CONTROL
#define FASTBEE_ENABLE_PID_CONTROL 0
#endif
#ifndef FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#define FASTBEE_ENABLE_MOTOR_CLOSED_LOOP 0
#endif
#ifndef FASTBEE_ENABLE_IMU_ICM42670P
#define FASTBEE_ENABLE_IMU_ICM42670P 0
#endif
#ifndef FASTBEE_ENABLE_ROBOT_BATTERY
#define FASTBEE_ENABLE_ROBOT_BATTERY 0
#endif
#ifndef FASTBEE_ENABLE_LIDAR_MS200
#define FASTBEE_ENABLE_LIDAR_MS200 0
#endif
#ifndef FASTBEE_ENABLE_LIDAR_FULL_SCAN
#define FASTBEE_ENABLE_LIDAR_FULL_SCAN 0
#endif
#ifndef FASTBEE_ENABLE_CHASSIS
#define FASTBEE_ENABLE_CHASSIS 0
#endif
#ifndef FASTBEE_ENABLE_ODOMETRY
#define FASTBEE_ENABLE_ODOMETRY 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS
#define FASTBEE_ENABLE_MICRO_ROS 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_UDP
#define FASTBEE_ENABLE_MICRO_ROS_UDP 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_SERIAL
#define FASTBEE_ENABLE_MICRO_ROS_SERIAL 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_SCALAR
#define FASTBEE_ENABLE_MICRO_ROS_SCALAR 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_MOTION
#define FASTBEE_ENABLE_MICRO_ROS_MOTION 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_SENSORS
#define FASTBEE_ENABLE_MICRO_ROS_SENSORS 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
#define FASTBEE_ENABLE_MICRO_ROS_ODOMETRY 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS_SCAN
#define FASTBEE_ENABLE_MICRO_ROS_SCAN 0
#endif
#ifndef FASTBEE_ROBOT_DEVELOPMENT
#define FASTBEE_ROBOT_DEVELOPMENT 0
#endif

// Mirror scripts/product-profiles.js for direct firmware builds, including
// host harnesses that do not invoke either builder.
#if FASTBEE_ENABLE_MICROROS || FASTBEE_ENABLE_ROBOT || FASTBEE_ENABLE_MCPWM || FASTBEE_ENABLE_IMU_QMI8658 || \
    FASTBEE_ENABLE_IMU_FUSION
#error "Unverified robot feature or alias not admitted"
#endif
#if (FASTBEE_ENABLE_ROBOT_PREVIEW | FASTBEE_ENABLE_ROBOT_CONSOLE | FASTBEE_ROBOT_DEVELOPMENT | \
     FASTBEE_ENABLE_DC_MOTOR | FASTBEE_ENABLE_PCNT | FASTBEE_ENABLE_PID_CONTROL | FASTBEE_ENABLE_MOTOR_CLOSED_LOOP | \
     FASTBEE_ENABLE_IMU_ICM42670P | FASTBEE_ENABLE_ROBOT_BATTERY | FASTBEE_ENABLE_LIDAR_MS200 | \
     FASTBEE_ENABLE_LIDAR_FULL_SCAN | FASTBEE_ENABLE_CHASSIS | FASTBEE_ENABLE_ODOMETRY | FASTBEE_ENABLE_MICRO_ROS | \
     FASTBEE_ENABLE_MICRO_ROS_UDP | FASTBEE_ENABLE_MICRO_ROS_SERIAL | FASTBEE_ENABLE_MICRO_ROS_SCALAR | \
     FASTBEE_ENABLE_MICRO_ROS_MOTION | FASTBEE_ENABLE_MICRO_ROS_SENSORS | FASTBEE_ENABLE_MICRO_ROS_ODOMETRY | \
     FASTBEE_ENABLE_MICRO_ROS_SCAN) & ~1
#error "Robot feature flags must be 0 or 1"
#endif
#if FASTBEE_ENABLE_ROBOT_CONSOLE != (FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL || \
    FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_ROBOT_BATTERY || \
    FASTBEE_ENABLE_LIDAR_MS200 || FASTBEE_ENABLE_LIDAR_FULL_SCAN || FASTBEE_ENABLE_CHASSIS || \
    FASTBEE_ENABLE_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS) || (FASTBEE_ENABLE_ROBOT_CONSOLE && !FASTBEE_ENABLE_ROBOT_PREVIEW)
#error "Robot modules are not admitted without a dedicated console and matching profile"
#endif
#if FASTBEE_ENABLE_ROBOT_PREVIEW
#include "core/ChipConfig.h"
#if FASTBEE_ENABLE_ROBOT_PREVIEW != 1 || !CHIP_HAS_EXPLICIT_TARGET || !CHIP_IS_ESP32S3 || \
    FASTBEE_ROBOT_PROFILE < 1 || FASTBEE_ROBOT_PROFILE > 6 || \
    ((FASTBEE_ROBOT_PROFILE % 2 == 0) != (FASTBEE_USE_PSRAM != 0)) || \
    FASTBEE_CUSTOM_FEATURES != 1 || FASTBEE_ENABLE_WEB_SERVER != 1 || FASTBEE_ENABLE_WEB_API != 1 || \
    FASTBEE_ENABLE_WEB_STATIC != 1 || FASTBEE_ENABLE_AUTH != 1 || FASTBEE_ENABLE_SESSION != 1 || \
    FASTBEE_ENABLE_PERIPH_EXEC != 1 || \
    FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_BOARD_JC1060P470C || FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW || \
    FASTBEE_ENABLE_CAMERA || FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_VOICE_CHAT || defined(FASTBEE_EXT_PROFILE)
#error "Robot preview requires a matching dedicated ESP32-S3 profile and authenticated Web"
#endif
#elif defined(FASTBEE_ROBOT_PROFILE)
#error "Robot profile requires the preview"
#endif
#if FASTBEE_ROBOT_PROFILE == 5 || FASTBEE_ROBOT_PROFILE == 6
// The two single-slot S3 controllers share a fixed robot and network surface.
#if !FASTBEE_ENABLE_MICRO_ROS || !FASTBEE_ENABLE_MICRO_ROS_SCALAR || \
    (FASTBEE_ENABLE_MICRO_ROS_SERIAL && (!FASTBEE_ENABLE_MICRO_ROS_MOTION || FASTBEE_ENABLE_MICRO_ROS_SCAN)) || \
    !FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || (FASTBEE_ROBOT_PROFILE == 5 && FASTBEE_ENABLE_MICRO_ROS_MOTION) || \
    FASTBEE_ENABLE_MICRO_ROS_MOTION != FASTBEE_ENABLE_MICRO_ROS_SENSORS || \
    FASTBEE_ENABLE_MICRO_ROS_SCAN != FASTBEE_ENABLE_LIDAR_FULL_SCAN || \
    (FASTBEE_ENABLE_MICRO_ROS_SCAN && !FASTBEE_ENABLE_MICRO_ROS_MOTION) || \
    !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || !FASTBEE_ENABLE_IMU_ICM42670P || \
    !FASTBEE_ENABLE_ROBOT_BATTERY || !FASTBEE_ENABLE_LIDAR_MS200 || \
    !FASTBEE_ENABLE_I2C_SENSORS || !FASTBEE_ENABLE_SENSOR_DRIVER || !FASTBEE_ENABLE_GPIO || \
    !FASTBEE_ENABLE_AP_MODE || FASTBEE_ENABLE_OTA || FASTBEE_ENABLE_OTA_FS || \
    (defined(BOARD_HAS_PSRAM) != (FASTBEE_ROBOT_PROFILE == 6))
#error "Expected the complete authenticated S3 F4 robot control configuration"
#endif
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP && (!FASTBEE_ENABLE_DC_MOTOR || !FASTBEE_ENABLE_PCNT || !FASTBEE_ENABLE_PID_CONTROL)
#error "Motor closed loop requires dcMotor, pcnt and pidControl"
#endif
#if FASTBEE_ENABLE_CHASSIS && !FASTBEE_ENABLE_DC_MOTOR
#error "Chassis requires dcMotor"
#endif
#if FASTBEE_ENABLE_ODOMETRY && (!FASTBEE_ENABLE_CHASSIS || !FASTBEE_ENABLE_PCNT)
#error "Odometry requires chassis and pcnt"
#endif
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN && (!FASTBEE_ENABLE_LIDAR_MS200 || !FASTBEE_USE_PSRAM)
#error "Full lidar scan requires lidarMs200 and PSRAM"
#endif
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN && FASTBEE_ROBOT_PROFILE == 2 && \
    (FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL || \
     FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_ROBOT_BATTERY)
#error "S3-F8R8 full lidar scan requires a dedicated lidar-only trial"
#endif
#if FASTBEE_ENABLE_MICRO_ROS
#if (FASTBEE_ROBOT_PROFILE != 4 && FASTBEE_ROBOT_PROFILE != 5 && FASTBEE_ROBOT_PROFILE != 6) || !FASTBEE_ROBOT_DEVELOPMENT
#error "micro-ROS requires a development S3-F16R8 or dedicated F4 control profile"
#endif
#if (FASTBEE_ENABLE_MICRO_ROS_UDP + FASTBEE_ENABLE_MICRO_ROS_SERIAL) != 1
#error "micro-ROS requires exactly one transport"
#endif
#if !FASTBEE_ENABLE_MICRO_ROS_SCALAR && !FASTBEE_ENABLE_MICRO_ROS_MOTION && !FASTBEE_ENABLE_MICRO_ROS_SENSORS && \
    !FASTBEE_ENABLE_MICRO_ROS_ODOMETRY && !FASTBEE_ENABLE_MICRO_ROS_SCAN
#error "micro-ROS requires at least one message group"
#endif
#if (FASTBEE_ENABLE_MICRO_ROS_MOTION && !FASTBEE_ENABLE_CHASSIS) || \
    (FASTBEE_ENABLE_MICRO_ROS_SENSORS && !FASTBEE_ENABLE_IMU_ICM42670P) || \
    (FASTBEE_ENABLE_MICRO_ROS_ODOMETRY && !FASTBEE_ENABLE_ODOMETRY) || \
    (FASTBEE_ENABLE_MICRO_ROS_SCAN && !FASTBEE_ENABLE_LIDAR_FULL_SCAN)
#error "micro-ROS message group requires its local data source"
#endif
#elif FASTBEE_ROBOT_DEVELOPMENT || FASTBEE_ENABLE_MICRO_ROS_UDP || FASTBEE_ENABLE_MICRO_ROS_SERIAL || \
    FASTBEE_ENABLE_MICRO_ROS_SCALAR || FASTBEE_ENABLE_MICRO_ROS_MOTION || FASTBEE_ENABLE_MICRO_ROS_SENSORS || \
    FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SCAN
#error "Robot development marker, transport and message groups require micro-ROS"
#endif

#endif // FEATURE_FLAGS_H
