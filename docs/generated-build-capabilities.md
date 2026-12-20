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
与 Web resolver 的按 false 处理一致；AI 助手入口与 MCP 配置桥由 FASTBEE_ENABLE_MCP_CONFIG 承载，unified_flags 已对全部正式环境显式声明 =1。
AI 页面资产按 aiAssistant 或 mcpConfigBridge 任一包含即发布；出厂 ai.json 另预置在线助手地址与 MCP 基地址，运行时启用仍受功能配置与资源预算约束。

| 派生能力 | esp32-F4R0 | esp32-F8R0 | esp32-F8R8 | esp32c3-F4R0 | esp32s3-F8R0 | esp32c6-F4R0 | esp32c6-F8R0 | esp32s3-F8R8 | esp32s3-F16R0 | esp32s3-F16R8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| AI 助手入口与 MCP 配置桥（aiAssistant ∨ mcpConfigBridge） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| AI 页面资产（pages/ai.html、js/modules/ai.js、css/ai.css，按 Web 资产规则解析） | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 | 包含 |
| 本地模型对话 job（FASTBEE_ENABLE_AI 编译值，未声明按固件默认 0） | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 不含 | 包含 |

## 可重现来源

以下是去 BOM、CRLF 归一为 LF 后的 UTF-8 文本 SHA256，避免 Git 换行策略导致误报；不是镜像或原始字节 SHA256。没有时间戳、绝对路径或设备信息。

| 来源 | 文本 SHA256 |
| --- | --- |
| platformio.ini | 41886b0d3c647b0676bd814a7bcd2908872f64793153f14ce1e481478efcb1b1 |
| scripts/web-profile.js | 04072e3bd2e7312a7adbfd6ab69de161b6f4191316cfa7d769aa1f01909880d6 |
| scripts/generate-build-capabilities.js | 19c0d8666431e8dc6d7d5eebdd43c14e483048466754b33ead4a2e66689137fb |

每环境指纹沿用 Web 发布清单算法，包含解析后的构建定义；不能替代候选输入/源码/镜像哈希。

| 环境 | Web capabilityFingerprint |
| --- | --- |
| esp32-F4R0 | 6a3064f67b77613d13afdbdcb7e06677551847f9a7ef11364ab4cd3bf400f996 |
| esp32-F8R0 | 286373657b71a5729eeb02877c60d60f22709eff5157e039373098caa4158be8 |
| esp32-F8R8 | 19ca81582cde90c0352eb650fe629b811ce9aec284aa2537adf867b03c68982f |
| esp32c3-F4R0 | 5147c3d8fc581dd138c4a495dab3c8502553876df12f607b814beaeada418847 |
| esp32s3-F8R0 | 815633988cd4daece9b552dfde745b57b0884633b0b04fb70d94ed03fd37df8c |
| esp32c6-F4R0 | ad9ccad60fb8cd9c97b5acefd7f30526081940d07d02215130efbc5341a47500 |
| esp32c6-F8R0 | 0016d6d0e8655d2be735b17dfee6e5e554d0ad2f1f6c5cd46fce05e2385ff9aa |
| esp32s3-F8R8 | 8a4311e68ff436132afc097850cfe47dd32393cd978eceb3db1b5af858b2ba06 |
| esp32s3-F16R0 | fd7215f3c40be3957cf2a80ad53fcafec7ba27ee4c22ac07ea4876572a3b3a4e |
| esp32s3-F16R8 | c87d2b6c4a70e1b7c5883bb03d9761399493e048b50197308731640e1836a17a |
