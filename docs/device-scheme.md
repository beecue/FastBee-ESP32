# ESP32 与 Edge 温湿度方案预检与单台复核

[适配模块](../scripts/device-scheme.mjs)供 Node.js 20+ 和支持 Web Crypto 的安全上下文导入。只处理调用方提供的脱敏 JSON 对象，不启动固件、配对、连接器、串口或网络。[单台复核会话](../scripts/device-scheme-session.mjs)独立使用已有 MCP 工具。FastBee-Doc 独立助手的「ESP32 单台方案复核」已使用相同模块。站点和固件仍只在本地模拟验证，未发布。运行 `node --test test/unit/test_device_scheme.mjs` 可复验[完整输入和预期结果](../test/unit/test_device_scheme.mjs)。

## 使用方式

```js
import { espCapabilities, preflightDevices } from './scripts/device-scheme.mjs';

const capabilities = espCapabilities(localEspSnapshot);
const [preview] = preflightDevices(document, [localEspSnapshot], {
    kind: 'personal',
    deviceId: currentPairedDeviceId
});
```

将本机已核对的设备快照、当前身份的设备范围与交换文件分开提供。不要从交换文件、模型或聊天文本获取设备范围。调用者负责校验身份、租户和授权时效，此模块只检查输入之间的一致性。个人配对最多一个同 ID 目标。企业模拟使用 `{kind: 'enterprise', connectorEnabled: true, deviceIds: [...]}`，每次最多 100 个不同目标。未授权目标与离线目标不产生草稿。

每台的 `previewId` 仅用于区分本次离线预检。整体格式错误抛出固定错误码，目标缺能力、冲突或缺绑定时该行返回 `BLOCKED` 及原因。可转换时返回 `PLANNED` 与目标本地草稿。所有行均为 `batchApply: false`、`verified: false`。再次预检会分配新的预览编号，不能用它查询或重放设备操作。

## 输入和边界

- 交换文件限 256 KiB。支持 Doc 硬件方案 `formatVersion: 1` 或 Edge `schemaVersion: 1`、`version: 1`、`targets: ["edge"]` 的独立只读点表。禁止把设备原始配置、凭据、连接地址、授权或私有文档传给模块。
- 每个目标有 `id`、`product`、`online`、`revision` 和本机 `binding`。绑定的 `targetId`、`revision`、`sourceInstanceId` 必须分别匹配当前目标、配置修订和来源逻辑实例。源板型、引脚、总线、地址、设备修订和源证据都不作为新绑定。返回的草稿含本机映射，只供本机预览，不应作为共享文件发布。
- ESP32 输入由 `mcp` 的受管配置能力、`connector` 的版本和外设目录、`hardware` 的驱动与意图目录、`inventory` 的本机外设及已占用规则 ID 和空闲引脚、`binding.instances` 的逐实例绑定组成。能力入口分别见 [配置桥](../src/core/ManagedConfigApplyService.cpp)、[连接器](../web-src/modules/ai/ai-mcp-connector.js)与[浏览器工具](../web-src/modules/ai/ai-mcp-tools.js)。旧固件缺少能力声明时只保留原有流程。编译状态、运行态和外设可配置性分别判断，未知状态保留为空。容量检查仅能排除明显超限，实际操作体积、内存和驱动就绪仍需设备预检。
- ESP32 接受单个 `sht30-i2c` 或 `dht11` v1 温湿度实例，采样周期 5 至 86400 秒。I²C 必须指定本机已有且启用的主总线和未冲突的 SHT30 地址。DHT11 和可选的 `ssd1306-i2c` v1 需在本机核对空闲、可输入输出且未保留的 GPIO。只保留等价的 `sample`、`sample_and_display` 和 OLED `threshold_alarm`。阈值仅限 0 至 50 °C、最多一位小数。生成的板卡和实例均未确认。SPI、固定插槽和 ESP32 Modbus 自定义寄存器表未支持转换，需要另按[硬件档案](hardware-profile-contract.md)逐项核对。
- Edge 只接受独立 field 或 fleet 的停采 Modbus 设备。目标提供 `edge` 能力、设备标识、协议、从站地址、停采状态、已有点 ID 和两项独立映射。温度和湿度逻辑 ID 分别为 `<实例>_temperature` 与 `<实例>_humidity`，单位为 °C 与 %RH。每项必须明确读功能码 3 或 4、寄存器地址、16 位有符号或无符号类型、字节序 0、缩放与偏移。仅支持无死区、相同整秒周期 5 至 3600 秒的同站点对。目标点均为 `enabled: false`、`writable: false`。不会把 OLED 提醒转换成网关控制规则。
- ESP32 的 `list_hardware_profiles` 和 `plan_hardware_configuration` 由浏览器提供，详见[工具契约](ai-mcp-tool-contract.md)。硬件规划可能生成启用项，本模块不会调用它。实际设备仍须自行核对草稿、重新绑定、预检、逐次确认并回读。仅按设备原操作编号查结果，`UNKNOWN` 只做只读恢复。受理、保存、回读、运行观测和现场确认互相独立。

## 单台复核入口

Doc 在同一标签页以 `ai-assistant.html?scheme=esp32` 打开独立复核，不传递目标 ID 或凭据。Admin 的 `get_device_capabilities` 只在身份绑定当前设备且同时具备读取、配置范围时返回顶层 `personalConfigureAllowed=true`。它不能替代各工具自身的验权。Doc 读取受信驱动档案和两份当前快照，不把库存放进配对登记。设备离线、权限不足或修订已变化时，返回助手检查连接，按需重新配对。

已配对的本机页面可按以下方式接入[复核控件](../scripts/device-scheme-review.mjs)。控件只接收当前目标的脱敏快照及受信任的宿主回调，不读取配对码、账号或密钥。

```js
import { mountSchemeReview } from './scripts/device-scheme-review.mjs';

const dispose = mountSchemeReview(container, {
    scheme: exchangeDocument,
    target: localEspSnapshot,
    access: getCurrentPersonalAccess,
    bind: bindDedicatedPairedTools
});
```

- `access()` 每次返回当前身份的 `{ kind: 'personal', deviceId, active, canConfigure, expiresAt, context }`。过期时间为毫秒时间戳。`context` 为该身份在当前标签页专用的对象引用，锁屏、撤权、离线或重配对时须立即失效。宿主在销毁、换机或失权时调用 `dispose?.()` 并停止原工具会话。隐藏页面会自行关闭复核控件。
- `bind(handler)` 由宿主把 `handler` 绑定到该设备专用的 `FastBeeAiMcpTools` 的 `confirm` 回调并返回该工具实例。宿主负责已有会话、最新修订、受控来源和个人配对。不同设备或已有交互不可共享同一工具上下文。模型、交换文件、查询参数不能提供这两个回调。
- 目标需有明确的 `hardware.deviceId`、`connector.executionCatalogAvailable` 及 `connector.mcpConfigBridge`。同源连接器读取 `/api/mcp/capabilities?metadata=1` 的编译开关、运行状态、开发模式、修订、上限和 `reviewSections`。执行目录修订相同才投影 `schemeReview`。超出原登记预算时先舍弃复核声明，不能从目录或型号推断支持。两项配置分节必须支持同版本的受管预检和回读。旧版、企业会话、无权限、无能力时不展示单台保存。全程不提供批量写入。
- 挂载复核控件前检查有效的个人身份、设备和修订绑定、单一目标实例、外设和规则 ID 清单以及空闲引脚列表。创建草案前分别读取两节配置，确认实际 ID 集合与库存完全匹配、没有重复且各节内容不超过 `maxSnapshotResultBytes`。冲突或超限时停止，重新获取目标资料后再预检。
- 仅对可核对当前驱动档案的 SHT30 或 DHT11 单一 `sample` 意图生成两项停用配置。必须先核对本机绑定，再人工确认存入该设备。显示、阈值、SPI、固定插槽与 ESP32 Modbus 均不进入保存路径。只允许原有动作 19 读取温湿度，不启用规则、上报、写输出、重启或回滚。
- 会话先读取当前两项配置，核对占用及全量合并结果，使用带版本号的既有草案工具、设备预检和规范差异。预检通过后，先显示目标、修订、摘要与计划。确认前及确认弹窗关闭时复核授权、草案和差异。用户点一次保存只走一次原有可信确认链路。
- 成功必须匹配草案、云端操作和设备操作，两个分节同时报告受理、持久化及回读。等待重启、运行观测和现场确认分别显示或保留。迟到、丢失、部分失败或证据不一致保持 `UNKNOWN`，只允许查询原操作。未取得操作编号时不得推测结果或自动重提。宿主应保留原草案编号和可用操作编号，供已有操作历史查询。
- `inspectSchemeEvidence(document, target, scope, records)` 用于离线核对已脱敏的历史证据。只接受独立来源的关联记录 `link`、设备预检 `validation`、预览 `preview` 及操作视图 `operation`。即使字段一致也只返回 `READBACK_CONSISTENT`，不为外部记录签发可信确认。示例见[模拟夹具](../test/unit/device_scheme_simulator.mjs)。

## 本轮验证范围

2027-01-02 R56 复验使用未发布工作区。配置桥开关从固件元数据显式读取，复核两节轻量快照的版本、只读标志与修订。Native 2534/2534，包含受管配置 52 项和工具 9 项。主机及复核控件 24/24，浏览器套件 52～55 共 177/177。Doc 整站本地快照在 Chrome 与 Microsoft Edge 上复验个人配对入口 24/24，Admin 规范差异使用相同的 SHT30 夹具。未运行实机套件 56。下方为前轮记录。

```powershell
node --test test/unit/test_device_scheme.mjs
node --test test/browser/device-scheme-review.mjs
```

- Node.js 主机 22 项通过。含工具夹具、旧版降级、裁剪、冲突、撤权、20 台独立预检、温湿度双向转换、阈值、证据清除、重复提交、未知结果与恢复。复现并修复确认期间草案变化、库存缺失仍挂载、库存与配置不一致或分节超限仍能创建草案的问题。实际 Doc 导入导出函数、Admin 驱动档案与 ESP32 浏览器工具源码另做一次纯内存联测。
- [离线 Chromium](../test/browser/device-scheme-review.mjs) 用例 2 项通过。1280 像素桌面模拟保存和查询各一次，390 像素窄屏取消后零写入。原 52～55 浏览器模拟 176 项通过，其中发布页只读当时已有的 Web 文件，未重新构建。
- 2027-01-02 在 `ai-assistant 9d685a9a3bea` 工作区重新运行 Native，2,534 项全部通过，逐项核对 `test_ai_mcp_tools.cpp` 9 项和 `test_mcp_config_apply.cpp` 52 项的成功记录。未运行实机套件 56。
- [构建矩阵](generated-build-capabilities.md)列出的常规 F4R0 与 S3 配置均有 MCP 配置桥及 I²C 传感器编译项。F4R0 与 S3 的 PSRAM、功能裁剪、引脚及实时预算需逐机核对。P4 仍在板级验证，不从标准矩阵推断可用性。三种机型仅用模拟能力差异验证。
- 待现场核验包括 56 实机配对与撤销、真实授权与服务端确认、生产传输在确认期间的再次预览、真实设备预检、Flash 保存、断电恢复、测量及 GPIO 或 I²C 绑定。未发布任何固件，未启用企业连接器或真实批次。
