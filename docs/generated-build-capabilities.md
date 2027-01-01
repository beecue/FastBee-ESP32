<!-- generated: scripts/generate-build-capabilities.js; do not edit tables -->
# 自动生成的构建环境与 Web 能力矩阵

> 本表从当前工作区 platformio.ini 和现有 Web 能力解析器生成，不是发布成功、实例可用或实物支持证明。

刷新：node scripts/generate-build-capabilities.js --write；只读校验：node scripts/generate-build-capabilities.js --check。
现有 validate-build-matrix.js / Host static 同时检查本表是否过期。运行时 features.json、预算、依赖、初始化和设备接线不参与本表生成。

## 构建环境

**esp32s3-F4R0 仅供独立开发验证。** 其余十项为常规构建环境。串口遥测 `-ros` 候选是独立工程，不能使用本表判断兼容性。

Flash/PSRAM 数字来自环境命名，不是设备探测；PlatformIO board 是构建定义，不是已验收的成品板修订。RGB 专用固件不在 canonical 表中。

| 环境 | PlatformIO board | 命名 Flash MB | 命名 PSRAM MB | 分区文件 |
| --- | --- | ---: | ---: | --- |
| esp32-F4R0 | esp32dev | 4 | 0 | partitions/4MB.csv |
| esp32-F8R0 | esp32dev | 8 | 0 | partitions/8MB.csv |
| esp32-F8R8 | esp32dev | 8 | 8 | partitions/8MB.csv |
| esp32c3-F4R0 | esp32-c3-devkitm-1 | 4 | 0 | partitions/4MB.csv |
| esp32s3-F4R0 | esp32-s3-devkitc-1 | 4 | 0 | partitions/4MB.csv |
| esp32s3-F8R0 | esp32-s3-devkitc-1 | 8 | 0 | partitions/8MB.csv |
| esp32c6-F4R0 | esp32-c6-devkitc-1 | 4 | 0 | partitions/4MB.csv |
| esp32c6-F8R0 | esp32-c6-devkitc-1 | 8 | 0 | partitions/8MB.csv |
| esp32s3-F8R8 | esp32-s3-devkitc-1 | 8 | 8 | partitions/8MB.csv |
| esp32s3-F16R0 | esp32-s3-devkitc-1 | 16 | 0 | partitions/16MB.csv |
| esp32s3-F16R8 | esp32-s3-devkitc1-n16r8 | 16 | 8 | partitions/16MB.csv |

## Web 发布能力

包含/裁剪表示显式构建宏经现有 Web resolver 解析后的资源选择。未声明表示宏未显式定义，Web resolver 按 false 处理；不能据此声称 C++ 默认宏或运行功能也关闭。
otaFs 的旧宏保留分区/发布配置兼容；即使宏为 1，当前无文件系统 OTA 写入实现，有效能力仍为 false，表中标为未实现，不影响 OTA 固件升级父能力。
某资源还可能有组合依赖；本表不将所有宏映射为独立页面。外设类型、驱动型号、动作目标、整板资源与 E2～E5 验收须另按生产契约核验。

| 能力 / 构建宏 | esp32-F4R0 | esp32-F8R0 | esp32-F8R8 | esp32c3-F4R0 | esp32s3-F4R0 | esp32s3-F8R0 | esp32c6-F4R0 | esp32c6-F8R0 | esp32s3-F8R8 | esp32s3-F16R0 | esp32s3-F16R8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| webServer / FASTBEE_ENABLE_WEB_SERVER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| webStatic / FASTBEE_ENABLE_WEB_STATIC | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| webApi / FASTBEE_ENABLE_WEB_API | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| wifiMap / FASTBEE_ENABLE_WIFI_MAP | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 包含 |
| wifiCsi / FASTBEE_ENABLE_WIFI_CSI | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| espNow / FASTBEE_ENABLE_ESP_NOW | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| sensorTrends / FASTBEE_ENABLE_SENSOR_TRENDS | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 包含 |
| engineeringPreview / FASTBEE_ENABLE_ENGINEERING_PREVIEW | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 包含 |
| auth / FASTBEE_ENABLE_AUTH | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| session / FASTBEE_ENABLE_SESSION | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| mqtt / FASTBEE_ENABLE_MQTT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| mdns / FASTBEE_ENABLE_MDNS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| apMode / FASTBEE_ENABLE_AP_MODE | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| periphExec / FASTBEE_ENABLE_PERIPH_EXEC | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| gpio / FASTBEE_ENABLE_GPIO | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| commandScript / FASTBEE_ENABLE_COMMAND_SCRIPT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| sensorDriver / FASTBEE_ENABLE_SENSOR_DRIVER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ds18b20 / FASTBEE_ENABLE_DS18B20 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| modbus / FASTBEE_ENABLE_MODBUS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcd / FASTBEE_ENABLE_LCD | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcdGb2312 / FASTBEE_ENABLE_LCD_GB2312 | 包含 | 包含 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 |
| neopixel / FASTBEE_ENABLE_NEOPIXEL | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| sevenSegment / FASTBEE_ENABLE_SEVEN_SEGMENT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| rfid / FASTBEE_ENABLE_RFID | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| i2cSensors / FASTBEE_ENABLE_I2C_SENSORS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ioExpander / FASTBEE_ENABLE_IO_EXPANDER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| irRemote / FASTBEE_ENABLE_IR_REMOTE | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| rfLearn / FASTBEE_ENABLE_RF_LEARN | 裁剪 | 包含 | 包含 | 包含 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| ds1302 / FASTBEE_ENABLE_DS1302 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcd1602 / FASTBEE_ENABLE_LCD1602 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ruleScript / FASTBEE_ENABLE_RULE_SCRIPT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| deviceControl / FASTBEE_ENABLE_DEVICE_CONTROL | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| screenPanel / FASTBEE_ENABLE_SCREEN_PANEL | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| camera / FASTBEE_ENABLE_CAMERA | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| audio / FASTBEE_ENABLE_AUDIO | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| voiceChat / FASTBEE_ENABLE_VOICE_CHAT | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| remoteResources / FASTBEE_ENABLE_REMOTE_RESOURCES | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| ota / FASTBEE_ENABLE_OTA | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 | 裁剪 | 包含 | 包含 | 包含 | 包含 |
| otaFs / FASTBEE_ENABLE_OTA_FS | 裁剪 | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 裁剪 | 裁剪 | 未实现（宏已声明启用） | 裁剪 | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 未实现（宏已声明启用） |
| logViewer / FASTBEE_ENABLE_LOG_VIEWER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| fileLogging / FASTBEE_ENABLE_FILE_LOGGING | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| userAdmin / FASTBEE_ENABLE_USER_ADMIN | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| configTransfer / FASTBEE_ENABLE_CONFIG_TRANSFER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ble / FASTBEE_ENABLE_BLE | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| serialProvision / FASTBEE_ENABLE_SERIAL_PROVISION | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ethernet / FASTBEE_ENABLE_ETHERNET | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| cellular / FASTBEE_ENABLE_CELLULAR | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| i18n / FASTBEE_ENABLE_I18N | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| aiAssistant / FASTBEE_ENABLE_AI | 未声明 | 未声明 | 未声明 | 未声明 | 裁剪 | 裁剪 | 未声明 | 未声明 | 未声明 | 裁剪 | 裁剪 |
| mcpConfigBridge / FASTBEE_ENABLE_MCP_CONFIG | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| modbusSlave / FASTBEE_MODBUS_SLAVE_ENABLE | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| uartFrames / FASTBEE_ENABLE_UART_FRAMES | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| loraUart / FASTBEE_ENABLE_LORA_UART | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| sdBackground / FASTBEE_ENABLE_SD_BACKGROUND | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| sdAudio / FASTBEE_ENABLE_SD_AUDIO | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| dcMotor / FASTBEE_ENABLE_DC_MOTOR | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| pcnt / FASTBEE_ENABLE_PCNT | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| pidControl / FASTBEE_ENABLE_PID_CONTROL | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| motorClosedLoop / FASTBEE_ENABLE_MOTOR_CLOSED_LOOP | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| imuIcm42670p / FASTBEE_ENABLE_IMU_ICM42670P | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| robotBattery / FASTBEE_ENABLE_ROBOT_BATTERY | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| lidarMs200 / FASTBEE_ENABLE_LIDAR_MS200 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| lidarFullScan / FASTBEE_ENABLE_LIDAR_FULL_SCAN | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| chassis / FASTBEE_ENABLE_CHASSIS | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| odometry / FASTBEE_ENABLE_ODOMETRY | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRos / FASTBEE_ENABLE_MICRO_ROS | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosUdp / FASTBEE_ENABLE_MICRO_ROS_UDP | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosSerial / FASTBEE_ENABLE_MICRO_ROS_SERIAL | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosScalar / FASTBEE_ENABLE_MICRO_ROS_SCALAR | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosMotion / FASTBEE_ENABLE_MICRO_ROS_MOTION | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosSensors / FASTBEE_ENABLE_MICRO_ROS_SENSORS | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosOdometry / FASTBEE_ENABLE_MICRO_ROS_ODOMETRY | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| microRosScan / FASTBEE_ENABLE_MICRO_ROS_SCAN | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| robotPreview / FASTBEE_ENABLE_ROBOT_PREVIEW | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |
| robotConsole / FASTBEE_ENABLE_ROBOT_CONSOLE | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 | 未声明 |

## AI 助手能力语义

以下派生状态由上方构建宏与 Web 资产规则显式计算，不是独立构建宏。
FASTBEE_ENABLE_AI 显示“未声明”不得读作设备没有 AI 助手：该宏在 FeatureFlags.h 的固件默认值为 0（不编译本地模型对话 job），
与 Web resolver 的按 false 处理一致。正式环境均关闭本地对话，设备配置中的 MCP 页签由 FASTBEE_ENABLE_MCP_CONFIG 承载，unified_flags 已对全部正式环境显式声明 =1。
旧 AI 工作台菜单和页面不再发布；MCP 分片与运行时只按 mcpConfigBridge 发布。出厂 device.json 的 ai 子对象预置在线助手地址与 MCP 基地址。

| 派生能力 | esp32-F4R0 | esp32-F8R0 | esp32-F8R8 | esp32c3-F4R0 | esp32s3-F4R0 | esp32s3-F8R0 | esp32c6-F4R0 | esp32c6-F8R0 | esp32s3-F8R8 | esp32s3-F16R0 | esp32s3-F16R8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 设备配置 MCP 页签与配置桥（mcpConfigBridge） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| MCP 配置资产（pages/fragments/device-mcp.html、js/modules/device-mcp.js，按 Web 资产规则解析） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| 本地模型对话 job（FASTBEE_ENABLE_AI 编译值，未声明按固件默认 0） | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 |

## 可重现来源

以下是去 BOM、CRLF 归一为 LF 后的 UTF-8 文本 SHA256，避免 Git 换行策略导致误报；不是镜像或原始字节 SHA256。没有时间戳、绝对路径或设备信息。

| 来源 | 文本 SHA256 |
| --- | --- |
| platformio.ini | 01ced0a822e2ce969b476e9e86dfd33f66fa39500e645a2d4bb7944c7a42e304 |
| scripts/web-profile.js | 58d9d535b922653d776f3e4e856c9279655d9eb354d7979c7fb0d88e105bccf9 |
| scripts/optional-device-features.js | 0cc7a1847cdf7c5c3ee378a9e71ec96bb250a52f040bc121059ce5db78a42b4e |
| scripts/product-profiles.js | c97f2e3697e8fd40ecf2c08b05102066a7e228e73dd3bc9d2a0f61fa6b56b589 |
| scripts/generate-build-capabilities.js | 86aa3a236eee947567f58933c983d64fb62b93a8c9acc46be9245fd034523162 |

每环境指纹沿用 Web 发布清单算法，包含解析后的构建定义；不能替代候选输入/源码/镜像哈希。

| 环境 | Web capabilityFingerprint |
| --- | --- |
| esp32-F4R0 | b11e4e74a3233d982e06c2f46bb79a967c76fd55329653612cd799b76105968e |
| esp32-F8R0 | 8c68a6dac675c0750079defec8e7c2cf9acdeba28df5e826d009109b310e92bf |
| esp32-F8R8 | 39b071557216d70fdcee855bbe8f0f019ca8aee5055e3a25d1905c3b6e2d37be |
| esp32c3-F4R0 | 03b599b145815152c1d95f7ec8871318f0f7ae98979d6a2c65a81134e840cea5 |
| esp32s3-F4R0 | 0acbb2c35132685ac5c804303fa12453222e7fd5e075597c569b03cb676b5977 |
| esp32s3-F8R0 | a8893baed68d55566de590424e4ae2032a5c2068e98b38d22db9a34798a88741 |
| esp32c6-F4R0 | 4e53f477f3c96441880c1cfb1038bcb37b99190a1062f74c6b363f6356126691 |
| esp32c6-F8R0 | 8ac27426c7040a20e6ea907b9a7657d99902ab1abba4a2f999f3dd2242f3d7c9 |
| esp32s3-F8R8 | 5cddd92c72c87f1359851796d830d608ef89635d9f90b6019db735b0b2864c81 |
| esp32s3-F16R0 | ade6dc58c3c88369b377541bac0fd303b3b3c6a074de5620107f2785d6ca0de4 |
| esp32s3-F16R8 | 4e7fa8f7d41806b2b57e0f2c8be1cb24882efed1b36b71ec452d97cc3cccc1a2 |
