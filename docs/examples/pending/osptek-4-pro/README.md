# OSPTEK Touch LCD 4 Pro 公开测试配置

[基础配置](base.json) · [可选扩展](extensions.json) · [补测清单](../../testing/board-verification-checklist-20261226.md)

基础版保留本地时间、网络状态与无线信号。四页十四卡的 r35 原稿保留在 config/，独立扩展只引用选中的卡片。室内温湿度扩展依据 12 月 26 日后续记录单独整理，选择后复用 FT6336U 所在 5/4 总线。修订 18 无后续两个温湿度卡槽，因此只提供采集数据源。语音需同时选择 audio，任何预览均不启用音频、连接服务或执行电机。

以下为历史样例说明，旧批次的部署参数、地址和测试结论仅供追溯。

这份[配置](config/)供 FastBee-doc 设备 AI 助手做离线匹配、读取和导入包回归。来源为 2026-12-17 的 COM18 同机备份。r35 与 Web 第 33 版升级后已核对整片回读和屏幕配置摘要。COM18 只作历史标签。配置清单和文件摘要见 [manifest.json](manifest.json)，专版编译要求见 [rgb-build-contract.json](rgb-build-contract.json)。

**仅供测试，禁止直接部署。** 设备标识、网络与账户信息、AI 服务地址、MQTT 连接、两个停用脚本的正文、配对、声音模板、鉴权文件及运行历史均不随样例分发。实际配置必须从同一台设备的新备份合并。功能已启用不代表语音已配对、唤醒词已学习或允许控制。样例不加入自动部署清单。

## AI 助手核对要点

| 核对项 | 样例中的事实 |
| --- | --- |
| 板卡 | ESP32-S3，16 MB Flash，8 MB PSRAM，环境 `esp32s3-F16R8`，原 `esp32s3-F16R8-osptek4pro` 仅保留兼容解析，须按语音触摸屏档案核对镜像。板级标识为 `osptek-touch-lcd-4-pro`，当前板级档案为 `UNVERIFIED`，不用于自动推荐 |
| 显示 | `osptek_panel` 为 56 型 RGB 屏，480 × 480，ST7701，初始化档案 `osptek_395_st7701s`，FT6336U 触摸，PCA9557 控制。与 COM8/9 的 Waveshare 屏分开匹配 |
| 界面 | 屏幕修订 18，底部四页共十四张卡。首页有本地时间、曲靖天气、网络状态和无线信号，接着是语音、电机、设置。亮度 34%，触摸提示音开启 |
| 设置 | 本地录放、屏幕亮度、临时音量、自动息屏、操作确认间隔、触摸提示音、轻触息屏、重启设备。临时音量不写入配置，重启每次都需在屏上确认 |
| 语音 | `features.json` 中屏幕、音频、语音和 Modbus 已启用。语音页使用 `voice-chat`，设置页有本地录放。功能标志不能证明后台授权和声音效果 |
| 天气 | 设备 Web 配置 `qujing`，Open-Meteo 每 1800 秒更新，天气卡引用 `weather.local`。样例不含实时读数 |
| 电机 | 板载 RS485 使用 RX45、TX13 和自动换向，9600 8N1。从站 8 的 FC03 速度和脉冲读寄存器分别是 5 和 7。协议取自用户确认的同款驱动器，不能仅凭站号推断 |
| 操作限制 | 唯一电机卡引用 `motor.8.0a1795a9`，需首次触屏确认，空闲超时 60 秒。零轮询任务、零执行规则。不得根据卡片直接试转、重发动作或绕过行程保护 |

## 离线测试

在 Arduino 仓库运行 `node scripts/validate-device-config-examples.js`。在 FastBee-doc 仓库将环境变量 `FASTBEE_ARDUINO_REPO` 指向 Arduino 仓库根目录，再运行 `node --test --test-name-pattern="public Arduino configurations" tools/device-ai-ui.test.mjs`。采集器应保留屏幕和串口配置，生成器应给出 `NO_MODELS`。当前没有传感器映射或可导出的平台动作，电机卡不生成可写物模型。

可以用“这块屏幕和 COM8/9 能共用配置吗”“为什么有电机页却没有平台动作”“语音功能打开是否说明已经配对”做问答核对。以上检查不需要设备联网、真实账号或电机动作。
