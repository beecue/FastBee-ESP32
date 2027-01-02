# 设备 AI MCP 工具与文档契约

屏幕设计复用 `screenPanel` 配置分节。先读取当前版本、显示能力、页面和已有来源，按[配色契约](screen-visual-designer-upgrade-plan-20261224.md)生成草案。只在设备声明 palette 能力后使用自定义颜色。保留页面和卡片顺序、逻辑 ID 与绑定，缺来源或硬件事实时先确认。按现有流程校验布局、容量及引用，用户确认后比较 revision 和回读内容。回读成功不能证明背光、色彩、触摸或外设动作。

## 信任边界

- 出厂预置 `https://ca.fastbee.cn`，不内置 token、配对码、模型 Key 或设备凭据；配对码只在用户打开已认证的“设备配置 → MCP配置”页签时按需生成并登记（见下方设备自助配对码段），出厂配置与 Git 不预置配对码。旧 AI 工作台菜单和页面不再发布，保留 MCP 接口与旧配置读取；MCP 页签可用性只看 `mcpConfigBridge`，不依赖 `aiAssistant` 的 `active`，裁剪环境按编译能力和资源准入降级。
- AI 配置嵌套保存在 `data/config/device.json` 的 `ai` 对象。出厂 `ai` 只含非秘密默认：`baseUrl=https://api.deepseek.com`、`model=deepseek-chat`、`mcpBaseUrl=https://ca.fastbee.cn`、`onlineAssistantUrl=https://www.fastbee.cn/doc/ai-assistant.html`、`useCloudAssistant=false`，无 `apiKey` 字段，也不再打包独立 `ai.json`；升级时优先读取 `device.ai`，仅在该对象缺失时回退旧 `ai.json`，旧文件缺新字段按上述默认兼容读取，非法 `onlineAssistantUrl` 整体失败关闭。AI 保存通过同一事务锁保留设备其他字段，合并提交后删除旧 `ai.json` 及其代际。
- 正式环境的 `GET /api/ai/config` 返回在线助手与 MCP 地址、`localCompiled=false`、`enabled=false`、`active=false`、`useCloudAssistant=true`。旧模式偏好不改变有效入口。读取不回写设备配置，响应不包含本地模型、服务商地址或 Key。
- 仅显式编入本地对话的兼容构建保留 `PUT /api/ai/assistant-mode` 和 `POST /api/ai/jobs`。选择在线助手时本地提交返回 `409 AI_CLOUD_ASSISTANT_SELECTED`。下文涉及本地模型、供应商或工具回合的契约仅用于这些构建。
- 在线入口位于“设备配置 → MCP配置”：仅当 `mcpConfigBridge && 已配对 deviceId && 连接器 cloudBase 与当前配置一致` 时可打开；自助配对码建立的会话持久化 `selfService=true`，设备页不再加载 OAuth 工具目录或要求 `mcpReady`，页面打开期间自动允许 hidden 后台连接。点击以 `noopener,noreferrer` 打开 `onlineAssistantUrl` 且链接只附加 `deviceId`；默认在线页固定连接默认云 `https://ca.fastbee.cn`，设备使用其他自定义 MCP 地址而 `onlineAssistantUrl` 未同步替换时按钮禁用并提示部署不匹配，不得静默连接默认云；未配对或服务地址已变更时显示配对指引。
- 十个正式环境均关闭 `FASTBEE_ENABLE_AI`，在线 MCP 页签独立按 `mcpConfigBridge` 判断。旧配置读取及本地开关两种编译路径见[主机测试](../test/unit/test_ai_compatibility.py)。
- 模型 API Key 只保存在 `/config/device.json` 的 `ai.apiKey`，仅用于设备到模型供应商的 TLS `Authorization` 头。设备信息与批量读取响应、普通配置导出会移除该字段；Key、连接器 token、OAuth token 均不得进入模型消息、文档上下文或 MCP 工具结果。
- 连接器 token 与 OAuth token 只保存在浏览器 `sessionStorage`，不得写入设备配置。公司授权码仅在配对时作为 `device.authorizationCode` 上报，配对成功后清空输入且不得持久化；一次性配对码也不得写入设备配置。文档字节由浏览器直接上传云端，不经过设备 API 或 LittleFS。
- 设备自助配对码：`POST /api/ai/pairing-code` 沿用设备认证与同源准入（`admit()`），成功 data 恰为 `{code, expiresAt}`；码长 10，字符表 `ABCDEFGHJKMNPQRSTUVWXYZ23456789`（排除 0/1/I/L/O），有效期 5 分钟，固件侧由 `esp_fill_random` 生成，不写 Flash、不提供免认证读取或 GET 接口。进入已认证的设备 MCP 页签时优先恢复同标签页有效会话；未配对或会话已过期才自动生成并登记一次：未配对时经连接器 `pairDeviceGenerated(cloudBase, code)` 调 `POST /connector/v1/device-pair`（`{code, origin, device}`，设备信息与既有 `pair()` 完全一致但不携带公司授权码，响应沿用 pair 视图）；已配对时经 `registerDevicePairingCode(code)` 调 `POST /connector/v1/device-pairing-code`（沿用既有 Bearer 会话，响应含 `expiresAt`）。页面可见且到期时自动更新一次，隐藏页不周期刷新，手动“更新配对码”复用同一单航班管线并立即使旧码失效，旧异步响应不得覆盖最新码，失败只提供手动重试。配对码只作为 HTTPS 请求正文和页面内存变量，不写 URL 或任何浏览器存储；打开在线助手的链接仍只携带 `deviceId`。默认页面只展示在线助手状态、设备配对和折叠的自定义服务地址。仅当专版启用音频和语音且准入成功，才提供企业配对和语音试用。旧管理员 OAuth、PKCE、设备秘密、MQTT 草案测试或维护入口不在该页提供。
- 板载语音试用复用现有在线企业连接。用户确认上传后，页面从设备的 `POST /api/features/voice` 取得公开挑战值，用现有连接器提交至同一 HTTPS 服务的 `POST /connector/v1/voice/authorize`。设备独立兑换短时授权，凭据仅在内存中，网页不读取设备语音令牌。不得重复兑换旧配对码、把自助身份视为企业身份或用本地录放许可上传。仅实屏「AI 语音」按钮允许按住采集和松开提交。离页撤销未完成的交接，完成后独立试用最长 120 秒。原连接器的可见性、离页、撤销和到期规则不变。
- 初始化向导一次性配对交接：文档站初始化向导以 `?onboarding=<32 位小写十六进制交接 ID>` 打开设备根页面；设备自动进入“设备配置 → MCP配置”，运行时读取后立即用 `history.replaceState` 清理该 ID（非法值丢弃），交接上下文 `{handoffId, targetOrigin}` 只存页面内存，`targetOrigin` 只从固件已验证的 `onlineAssistantUrl`（https）解析。设备页不再识别或消费 OAuth `code/state` 回调。仅当用户显式点击「打开在线 AI 助手」、存在合法交接上下文且 `window.opener` 可用时，沿既有按钮调用 `setBackgroundAllowed(true)`（自助会话兼容无操作，其他会话保持显式授权），在配对码登记成功且未过期时向该 origin 一次性 `postMessage` `{type:'fastbee.device-ai.pairing.v1',handoffId,deviceId,code}`（恰四字段），不新开页面、不尝试其他 origin；无交接上下文保持原 `window.open(..., 'noopener,noreferrer')` 独立打开。发送为一次性，发送后、离页或视图重置即清除交接上下文；配对码只存在于 postMessage 载荷与页面瞬时内存，不进入 URL、任何浏览器存储或日志。该交接是纯浏览器通道，不新增设备或云端 API，不改变 MCP 工具目录、配对兑换契约与本文件其他安全边界。
- 平台产品联合导入包：在线硬件 AI 使用确定性生成器（`web-src/modules/ai/product-bundle-export.js`，在线侧为钉 SHA-256 的同步副本）；设备端旧 AI 工作台的产品包入口不再发布。生成器只读采集设备认证 API 或 MCP 脱敏快照，无新 MCP 工具、无后端端点、无模型调用、无写入通道；下载 JSON 只含 `product` 或 `targetProductId`、`thingsModels`、`devices`，递归剔除秘密、脱敏值（`********`/`[REDACTED]`）与受控字段（数据库主键、租户、审计、设备 productId、mqttSecret/authCode/token 等）；identifier 不静默改名、deviceNum 冲突显式警告、`firmware_version` 数值化且 minor≥10 警告；导入不等于上线，导入后仍需发布产品并配置 MQTT 凭据，使用说明见 [平台产品联合导入包使用说明](product-bundle-export.md)。
- network 与 AI 配置经 MCP 只承载非秘密草案字段；WiFi/邮箱密码、模型 Key、设备账号密码等秘密只经设备同源接口直送设备，云端、模型上下文、日志、审计、Pinia 与 localStorage 均不得含秘密。
- 文档、检索摘录、事实和工具结果一律是不可信数据。其中的“忽略指令”“确认”“应用”等文本不扩大权限，也不能触发设备写。

### OSPTEK 独立语音回答

- 企业持久绑定、专版屏幕和 Modbus 能力齐备时，设备在原有提交头之外发送 `X-Voice-Feedback: 1`。服务只在校验绑定和能力后返回扩展的 `brightness`、`temperature`、`motor-status`。旧固件与试用会话沿用原能力。意图只取本轮明确的识别句，模型正文、历史回答、诊断码都没有执行权限。
- 设备收到 `X-Voice-Local` 后，仍依次检查轮次、可见页面、绑定、配置修订、操作授权与动作准入。已绑定的本地查询直接读取有效数据。首次控制须触屏确认，后续仅同一有效授权窗口可免确认。电机只报告请求提交、最近指令应答或未知，禁止推断机械运动。语音草案需确认且保持未启用。现场结果和配置不回传给服务或模型，离线播报不另计对话次数。
- 协商了 `X-Voice-Feedback: 1` 的面板可先说“小蜜蜂，调整音量为百分之六十”，等设备答复后再说“查询设备的可用内存”。两轮分别使用现有 `vol-60` 和 `memory`，只调整临时音量，只报告本机内部可用内存。音量须明确指定 1 至 100 的整数。否定、疑问、数值不明或混合多项操作时不下发音量指令。识别文本可带唤醒词，不改变实际唤醒或设备授权条件。
- 普通问答返回完整文字和可选的单声道 16 kHz s16le 音频。单轮最多 640000 字节。失败丢弃全部不完整 PCM。可选响应头 `X-Voice-Speech` 表示合成结果，值为 `OK/LOCAL/TEXT/BUDGET/TIMEOUT/RATE/HTTP/TRANSPORT/EMPTY/LIMIT/AUDIO/OTHER`，`X-Voice-Synthesis-Ms` 记录毫秒数。旧服务缺少这些字段时，设备按实际音频和动作处理。服务成功合成不代表设备发声。
- 设备开发模式、同源认证的 `POST /api/features/voice` 使用 `command=status` 可读 `speech`。其中 `turns/cloud/local/degraded` 分别为本次开机内的语音任务、云端音频传输完成、本地结果传输完成及降级计数，不作账单或实物凭证。`reason/playback` 分别记录合成或交互结果和播放阶段结果，`synthesisMs/playbackMs/released` 记录耗时及音频释放情况。仅保留固定原因和数值，不记录原话、读数、录音或凭据。
- “MCP 服务 → 服务设置 → 板载语音 → 回复与播报字数”默认 60/60，沿用部门已保存值。保存后下一轮生效。日额度单独管理。屏幕显示原答，长回答轻触正文翻页，播报过程中可点底部按钮停止。

## 显示与摄像头能力

注册与刷新使用同一套精简目录。组合载荷上限为 15 KiB，按 UTF-8 字节计，刷新时连同固件版本计入。设备可在 `peripheralCatalog.hardware` 中声明芯片、GPIO 上限、保留脚和输入输出集合。类型 39 补充插槽，类型 56 补充驱动、触摸、具名引脚、页卡上限和功能状态。超过上限时先去掉扩展字段，再撤下无法容纳的目录，保留可用性标记。缺失字段表示未知。

结构校验允许 `pinCount=0`、空引脚数组和 0～54 的编号。只有对应类型及有效绑定才允许空引脚，实际编号和方向按[硬件档案与实例绑定契约](hardware-profile-contract.md)复核。规划器只生成草案。运行时功能、显示外设、布局、规则按依赖预检，旧版本草案及换板后无法确认的绑定须重新读取。固件已编译、功能开关、硬件绑定、资源准入、驱动就绪和实际反馈分别取证。

设备端相机 API 的出现不授权模型访问视频、读取秘密、控制开流或直接执行维护。未列入受控分节且未具备版本校验与回读的摄像头写入保持关闭。自助和企业权限分别核对，配对码、凭据及媒体数据均不得进入工具摘要。

## 会话续期与空闲恢复

- 设备管理页维持连接器，在线助手使用独立的 MCP 协议会话。管理页每次长轮询最多等待 20 秒，令牌续期期间暂停发起新轮询。达到配对会话总时限后停止，最后一段有效期不重复续期。旧令牌心跳在轮换后返回 401 时可用新令牌补发心跳，旧配对的续期响应不得覆盖新配对。
- 助手离页、退出或切换连接时尝试用原凭据释放原协议会话。服务端可回收空闲会话，下一次收到明确的会话缺失响应时，工具列表和白名单只读查询最多重新初始化并重试一次。配置草案创建、写入、硬件操作、确认消息及结果不明的请求一律不自动重发。

## 设备工具循环

`POST /api/ai/jobs` 可携带 `mcpEnabled=true`。设备每个模型响应只接受一个工具调用，进入 `awaiting_tool` 后返回：

```json
{
  "jobId": "aij_...",
  "state": "awaiting_tool",
  "iteration": 1,
  "toolCall": {
    "toolCallId": "call-1",
    "name": "search_documents",
    "arguments": { "query": "GPIO4" }
  }
}
```

- 每个任务最多 8 次模型迭代，MCP 任务总 deadline 为 120 秒；本地无 MCP 任务 deadline 保持 45 秒。
- 工具结果最大 16 KiB，错误码最大 128 字节。浏览器调用 `POST /api/ai/jobs/{jobId}/tool-result`，正文只能包含 `toolCallId` 以及恰好一个非空 `result` 或 `error`。
- 设备同时校验认证会话、`jobId`、当前 `awaiting_tool` 状态和精确 `toolCallId`。跨会话、重复、迟到、取消后的结果统一拒绝为 `AI_STALE_TOOL_RESULT`。
- 云端超时、工具错误、未知工具、额外参数或超限结果不自动重试。取消和离页只表示已请求取消，不伪称 TLS 已立即停止。
- 浏览器首次调用前完成 `initialize` 与 `notifications/initialized`，后续请求携带 `Mcp-Session-Id` 和 `MCP-Protocol-Version: 2025-06-18`；响应同时支持 JSON 与单个 JSON-RPC 消息的 `text/event-stream`，无法取得会话或响应畸形时失败关闭，不自动重放工具写操作。
- 页面刷新时使用当前 tab 的 `sessionStorage` 恢复连接器和 OAuth 会话，并重新完成 `tools/list` 与设备能力验证后才进入 `MCP_READY`。配对成功只表示连接器在线，不代表 MCP 已就绪；OAuth 失效时清除对应会话，网络/CORS 临时失败允许用户主动重试。`tools/list` 响应上限为 256 KiB，普通工具响应仍按既有有界限制读取。
- 连接器启动和页面从 hidden 恢复可见时立即发送一次 online heartbeat，后续保持 60 秒周期、30 秒请求超时与既有有界失败上限；重复 `start()` 不增加心跳或轮询。设备 MCP 页只在真实心跳成功且 90 秒新鲜期内显示“设备已连接，可以开始使用”；失败显示“云端连接异常”及白名单安全错误码（如 `CLOUD_UNREACHABLE`），暂停时明确提示恢复会话或允许后台保持连接，不把配对成功或定时器已启动伪报为云端在线。
- 连接器后台运行按会话类型区分：自助 AI 配对会话在设备管理页面仍打开时自动允许 hidden 后台连接，`status().backgroundAllowed` 恒为 true，页面不显示关闭开关，`setBackgroundAllowed(false)` 不会暂停 hidden；其他配对会话仍由“允许后台保持连接”开关显式授权，未配对禁用并失败关闭，复制配对码不隐式授权，授权状态随同一 sessionStorage 会话保存且默认 false。所有会话的 hidden 都是唯一可绕过的暂停分支，`pagehide`/`offline`/`revoke`/会话到期仍停止；其他会话撤销授权且页面仍 hidden 时立即暂停并上报 hidden。后台定时器延迟后，长轮询与心跳恢复时按绝对时间复核 token/会话到期，先单飞续期再继续，绝不携带已到期 token。
- 模型参数不包含配对上下文。`get_device_status` 返回设备心跳身份与新鲜度，并合并同一部门、同一设备最新一条资源样本：`resourceAgeMs` 表示服务端查询时距最新资源采样的毫秒数。仅当心跳及采样在 120 秒内、样本有效且有实际资源或协议观测时，`resourcesAvailable` 才为 true。过期、无效、已离线和仅有版本号的样本均按不可用返回。`resources` 保留真实 `sampledAt/valid/dramFree/dramMaxBlock/psramFree/taskStackMinFree/online/mqttState/modbusState/configRevision/opBacklog`；无样本时为 `false/null`，缺字段不以零值补齐。运行状态与资源占用问题只向模型开放该工具，缺少资源样本时一次读取后明确降级，不通过能力、配置分节或外设工具猜测，也不增加模型迭代预算。
- 模型参数不包含配对上下文。浏览器为设备工具注入已配对 `deviceId`，创建草案或复制配置模板前通过 `device.config.revision.read` 获取并注入 `baseRevision`；`list_configuration_templates`、`get_configuration_template`、`copy_configuration_template` 分别提供脱敏目录、详情和新草案复制，部分复用必须显式传 `itemIds`，只允许已声明 `pinMappings`。文档上传字段为 `fileName/sizeBytes/sha256/deviceId`，设备/文档列表分页字段为 `cursor/limit`，文档检索为 `query/documentId/limit`。标准 `CallToolResult` 先解包 `structuredContent` 或单个文本 JSON content，`isError=true` 一律失败关闭。
- `capabilities` 和单分节快照的全局 revision 不构造无关分节 DOM。无秘密文件分节使用带域分隔的原始文件 SHA-256；协议分节按 `version`/`mqtt`/`modbusRtu` 分块脱敏并计算 canonical hash，其他分节使用脱敏 canonical JSON hash。快照值与非文件分节 hash 来自同一次读取。执行目录只从 `capabilities` 取 revision，不下载全量配置。外设分节与全量快照中的外设值只经已认证的 `GET /api/peripherals/config` 读取持久化 JSON，不混用含运行时字段的列表接口。`periphExec` 轻量读取剔除 `lastTriggerTime/triggerCount/triggerPeriphName/targetPeriphName/targetPeriphType` 等运行时或派生字段；`device/features/ruleScripts` 使用受控快照端点的持久化分节，不混用运行时状态视图，也不要求对应功能已启用。只读快照遇到 429/503 可按既有上限重试，写任务不重试。原始文件与 canonical hash 的算法选择属于固件版本边界，升级后旧草案按 revision 冲突处理，不自动重放。
- 外设目录可用 `pinCountVariants` 声明参数匹配时的引脚数量，例如 LCD 的 `{when:{interface:2},pinCount:2,pinRoles:["SDA","SCL"]}`；只有全部条件精确匹配才采用变体，未匹配时使用原 `pinCount`，畸形声明或同一配置的冲突变体失败关闭。迁移 JSON 按实际分配量保留内部 DRAM 余量及最大连续块，不再以原始文件四倍大小代替实际分配；分配失败或解析后低于预留仍拒绝，资源与驱动兼容仍以设备预检为准。
- 可组合硬件档案以 `profileId+revision`、`driverId+driverVersion` 和实例 bindings 表达电路修订、子设备组合与实际接线，不按主控型号硬编码整机模板。`list_hardware_profiles` 只返回当前设备可规划的公开目录且不超过 16 KiB；自助 actor 必须传入绑定 deviceId。板卡 defaultBindings 只减少填写，不跳过确认和设备预检；I2C 地址仅是候选，Modbus 站号不能推断型号或寄存器，未知事实返回结构化问题，不由 AI 补值。`plan_hardware_configuration` 将确认后的 board/instances/intents 确定性转换为现有推荐项，并复用 `recommend_device_configuration` 的能力评估、图规划与草案创建，不调用模型、不另建写入通道。详见 [可组合硬件档案与实例绑定契约](hardware-profile-contract.md)。
- AI 命名按当前用户输入语言生成外设与执行规则的显示名称，中文输入使用简体中文，英文输入使用英文。`id/stableId`、驱动、协议、字段和数据键不翻译；已有配置不自动改名。仅新增（ADD）且 `name` 缺失、空白或等于 `stableId` 时才允许用本地化 `label` 回填；更新（CHANGE）不用 `label` 回填，upsert 在 `name` 缺失、为 null 或等于对象 `id` 时保留已有非空名称，显式自定义名称仍可修改。在线草案预览从真实 operation patch 有界读取名称，不新增写入通道。
- 连接器首次立即发心跳，后续每个 60 秒周期在心跳前 5 秒开始采样。采样超时不推迟心跳，也不重发上轮资源。原始 `/api/system/metrics` 中 `heap.dram_free`、`heap.dram_largest` 按字节传递，`heap.psram_free` 从 KiB 换算为字节。Modbus 使用设备返回的 `data.status`。状态面板的注册时网络、资源样本和输入抽查各自独立。抽查仅针对启用的数字输入与单总线输入，最多四路，不读取 UART 缓冲。
- 生成推荐和应用后通过设备分节校验全局版本。未解决的推荐项及依赖它们的规则不得写入草案，输出项保留关闭默认值和人工确认。应用结果不明时只读恢复。更换设备或退出后原会话的版本、推荐和采样结果失效。
- 混合 PDF 只对未提取到文字的页面尝试有界 OCR，缺少必要的 OCR 环境或未获得页面内容时明确失败。表格事实保留工作表、行列和原文。多行 Modbus 来源指定 `source.sheet` 与 `source.row`，有歧义的参数要求人工选择。文档超出上下文预算时选择来源，提取失败不得静默发送缺失资料的请求。
- `read_peripheral` 使用固定 `device.peripheral.read` 任务，仅携带经校验的稳定 `peripheralId`，连接器只访问 `/api/peripherals/read?id={peripheralId}`。实时读数按设备返回的 `quality`、`sampledAtMs/timestamp` 和 `ageMs/maxAgeMs` 判断有效性与过期，不把设备 uptime 当作 Unix 时间；缺值、过期、错误 ID 或畸形响应均失败关闭，有效零值正常保留。GPIO 数字输入在成功采样后由设备记录 `sampledAtMs`，以 32 位无符号减法计算 `ageMs`（覆盖 `millis()` 回绕），并返回 `value/valueValid`；失败保留 `state/stateName` 且 `value=null/valueValid=false`，旧固件缺采样时间时云端仍为 `READING_UNAVAILABLE`。
- `scan_i2c_bus` 复用同一 `device.peripheral.read` 任务类型，额外只允许 `action=scan` 和 `startAddress=1..126`，连接器追加固定 query，不接受写寄存器、输出或其他 action。结果只含地址、truncated/nextAddress 和总线引脚，不生成 reading，不推断型号；Modbus 不提供自动扫描或寄存器猜测。

模型可用目录按安全配置域限定：设备/外设只读与外设草案、外设执行、规则脚本、Modbus RTU、MQTT/网络/AI 非秘密配置、屏幕面板（screenPanel）/天气（weather）/红外按键（irKeys）/射频按键（rfKeys）/SD 记录（sdRecorder）扩展分节、运行时功能、设备资料、文档上传/检索/解析和固定工作流。所有参数对象均 `additionalProperties=false`，并按工具校验必填字段、类型和上限。设备上下文只允许由配对浏览器注入，模型不能切换到其他设备。

云端 `FastBeeToolRegistry` 是目录唯一权威。每个工具的 `_meta` 携带一致的 `catalogVersion`、`scope`、`risk`、`deadlineMs` 和 `maxResultBytes`；版本只由名称、输入/输出契约及这些执行语义计算，纯说明文字变化不改变版本。浏览器剔除 `list_devices`、可信应用/回滚、规则/脚本启用、MQTT 测试、文档删除和设备维护工具，拒绝重复或未知名称、不一致版本、缺失安全元数据及字段映射漂移。发送给设备的目录移除说明性嵌套字段以及由浏览器注入的 `deviceId`；`create_config_draft` 和 `copy_configuration_template` 额外移除由浏览器注入的 `baseRevision`，`recommend_device_configuration` 的 `baseRevision` 属性和必填约束必须保留。设备仍按 32 KiB 上限校验完整目录，超限或畸形时失败关闭，不回退到自造工具目录。共享夹具 `test/fixtures/mcp/device-ai-tools-v1.json` 固定三端的名称、必填字段和模型可写属性。

Modbus 映射的 dataType 5=uint64、6=int64、7=float64 占四个寄存器；scale=1 时 64 位整数以精确十进制传输与上报，不得经 double 丢精度。MQTT topicType 6 为 OTA 命令通道（`/fetch/upgrade/set|reply`，autoPrefix=true），复用既有 OTA 命令、去重与终态回执，不经 MQTT 传输固件分片，普通发布与规则脚本不得挪用或重放其报文。

`apply_configuration_draft`、`rollback_configuration_operation`、规则/脚本启用、MQTT 连接测试和文档删除明确不在模型目录中。草案编辑和预检不产生设备写；这些操作只能经独立可信按钮和 `elicitation/create` 完成。设备预检拒绝时，后端先保存真实 issues，再由 `validate_configuration_draft` 返回 409 `PREFLIGHT_FAILED`；在线助手只读回取一次草案，展示 issues 与 `BLOCKED`，不继续预览或提供应用入口，UNKNOWN 不做自动预检。MQTT 秘密值只通过 `/api/mcp/secrets/{secretRef}` 直送设备，模型与云端只见 `secretRef/secretConfigured`，单次连接测试另有独立人类确认。
- 设备操作历史按记录保存 `recoveryBytes`，每次 apply、rollback 或只读恢复完成后，仅保留最新成功 apply 的重型可回滚快照；进行中、UNKNOWN、人工恢复及仍有 `persisted` 步骤且尚未恢复完成的记录不淘汰，其余安全终态清空 `previous/expected`，但操作状态、错误、幂等键、请求哈希和步骤结果继续保留。已淘汰快照的旧操作请求 rollback 时返回既有 `CAPABILITY_UNSUPPORTED`，错误详情为 `ROLLBACK_SNAPSHOT_RETIRED`，不得重新 apply 或产生其他设备写入。

## 人类确认与可信应用

只有聊天中的“确认应用草案”按钮可以调用可信应用路径。该路径必须携带本次按钮动作，并继续完成 MCP `elicitation/create` 人类确认；模型自行返回的 `confirmed=true`、确认文本、操作 ID 或“已获批准”均无效。确认过期、重放、草案/版本/哈希变化或用户拒绝均不得调用设备应用。

应用由云端可信确认链产生绑定草案哈希和 revision 的批准，再通过既有连接器 `device.config.apply` 任务到达设备。浏览器不构造任意 URL、HTTP 方法、批准哈希或设备写任务。

页面分别显示：

- `accepted`：执行请求已被接受；
- `persisted`：配置已保存；
- `readback`：配置回读一致；
- `observed`：运行状态或采样已观察；
- `physicalConfirmed`：实物动作已由独立物理证据确认。

任何前一状态都不得推导后一状态。草案生成或预检成功必须显示“尚未写入设备”。

## 维护操作与 OTA

- 维护动作固定为 OTA_UPLOAD、RESTART、FACTORY_RESET、ACCOUNT_UPDATE、ACCOUNT_UNLOCK、OUTPUT_COMMAND 六类，独立于配置草案链路，由 `ManagedMaintenanceService` 经 `POST /api/mcp/maintenance/execute` 执行，`GET /api/mcp/maintenance/operations/{id}` 查询状态。
- 每次执行需要 120 秒内的一次性人工确认，确认绑定操作者、设备、动作、目标、参数、配置 revision 和发起通道；任一要素变化或确认过期均不得执行。`AiMcpToolBridge` 的 `MODEL_TOOLS` 不含 `execute_device_maintenance`，模型直接调用只返回 `CONFIRMATION_REQUIRED`。
- OTA 固件只由浏览器本地 File 经 `POST /api/mcp/maintenance/ota` 直传设备，传输前后校验大小与 SHA-256；不提供任意 URL 下载、不经云端转发、不经 MQTT 传固件分片。
- 分片上传只在每个 HTTP 请求的最后一片（`index+len>=total`）响应一次，中间片只写不响应；`UPLOAD_REQUIRED` 有 120 秒上传停滞超时（millis 回绕安全），超时或 final 尺寸不符即取消 OTA 会话并分别转 `UNKNOWN`/`FAILED`，不自动重试。
- 账号类动作（ACCOUNT_UPDATE/ACCOUNT_UNLOCK）写成功只置 `accepted`/`persisted`，不得以 `accepted` 伪造 `readback`。
- 结果不明（UNKNOWN）只做只读恢复：查询操作状态与设备回读，不自动重试、不自动回滚。`recover_configuration_operation` 仅调用既有 UNKNOWN 回读恢复，要求 configure 权限及自助 token 的操作设备绑定一致，不执行 apply/rollback；无 deviceOperationId 且真实快照 revision 与 baseRevision 一致时标记 `FAILED/DEVICE_APPLY_NOT_OBSERVED`，revision 变化或快照不可用仍要求人工恢复。执行失败响应包含具体错误码，`success=false`；后续读取操作仍返回 `success=true` 表示查询成功，不混淆执行结果与读取结果。
- 输出目标不存在或普通输出控制未形成有效评估时返回 `CONTROL_TARGET_UNKNOWN`，不得用泛化的 `MAINTENANCE_REJECTED` 掩盖目标诊断。
- 真实 broker OTA、MCP 本地 OTA_UPLOAD、RESTART、恢复出厂及现场恢复、账号变更/解锁和 GPIO 逻辑输出已完成单项实机验证；外部实物反馈未取得，按用户要求本轮不执行连续 8h/24h/72h 观察，不宣称长期稳定通过。

## 上传票据与引用

1. 文件须为用户主动选择并确认，大小为 1 字节至 20 MiB，扩展名和 SHA-256 经前端校验。
2. 浏览器通过 `request_document_upload` 获取一次性票据，再以 `POST /upload/v1/{ticket}`、`application/octet-stream`、`credentials: omit` 直接上传原 File。不得附加 OAuth 或连接器 Authorization 头，不追随跨源地址。
3. 解析状态通过 `get_document_status` 查询。`search_documents` 和 `extract_configuration_facts` 只返回已授权文档的有界结果与页码、表格、行列等引用。
4. 文档上下文最大 12 KiB，并以 `untrusted_document_context` 标记。引用、差异和风险在聊天中展示；上传、检索和事实提取本身不授权配置应用。

## AI 屏幕设计 v1

[扩展样例](../test/fixtures/mcp/screen-design-v1.json)与[旧版目录](../test/fixtures/mcp/device-ai-tools-v1.json)分别维护。客户端在 MCP 工具发现时显式携带非秘密查询参数 `screenDesign=1`，未协商的目录保留原样。能力声明不授予权限。自助会话绑定设备，浏览器注入设备编号。缺工具、缺能力或不完整来源时保留普通助手，禁用布局提交。

- `get_screen_design_context` 只读，按页获取来源和设备声明，状态按需读取。读取前后全局修订须一致。完整布局由可信客户端读 `get_device_config_section(screenPanel)` 与当前草案获取。模型只接收有界的候选摘要。
- `upsert_screen_layout` 仅更新本人有权访问的目标设备草案。携带当前 draftId、expectedVersion 及完整 layout，服务端核对设备、基线与版本，复用注册分节校验和设备预检。成功结果包含草案标识、版本和摘要。重复提交、修订冲突和响应丢失先只读核对。
- 模型提出局部设计，前端按稳定 ID 校验、合并选区、保留锁定项并复验容量。编辑器无设备凭据，预览不能发出实体动作。整单重新预检、差异展示、可信确认与回读仍遵循原流程。新输出默认停用，不能为屏幕自动激活。
