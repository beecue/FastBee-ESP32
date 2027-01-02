[简体中文](./README.md) | [English](./README.en.md)

# FastBee-ESP32

> 面向 ESP32 系列的零代码 Web 物联网固件。烧录后通过浏览器完成配网、外设、协议和自动化规则配置。

[![License: AGPL-3.0](https://img.shields.io/badge/License-AGPL%203.0-blue.svg)](LICENSE)

[快速开始](#快速开始) · [构建环境](#支持的构建环境) · [设备配置样例](docs/examples/README.md) · [开发与测试](scripts/README.md) · [源码仓库](https://gitee.com/beecue/fastbee-esp32) · [CI](.github/workflows/ci.yml)

## 能做什么

- **浏览器管理**：本地 Web 控制台提供设备状态、网络、外设、协议、日志和配置备份。
- **多种联网**：所有发布环境支持 WiFi AP/STA；部分 ESP32/ESP32-S3 环境还支持 W5500 以太网和 EC801E-CN 4G，需对应硬件并在运行时启用。
- **外设接入**：GPIO、ADC/PWM、DHT、DS18B20、AHT20、SHT31、BH1750、BMP280、MPU6050、OLED、LCD1602、TM1637、NeoPixel、舵机、步进电机、RFID、红外、433MHz RF、Modbus 设备等。
- **本地自动化**：平台、定时、事件、轮询 4 类触发器；动作覆盖 GPIO、PWM/DAC、传感器读取、Modbus、显示、电机、脚本和事件上报。
- **屏幕面板**支持在浏览器中编排页面、绑定数据并预览布局。预览不会操作实物，触摸和输出需在匹配的板卡上验证。
- **设备维护**：认证与会话、健康监控、低内存保护、SSE 实时推送、配置导入导出，以及带 A/B 分区设备的 OTA。

当前发布固件的设备通信协议为 **MQTT/MQTTS 和 Modbus RTU 主站**。Modbus RTU 主站与 IoT 平台之间支持 **JSON 结构化数据** 和 **原始 HEX 帧透传** 两种双向数据格式，由协议配置中的 `modbusRtu.transferType` 运行时切换（`0=JSON`，`1=透传`）：JSON 模式按寄存器映射上报 `[{"id","value"}]` 并解析平台下行写指令；透传模式上报校验通过的原始 ADU 帧，平台也可直接下发 HEX/二进制 RTU 帧读写从站。设备 Web 管理、HTTP NTP 和 HTTP OTA 不等同于通用 HTTP 上报协议；原始 TCP、Modbus TCP、CoAP 和通用 HTTP 客户端不属于当前发布能力。

### 初始化与 AI 辅助配置

新设备可以从[初始化向导](https://www.fastbee.cn/doc/device-onboarding.html)开始。在启动配网窗口内，设备应答就绪后才能通过串口发送 WiFi 配置。已有设备升级前先备份配置，并核对芯片、容量、分区与当前应用槽。

十个正式环境均提供“设备配置 → MCP 配置”。保持设备管理页面打开，按提示连接[硬件 AI 助手](https://www.fastbee.cn/doc/ai-assistant.html)。确认设备编号，先预览草案再核对回读。十个环境均已关闭设备侧模型对话。配对码和密码不要粘贴到对话里。

## 工作方式

```mermaid
flowchart LR
  A[烧录合并固件] --> B[连接 FastBee AP]
  B --> C[浏览器登录并配置 WiFi]
  C --> D[添加外设/配置 MQTT 或 Modbus]
  D --> E[创建规则并启用功能]
  E --> F[本地 Web 监控或平台联动]
```

固件采用统一架构：发布环境共享 `unified_flags` 功能基线，OTA、以太网、4G、红外等硬件相关能力再由各环境覆盖或裁剪；运行时由 `features.json` 和 `FeatureBudget` 决定是否启用。“已编译”不等于“已启用”。

## 支持的构建环境

构建环境以 [`platformio.ini`](platformio.ini) 为准；发布合并固件清单由 FastBee-doc 的 `docs/device/fim/manifest.json` 维护（同步流程见 AGENTS.md「发布与在线烧录同步」）：

| 环境 | 芯片 | Flash | PSRAM | OTA | 用途 |
| --- | --- | ---: | ---: | :---: | --- |
| `esp32-F4R0` | ESP32 | 4MB | 无 | 否 | 4MB 通用节点，默认环境 |
| `esp32-F8R0` | ESP32 | 8MB | 无 | 是 | ESP32-WROOM 8MB OTA 节点 |
| `esp32-F8R8` | ESP32 | 8MB | 8MB | 是 | ESP32-WROVER 网关/缓存节点 |
| `esp32c3-F4R0` | ESP32-C3 | 4MB | 无 | 否 | 低成本 WiFi 节点 |
| `esp32c6-F4R0` | ESP32-C6 | 4MB | 无 | 否 | WiFi 6 低成本节点 |
| `esp32c6-F8R0` | ESP32-C6 | 8MB | 无 | 是 | WiFi 6 OTA 节点 |
| `esp32s3-F8R0` | ESP32-S3 | 8MB | 无 | 是 | S3 无 PSRAM OTA 节点 |
| `esp32s3-F8R8` | ESP32-S3 | 8MB | 8MB | 是 | S3 主力开发/控制器 |
| `esp32s3-F16R0` | ESP32-S3 | 16MB | 无 | 是 | S3 16MB 无 PSRAM OTA 节点 |
| `esp32s3-F16R8` | ESP32-S3 | 16MB | 8MB | 是 | 大容量网关/控制器 |

以上 10 个环境均属于正式发布矩阵；环境名中的 `F` 表示 Flash 容量，`R` 表示 PSRAM 容量，`R0` 代表无 PSRAM。标准命名不再使用 `F8R4`，`R8` 统一表示 8MB PSRAM；4MB PSRAM 仅作为自定义厂商配置保留。

项目按主控和容量命名，共 5 个系列、12 个环境。另两项为板级验证中的 ESP32-P4 目标，暂不提供常规下载。幻尔 P4+C5 对应 `esp32p4-F16R32`，微雪 7B 和 7B-C 对应 `esp32p4-F32R32`。其他 P4+C6 需实测容量后选型。联网芯片不决定主控容量。

**独立开发目标**　`esp32s3-F4R0` 面向 4 MiB Flash、无 PSRAM 的通用 S3，保留零代码配置。`esp32s3-F4R0-ros` 与亚博四电机版 `esp32s3-F4R2-ros` 为单独的串口遥测候选。三者都不提供常规下载。需要机器人管理页和本地驾驶时，参见[分档方案](docs/micro-ros-robot-peripherals-plan-20261231.md)与[构建限制](docs/robot-micro-ros-build.md)。

OSPTek 4 Pro 使用 `esp32s3-F16R8` 和 `osptek-touch-lcd-4-pro` 硬件档案。旧环境名可用于识别原镜像。烧录时还须匹配分区、PSRAM 总线、屏幕、触摸、音频和板卡修订，不能直接刷入同容量通用镜像。

4MB 环境使用单 app 分区，因此不提供 OTA；8MB/16MB 环境使用 `app0/app1` A/B 分区。`esp32-F4R0`、`esp32c3-F4R0`、`esp32c6-F4R0` 和 `esp32c6-F8R0` 不编译以太网与 4G；其他环境仍需对应硬件和运行时开关。编译/用户开关查看 `/api/features/status`，最终运行状态查看 `/api/system/status`。

[自动生成的构建环境与 Web 能力矩阵](docs/generated-build-capabilities.md) 从当前配置生成，并由现有静态门禁检测过期；其中宏和资源选择不代表实物验证或运行时已初始化。

选板时核对芯片、实际 Flash/PSRAM 容量、总线模式和分区。2MB/4MB PSRAM 模组不能按 R8 使用。RGB 触屏需专用构建，通用 S3 镜像不能代替。厂商自定义环境须单独验证驱动、接线、供电和 OTA 布局，不计入正式矩阵。详见[版本对比](https://www.fastbee.cn/doc/device/v2/getting-started/edition-comparison.html)。

## 快速开始

### 1. 在线烧录

**已有配置的设备**请先阅读下方[升级与备份要求](#2-从源码编译和烧录)。出厂合并镜像包含文件系统，直接烧录可能覆盖现场配置。

新设备打开[在线烧录工具](https://www.fastbee.cn/doc/esp32-flasher.html)，选择与芯片、Flash、PSRAM 和板卡档案匹配的合并固件，地址保持 `0x0`。如果自动复位失败，按一次 `EN/RST`。部分开发板需要按住 `BOOT` 后再开始烧录。

### 2. 从源码编译和烧录

十个正式环境默认由 ESP-IDF 5.5.4 编译，Arduino ESP32 3.3.8 作为组件提供 `setup()/loop()` 和外设库。构建、CI、归档和部署使用同一套业务源码，保留 PlatformIO 作为同源对照及显式回退入口。出厂镜像不得用于保配置升级。

首次检出准备 Git、Node.js 20+ 和 Python 3.11，执行 `npm ci`，再按[混合构建与同源对照](scripts/README.md#08g-esp-idf-混合构建与同源对照)安装锁定的 PlatformIO 工具链、独立 IDF Python 环境及组件。全新克隆不含生成好的 `data/www/*.gz`，构建时自动生成 Web 资源。

```powershell
# 预览所选环境的推荐编译项和当前配置，不写入 platformio.ini
npm run configure:features -- esp32s3-F8R8

# 指定单个环境并比较两套镜像，省略环境名时抽测 ESP32 F4R0 和 S3 F16R8
npm run test:firmware -- esp32s3-F8R8

# 显式回退构建，仅使用 PlatformIO
npm run test:firmware:pio -- esp32s3-F8R8

# 只构建，不烧录
powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env esp32s3-F8R8 -BuildOnly
```

**升级已配置设备前**，核对设备身份、实际分区表和活动 OTA 槽，备份同一设备的全部配置与非 Web 文件，确认新分区能容纳恢复内容。上传 LittleFS 会重写整个文件系统分区。`-SkipFs` 仅跳过该写入，不能保证保留配置。旧布局迁移不能只用 OTA 或 `-SkipFs`。

| Flash | 需要识别的布局变化 |
| --- | --- |
| 4MB | app0 大小从 `0x330000` 改为 `0x340000`，LittleFS 起点变为 `0x350000`，容量 704 KiB |
| 8MB | app1 起点从 `0x390000` 移至 `0x3B0000`，LittleFS 起点从 `0x710000` 移至 `0x750000`，容量从 960 KiB 减至 704 KiB |

布局变化时按[分区说明](partitions/README.md)核对目标，执行完整固件和文件系统迁移，恢复同机备份并回读验证。以下示例仅用于已获授权且布局一致的设备。先将占位符替换为实测参数，MAC 摘要按六个原始字节计算。发布时固件与 LittleFS 资源须匹配。

```powershell
powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env "<env>" -Port "<serial-port>" `
    -FieldBackup "<same-board-full.bin>" -ExpectedBackupSha256 "<backup-sha256>" `
    -ExpectedMacSha256 "<mac-sha256>" -ExpectedPsramMiB <measured-MiB>
```

`-SkipFirmware` 跳过固件写入。需要使用同源 PIO 参考应用时，在上例保留全部现场参数并追加 `-Framework pio`。已配置设备禁止使用无备份的 PIO 直接上传。

### 3. 首次配置

1. 设备启动后会进入 AP 模式；`apSSID` 为空时热点名为 `设备名-芯片ID前6位`，恢复出厂设置后的固定名称为 `fastbee-ap`，密码均为 `admin123`。
2. 手机或电脑连接热点，访问 `http://192.168.4.1`。
3. 使用 `admin / admin123` 登录，立即修改密码。
4. 在“网络配置”中填写 WiFi，保存后设备切换到 STA；之后可通过路由器 IP 或 `http://fastbee.local` 访问。
5. 在“功能配置”中按需启用功能，再添加外设、配置 MQTT/Modbus 和外设执行规则。

### 4. 可选：接入 MCP 与设备 AI

1. 登录设备管理页，进入“设备配置 → MCP 配置”，等待连接器上线。十个正式环境都使用在线助手，升级时保留旧配置。
2. 点击“打开在线 AI 助手”。从初始化向导进入时，页面可在用户点击后向已核验的向导窗口交接一次配对信息。需要手动配对时，在助手的配对表单填写设备编号和当前配对码。不要把配对码写入对话、URL、浏览器存储或日志。
3. 保持设备管理页打开。自助配对会话在切换标签页后自动保持连接，其他会话需单独授权本次后台运行。离开页面、设备离线、撤销授权或会话到期都会停止连接。恢复时先查询状态，避免重复写入。
4. 在“硬件配置”中核对电路、驱动版本和实例绑定。通过预检后查看差异，分别在草案卡片和云端弹窗确认。保存后先回读配置，再到“外设执行”复核并启用所需规则，分别检查采样时间、触发计数和实际输出。

配置桥还覆盖屏幕面板、天气、红外/射频按键、SD 记录、配置模板与产品联合导入包，以及网络与 AI 的非秘密字段；密码、API Key 等秘密只在设备同源页面输入并直送设备。Modbus 映射支持 64 位数据类型（uint64/int64/float64），MQTT topicType 6 复用既有 OTA 命令通道（`/fetch/upgrade/set|reply`）。OTA 升级、重启、恢复出厂、账号变更和高风险输出属于独立维护操作，需 120 秒内的一次性人工确认，不能由模型或普通配置流程执行；受编译裁剪的环境返回 `CAPABILITY_UNSUPPORTED`。真实设备、真实 broker、其他硬件组合与长期稳定性仍须分别验收。

详细协议与安全边界见 [设备 AI MCP 工具与文档契约](docs/ai-mcp-tool-contract.md)。

## 功能配置原则

**编译时**，按[两级功能选择](scripts/README.md#两级功能选择)核对固件和 Web 的裁剪范围。`configure:features` 默认只预览，加上 `--write` 才会修改指定环境。SD 媒体、只读 Modbus 从站、串口透传和 BLE 配网的适用板卡见[可选扩展](docs/optional-device-features.md)，定制镜像需单独验证。

使用 `npm run configure:features -- esp32c3-F4R0 --product` 可预览[逐芯片精简候选](docs/micro-ros-robot-peripherals-plan-20261231.md#chips)。切换镜像前请核对正在使用的外设、协议和规则。四档通用 S3 另有只读 `robotPreview` 页面供开发验证，尚未提供机器人控制与 micro-ROS 通信。

**运行时**，`features.json` 保存用户选择。Web 服务和本地域名服务出厂默认启用，其他可选功能默认关闭。首次加载旧版配置时，固件保留已有选择并补全缺失项。关闭运行时开关不会缩小固件体积。

MCP 配置入口由编译能力 `mcpConfigBridge` 提供。出厂 MCP 地址为 `https://ca.fastbee.cn`，不内置 token、配对码、模型 Key 或设备凭据。设备端已移除 `aiAssistant` 运行时开关。

### 功能生效条件

```text
compiled（编译进固件）
  AND userEnabled（用户已启用）
  AND budgetPassed（启动内存预算通过）
  AND NOT runtimeDisabled（运行期未被保护机制停用）
```

依赖网络的模块还需等待网络就绪。MQTTS 依赖 MQTT，命令脚本依赖规则脚本，GB2312 字库依赖 LCD。以太网需要 W5500，4G 需要 EC801E-CN。外设接线前仍需核对芯片保留引脚和电气规格，Web 的“引脚校验”只能检查固件已知规则。

“设备配置”等基础菜单始终显示。设备大屏、规则脚本、设备日志和用户管理等可选菜单只在对应功能处于 `active` 状态时显示。

## 自定义触控桌面

在「屏幕面板」中先创建业务页面，再从「新增页面模板」选择「应用桌面」。已有页面会生成可拖动的入口。选中图标可以修改中文标题、图标和跳转目标，也能与仪表、曲线和控制组件混排。预览时点图标只切换页面。确认返回路径后，可将桌面设为首页并保存。

深色主题可选「暮山」和「月湖」，每页可单独设置或继承全局背景。下图由固件渲染代码在主机离屏绘制，分别展示轻量路径和可选的 LVGL 图标效果。

<table>
<tr><th>1024 × 600 · 暮山</th><th>480 × 480 · 月湖</th></tr>
<tr>
<td width="63%"><img src="./images/screen-desktop-1024.png" alt="横屏桌面和页面导航"/></td>
<td><img src="./images/screen-lake-480.png" alt="方屏桌面和月湖壁纸"/></td>
</tr>
</table>

P4 和带 PSRAM 的 S3 可定制编译 LVGL 9.2.2，复用分条缓冲区和中文字库，入场过渡最长 135 毫秒。常规构建仍使用轻量渲染。LVGL 在板卡上的内存峰值、触摸延迟和长稳表现待验证。详见[屏幕设计、构建与验证计划](docs/screen-visual-designer-upgrade-plan-20261224.md)。

## 案例展示

以下是 FastBee-ESP32 在不同芯片和硬件平台上的实际应用案例。

<table>
<tr>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/esp32c6-blink-quickstart.html"><img src="./docs/examples/pending/esp32c6-rgb/images/case.png" alt="ESP32-C6 Blink" width="100%"/></a>
<br/><a href="https://www.fastbee.cn/doc/device/v2/examples/esp32c6-blink-quickstart.html"><b>ESP32-C6 控制全彩LED灯入门</b></a>
<br/><sub>使用 ESP32-C6 开发板，5分钟内完成固件烧录和 LED 闪烁测试，体验零代码快速入门流程。</sub>
</td>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/esp32c3-temperature-humidity.html"><img src="./docs/examples/pending/esp32c3-oled/images/case.png" alt="ESP32-C3 温湿度" width="100%"/></a>
<br/><a href="https://www.fastbee.cn/doc/device/v2/examples/esp32c3-temperature-humidity.html"><b>ESP32-C3 监测温湿并显示</b></a>
<br/><sub>通过 DHT11 传感器采集环境温湿度，OLED 屏实时显示，超限自动触发报警规则。</sub>
</td>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/hardware-showcase.html"><b>ESP32 实现 Modbus 监测和控制</b></a>
<br/><sub>ESP32 物联网终端通过RS485接口采集 Modbus RTU 从站数据，实现工业传感器监测和控制。</sub>
</td>
</tr>
<tr>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/ecm50a-networking.html"><img src="./docs/examples/pending/ecm50-a/images/case.png" alt="ECM50-A 联网" width="100%"/></a>
<br/><a href="https://www.fastbee.cn/doc/device/v2/examples/ecm50a-networking.html"><b>ECM50-A 以太网、4G 与 WiFi 联网</b></a>
<br/><sub>基于 ESP32-S3 芯片的 ECM50-A 工业设备，支持 4G 蜂窝、以太网 W5500 和 WiFi 三种联网方式自动切换。</sub>
</td>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/puzhong-esp32-test.html"><img src="./docs/examples/pending/puzhong-esp32/images/case.png" alt="普中开发板" width="100%"/></a>
<br/><a href="https://www.fastbee.cn/doc/device/v2/examples/puzhong-esp32-test.html"><b>ESP32普中开发板各项功能测试</b></a>
<br/><sub>使用普中 ESP32 开发板全面测试 GPIO、ADC、PWM、I2C、SPI、UART、显示屏等外设功能。</sub>
</td>
<td align="center" width="33%">
<a href="https://www.fastbee.cn/doc/device/v2/examples/waveshare-esp32s3.html"><img src="./docs/examples/pending/waveshare-s3-relay-6ch/images/case.png" alt="WaveShare" width="100%"/></a>
<br/><a href="https://www.fastbee.cn/doc/device/v2/examples/waveshare-esp32s3.html"><b>ESP32-S3 微雪工业继电器</b></a>
<br/><sub>WaveShare ESP32-S3 开发板适配，覆盖 WiFi、传感器采集、显示屏驱动和 MQTT 上报等。</sub>
</td>
</tr>
</table>

更多案例请查看 [示例教程](https://www.fastbee.cn/doc/device/v2/examples/) 目录。

## 配置文件

运行时配置位于 LittleFS `/config/`：

| 文件 | 内容 |
| --- | --- |
| `device.json` | 设备 ID、名称、NTP、时区、日志级别和嵌套的 `ai` 配置 |
| `network.json` | WiFi AP/STA、静态 IP、自定义本地域名、以太网和 4G 参数 |
| `protocol.json` | MQTT、MQTTS、Modbus RTU 参数 |
| `peripherals.json` | 外设类型、引脚和参数 |
| `periph_exec.json` | 触发器、条件和动作规则 |
| `features.json` | 全部运行时功能的用户期望状态 |
| `rule_scripts.json` | 可选规则脚本 |
| `users.json` / `auth.json` | 用户、密码哈希和认证策略 |

建议使用 Web 的配置导出/导入功能备份，不要把真实密码和令牌提交到代码仓库。

[设备资源库](docs/examples/README.md)收录七套脱敏配置及可选扩展。运行 `node scripts/device-config-parts.js esp32c3-oled` 可离线预览 C3 的基础配置。预览结果仅供核对，不能直接导入设备。各板的接线、配置来源和部署限制见[设备索引](docs/README.md)。

每台设备使用独立配置。公开样例必须清空设备身份、WiFi STA、MQTT 和认证凭据。被 Git 忽略的 `.device-config-backups/` 只用于本机临时恢复，不得发布，长期备份应移到加密存储。

`data/config/` 只用于无设备身份、无 STA/MQTT 凭据且默认不启动外设和规则的工厂模板，不能用作真机配置备份。`npm test` 会检查这一边界。

## API 入口

除特别标注外，API 需要登录后由设备下发的 HttpOnly `sessionId` Cookie（Cookie 名称可在安全配置中自定义，设备同时兼容 `session`）；`GET /api/health` 和 `GET /api/system/capabilities` 免认证，分别用于探活和能力探测。

| 模块 | 入口 |
| --- | --- |
| 认证 | `/api/auth/login`、`/logout`、`/session`、`/change-password` |
| 系统/健康 | `/api/system/info`、`/status`、`/health`、`/metrics`、`/capabilities`、`/restart` |
| 网络 | `/api/wifi/*`、`/api/network/config`、`/api/network/status` |
| 设备/配置 | `/api/device/*`、`/api/config`、`/api/config/transfer/*` |
| 外设 | `/api/peripherals/*` |
| 自动化 | `/api/periph-exec/*`、`/api/rule-script*`（规则脚本启用后） |
| 协议 | `/api/protocol/*`、`/api/mqtt/*`、`/api/modbus/*` |
| OTA | `/api/ota/*`（仅 8MB/16MB A/B 分区环境） |
| 功能/SSE | `/api/features/*`、`/api/events` |

完整字段和示例见设备端 [API 接口参考](https://www.fastbee.cn/doc/device/v2/dev/api-reference.html)。

## 项目结构

```text
src/core/          核心框架、外设管理、规则引擎
src/network/       WiFi、Web、网络适配器和 API 路由
src/protocols/     MQTT、Modbus RTU
src/peripherals/   传感器、显示、RF/RFID 等驱动
src/screen/        屏幕运行时、面板管理和 RGB/SPI 显示后端
src/security/      认证、用户和密码哈希
src/systems/       配置、日志、健康监控和任务服务
src/utils/         文件、JSON、字符串和时间等通用工具
include/           与 src/ 按同名模块对应的头文件
web-src/           Web 前端源码
data/config/       LittleFS 默认配置
data/www/          生成的 Web 发布资源，仅 assets/logo.png 和 assets/favicon.ico 为源文件
docs/examples/     脱敏的设备配置、屏幕布局和外设片段
examples/          ESP-NOW 示例和 JC1060 板级验证工程
partitions/        4MB/8MB/16MB 分区表
scripts/           构建、部署和测试脚本
test/              native、设备 API 和浏览器测试
```

## 文档与开发

- [仓库内七套设备配置样例与部署说明](docs/README.md)
- [FastBee-ESP32 设备端文档](https://www.fastbee.cn/doc/device/)
- [快速开始](https://www.fastbee.cn/doc/device/v2/getting-started/quick-start.html)
- [用户操作手册](https://www.fastbee.cn/doc/device/v2/getting-started/user-manual.html)
- [外设参考](https://www.fastbee.cn/doc/device/v2/peripherals/)
- [MQTT 与 Modbus](https://www.fastbee.cn/doc/device/v2/protocols/)
- [OTA 升级](https://www.fastbee.cn/doc/device/v2/deploy/ota-upgrade.html)
- [构建配置与分区](https://www.fastbee.cn/doc/device/v2/dev/build-config.html)

## 本地验证与设备测试

浏览器测试首次使用时执行 `npm ci --prefix test/browser` 和 `npx --prefix test/browser playwright install chromium`。本机主机测试、Web 和固件构建须[持同一把锁串行运行](AGENTS.md#构建与共享资源)。直接运行 `npm test` 前在外层获取锁，结束后释放。
提交前按改动范围选择测试。`npm test` 是日常快速门禁；涉及 C++、构建参数、依赖或分区时还必须运行后两层，不能用主机测试替代固件编译。

| 范围 | 命令 | 适用场景 |
| --- | --- | --- |
| 快速主机门禁 | `npm test` | 文档、Web、配置、脚本和源码契约 |
| C++ native 回归 | `npm run test:regression` | 核心逻辑、内存治理、外设和协议改动 |
| 指定固件环境 | `npm run test:firmware -- <环境>` | 芯片宏、库、分区或驱动改动 |
| 浏览器用例收集 | `npm run test:e2e:collect` | 确认全部 Playwright 用例可解析，不连接设备 |
| 离线浏览器回归 | `npm run test:e2e:offline` | 在本地模拟服务上覆盖 AI 配对、规则安全启用和关键 Web 交互，不代表实机通过 |

日常测试按改动选择代表环境。GitHub Actions 默认抽测 `esp32-F4R0` 和 `esp32s3-F16R8`，并执行 Native 与 Web 检查。发布前手动运行 CI 时启用 `full_matrix`，本地用 `npm run test:firmware -- --all` 或下方命令覆盖全部已准入环境。真机冒烟和浏览器测试必须显式提供设备 STA 地址。

```powershell
# 发布前执行静态、Native、10 环境构建和合并产物校验
powershell -ExecutionPolicy Bypass -Command ".\scripts\test-all.ps1 -Checks static,native,build,artifacts"

# 设备 API 冒烟和完整 Web 页面巡检（将地址替换为设备 STA IP）
powershell -ExecutionPolicy Bypass -File scripts\smoke-test-device.ps1 -BaseUrl http://<device-ip> -Profile unified -RequireNetworkConnected
powershell -ExecutionPolicy Bypass -File scripts\device-web-smoke.ps1 -BaseUrl http://<device-ip> -Rounds 2 -DelayMs 1000 -TimeoutSec 15 -MaxElapsedMs 5000 -ReportPath test\reports\web-smoke.csv

# 五设备测试台：复制示例并替换实验室地址、串口和可选本地域名后再执行
powershell -ExecutionPolicy Bypass -File scripts\run-device-fleet-tests.ps1 -DeviceConfig <local-fleet-config.json> -BrowserTests:$false
```

4MB 无 PSRAM 设备在高并发请求下可能触发 `503` 低内存保护；页面巡检应保留请求间隔并结合 `/api/system/metrics` 观察趋势。上述主机门禁验证源码、构建和固件产物，不代替设备上的 LittleFS 内容、配置迁移和重启恢复检查。详细步骤见 [测试与版本验证](https://www.fastbee.cn/doc/device/v2/deploy/testing.html) 和 [发布检查清单](https://www.fastbee.cn/doc/device/v2/deploy/stability-release-checklist.html)。

## 许可证

本项目采用 [AGPL-3.0](LICENSE) 许可证。
