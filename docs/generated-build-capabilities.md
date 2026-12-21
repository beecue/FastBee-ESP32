<!-- generated: scripts/generate-build-capabilities.js; do not edit tables -->
# 自动生成的构建环境与 Web 能力矩阵

> 本表从当前工作区 platformio.ini 和现有 Web 能力解析器生成，不是发布成功、实例可用或实物支持证明。

刷新：node scripts/generate-build-capabilities.js --write；只读校验：node scripts/generate-build-capabilities.js --check。
现有 validate-build-matrix.js / Host static 同时检查本表是否过期。运行时 features.json、预算、依赖、初始化和设备接线不参与本表生成。

## 构建环境

Flash/PSRAM 数字来自环境命名，不是设备探测；PlatformIO board 是构建定义，不是已验收的成品板修订。RGB 专用固件不在 canonical 表中。

| 环境 | PlatformIO board | 命名 Flash MB | 命名 PSRAM MB | 分区文件 |
| --- | --- | ---: | ---: | --- |
| esp32-F4R0 | esp32dev | 4 | 0 | partitions/4MB.csv |
| esp32-F8R0 | esp32dev | 8 | 0 | partitions/8MB.csv |
| esp32-F8R8 | esp32dev | 8 | 8 | partitions/8MB.csv |
| esp32c3-F4R0 | esp32-c3-devkitm-1 | 4 | 0 | partitions/4MB.csv |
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

| 能力 / 构建宏 | esp32-F4R0 | esp32-F8R0 | esp32-F8R8 | esp32c3-F4R0 | esp32s3-F8R0 | esp32c6-F4R0 | esp32c6-F8R0 | esp32s3-F8R8 | esp32s3-F16R0 | esp32s3-F16R8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| webServer / FASTBEE_ENABLE_WEB_SERVER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| webStatic / FASTBEE_ENABLE_WEB_STATIC | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| webApi / FASTBEE_ENABLE_WEB_API | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| auth / FASTBEE_ENABLE_AUTH | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| session / FASTBEE_ENABLE_SESSION | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| mqtt / FASTBEE_ENABLE_MQTT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| mdns / FASTBEE_ENABLE_MDNS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| apMode / FASTBEE_ENABLE_AP_MODE | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| periphExec / FASTBEE_ENABLE_PERIPH_EXEC | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| gpio / FASTBEE_ENABLE_GPIO | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| commandScript / FASTBEE_ENABLE_COMMAND_SCRIPT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| sensorDriver / FASTBEE_ENABLE_SENSOR_DRIVER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ds18b20 / FASTBEE_ENABLE_DS18B20 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| modbus / FASTBEE_ENABLE_MODBUS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcd / FASTBEE_ENABLE_LCD | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcdGb2312 / FASTBEE_ENABLE_LCD_GB2312 | 包含 | 包含 | 包含 | 包含 | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 |
| neopixel / FASTBEE_ENABLE_NEOPIXEL | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| sevenSegment / FASTBEE_ENABLE_SEVEN_SEGMENT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| rfid / FASTBEE_ENABLE_RFID | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| i2cSensors / FASTBEE_ENABLE_I2C_SENSORS | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ioExpander / FASTBEE_ENABLE_IO_EXPANDER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| irRemote / FASTBEE_ENABLE_IR_REMOTE | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| rfLearn / FASTBEE_ENABLE_RF_LEARN | 裁剪 | 包含 | 包含 | 包含 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| ds1302 / FASTBEE_ENABLE_DS1302 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| lcd1602 / FASTBEE_ENABLE_LCD1602 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ruleScript / FASTBEE_ENABLE_RULE_SCRIPT | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| deviceControl / FASTBEE_ENABLE_DEVICE_CONTROL | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| screenPanel / FASTBEE_ENABLE_SCREEN_PANEL | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| audio / FASTBEE_ENABLE_AUDIO | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| voiceChat / FASTBEE_ENABLE_VOICE_CHAT | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| remoteResources / FASTBEE_ENABLE_REMOTE_RESOURCES | 裁剪 | 包含 | 包含 | 裁剪 | 裁剪 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 |
| ota / FASTBEE_ENABLE_OTA | 裁剪 | 包含 | 包含 | 裁剪 | 包含 | 裁剪 | 包含 | 包含 | 包含 | 包含 |
| otaFs / FASTBEE_ENABLE_OTA_FS | 裁剪 | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 裁剪 | 未实现（宏已声明启用） | 裁剪 | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 未实现（宏已声明启用） | 未实现（宏已声明启用） |
| logViewer / FASTBEE_ENABLE_LOG_VIEWER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| fileLogging / FASTBEE_ENABLE_FILE_LOGGING | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| userAdmin / FASTBEE_ENABLE_USER_ADMIN | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| configTransfer / FASTBEE_ENABLE_CONFIG_TRANSFER | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ble / FASTBEE_ENABLE_BLE | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 | 裁剪 |
| serialProvision / FASTBEE_ENABLE_SERIAL_PROVISION | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| ethernet / FASTBEE_ENABLE_ETHERNET | 裁剪 | 包含 | 包含 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| cellular / FASTBEE_ENABLE_CELLULAR | 裁剪 | 包含 | 包含 | 裁剪 | 包含 | 裁剪 | 裁剪 | 包含 | 包含 | 包含 |
| i18n / FASTBEE_ENABLE_I18N | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| aiAssistant / FASTBEE_ENABLE_AI | 未声明 | 未声明 | 未声明 | 未声明 | 裁剪 | 未声明 | 未声明 | 未声明 | 裁剪 | 包含 |
| mcpConfigBridge / FASTBEE_ENABLE_MCP_CONFIG | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |

## AI 助手能力语义

以下派生状态由上方构建宏与 Web 资产规则显式计算，不是独立构建宏。
FASTBEE_ENABLE_AI 显示“未声明”不得读作设备没有 AI 助手：该宏在 FeatureFlags.h 的固件默认值为 0（不编译本地模型对话 job），
与 Web resolver 的按 false 处理一致；设备配置中的 MCP 页签由 FASTBEE_ENABLE_MCP_CONFIG 承载，unified_flags 已对全部正式环境显式声明 =1。
旧 AI 工作台菜单和页面不再发布；MCP 分片与运行时只按 mcpConfigBridge 发布。出厂 device.json 的 ai 子对象预置在线助手地址与 MCP 基地址。

| 派生能力 | esp32-F4R0 | esp32-F8R0 | esp32-F8R8 | esp32c3-F4R0 | esp32s3-F8R0 | esp32c6-F4R0 | esp32c6-F8R0 | esp32s3-F8R8 | esp32s3-F16R0 | esp32s3-F16R8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 设备配置 MCP 页签与配置桥（mcpConfigBridge） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| MCP 配置资产（pages/fragments/device-mcp.html、js/modules/device-mcp.js，按 Web 资产规则解析） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| 本地模型对话 job（FASTBEE_ENABLE_AI 编译值，未声明按固件默认 0） | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 包含 |

## 可重现来源

以下是去 BOM、CRLF 归一为 LF 后的 UTF-8 文本 SHA256，避免 Git 换行策略导致误报；不是镜像或原始字节 SHA256。没有时间戳、绝对路径或设备信息。

| 来源 | 文本 SHA256 |
| --- | --- |
| platformio.ini | 7f17e5302e64edc0e9302a54f8e19b38afc6044a18d7cf0eb95bc93591d31cda |
| scripts/web-profile.js | f70cac1fe0135834d5cf1fef680ba48bbf019267c6a0aea0c6065e18e05ac43c |
| scripts/generate-build-capabilities.js | c1e718987293b01aa27b50c671f7e8015e32ca40bb479b1996d4b8e3e61f7561 |

每环境指纹沿用 Web 发布清单算法，包含解析后的构建定义；不能替代候选输入/源码/镜像哈希。

| 环境 | Web capabilityFingerprint |
| --- | --- |
| esp32-F4R0 | 35664682d8b7b613fe5eefb48ac4c2f5f40f64bdbae0f358071db26ad4146403 |
| esp32-F8R0 | 2c2ae8e4ce83b04bb0070feb35fdec138051fe092104e42b2ea4d20842f19df2 |
| esp32-F8R8 | 1372750152c673aafac25a5b9de3cedc6b4c1035d59e99ec0efa243663300072 |
| esp32c3-F4R0 | a5e36c601ace14554eaac09759e59fd6816293dda5e1815274e4ceb0d724cd99 |
| esp32s3-F8R0 | 55017f960464a2bed0d2491cf368a769d4896040ce5c06f319468f528a4a6bc0 |
| esp32c6-F4R0 | dd9baacc9c156c322618178bf071dc627c7a399df016fdc0dfa7b0121b9d2b77 |
| esp32c6-F8R0 | 6a74b90d6559224a971d964858b55974b5e4fd380a7e007d560386e7edc988d9 |
| esp32s3-F8R8 | fe93d5d1a11247adc6f31aff0f0f8faab6bf65c706eae99fa280baa6940d95b8 |
| esp32s3-F16R0 | a3dcf84b87052d5db9aaa4361a2455cce552c63d8599de62c7486e52e2446349 |
| esp32s3-F16R8 | fb527ffa1c0f1adc1b0ddae131875ecc53df9ecf8e41233c2dc6eeafd53b9ec5 |
