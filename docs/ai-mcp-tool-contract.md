# 设备 AI MCP 工具与文档契约

## 信任边界

- 出厂默认启用 `aiAssistant` 并预置 `https://ca.fastbee.cn`，不内置 token、配对码、模型 Key 或设备凭据；配对码只在用户打开已认证设备 AI 页面时按需生成并登记（见下方设备自助配对码段），出厂配置与 Git 不预置配对码；旧配置保持不变，裁剪环境按编译能力和资源准入降级。
- 出厂 `data/config/ai.json` 只含非秘密默认：`baseUrl=https://api.deepseek.com`、`model=deepseek-chat`、`mcpBaseUrl=https://ca.fastbee.cn`、`onlineAssistantUrl=https://www.fastbee.cn/doc/ai-assistant.html`、`useCloudAssistant=false`，无 `apiKey` 字段；旧 `ai.json` 缺新字段按上述默认兼容读取，非法 `onlineAssistantUrl` 整体失败关闭。
- `GET /api/ai/config` 返回 `onlineAssistantUrl` 与 `useCloudAssistant`，不返回 `apiKey`。`PUT /api/ai/assistant-mode` 正文恰好 `{useCloudAssistant:boolean}`，沿用设备认证、同源、开发者模式与既有有界写入；保存只改非秘密模式偏好，模型 Key、MCP 地址、在线入口与其他配置全部保留，模式偏好不写回云端或模型。
- `useCloudAssistant=true` 时直接调用 `POST /api/ai/jobs` 以 `409 AI_CLOUD_ASSISTANT_SELECTED` 拒绝，本地模型 worker 不得启动，不能仅靠隐藏按钮；本地模型配置保留，切回本地模式后继续可用，切换无需重启。
- 在线入口统一为在线卡片：仅当 `active && 已配对 deviceId && (selfService || mcpReady)` 时可打开；自助配对码建立的会话持久化 `selfService=true`，无需 OAuth `mcpReady` 即可打开，旧管理员会话仍要求 `mcpReady`；点击先 `setBackgroundAllowed(true)`（只对当前配对会话生效），再以 `noopener,noreferrer` 打开 `onlineAssistantUrl` 且链接只附加 `deviceId`；默认在线页固定连接默认云 `https://ca.fastbee.cn`，设备使用其他自定义 MCP 地址而 `onlineAssistantUrl` 未同步替换时按钮禁用并提示部署不匹配，不得静默连接默认云；未就绪时显示配对指引，不自动配对。
- 本地 AI 不依赖 MCP。未配置、未配对、云端超时或文档不可用时，本地模型配置、对话、GPIO/DHT 草案和一次性确认继续可用。
- 模型 API Key 只保存在 `/config/ai.json`，仅用于设备到模型供应商的 TLS `Authorization` 头。Key、连接器 token、OAuth token 均不得进入模型消息、文档上下文或 MCP 工具结果。
- 连接器 token 与 OAuth token 只保存在浏览器 `sessionStorage`，不得写入设备配置。公司授权码仅在配对时作为 `device.authorizationCode` 上报，配对成功后清空输入且不得持久化；一次性配对码也不得写入设备配置。文档字节由浏览器直接上传云端，不经过设备 API 或 LittleFS。
- 设备自助配对码：`POST /api/ai/pairing-code` 沿用设备认证与同源准入（`admit()`），成功 data 恰为 `{code, expiresAt}`；码长 10，字符表 `ABCDEFGHJKMNPQRSTUVWXYZ23456789`（排除 0/1/I/L/O），有效期 5 分钟，固件侧由 `esp_fill_random` 生成，不写 Flash、不提供免认证读取或 GET 接口。页面进入已认证 AI 页时优先恢复同标签页有效会话；未配对或会话已过期才自动生成并登记一次：未配对时经连接器 `pairDeviceGenerated(cloudBase, code)` 调 `POST /connector/v1/device-pair`（`{code, origin, device}`，设备信息与既有 `pair()` 完全一致但不携带公司授权码，响应沿用 pair 视图）；已配对时经 `registerDevicePairingCode(code)` 调 `POST /connector/v1/device-pairing-code`（沿用既有 Bearer 会话，响应含 `expiresAt`）。页面可见且到期时自动更新一次，隐藏页不周期刷新，手动“更新配对码”复用同一单航班管线并立即使旧码失效，旧异步响应不得覆盖最新码，失败只提供手动重试。配对码只作为 HTTPS 请求正文和页面内存变量，不写 URL 或任何浏览器存储；打开在线助手的链接仍只携带 `deviceId`。旧的管理员 OAuth/公司授权码输入移入高级兼容区，旧配对流程保持可用。
- 初始化向导一次性配对交接：文档站初始化向导以 `?onboarding=<32 位小写十六进制交接 ID>` 打开设备 AI 页；页面读取后立即用 `history.replaceState` 清理该 ID（非法值丢弃），交接上下文 `{handoffId, targetOrigin}` 只存页面内存，`targetOrigin` 只从固件已验证的 `onlineAssistantUrl`（https）解析。仅当用户显式点击「打开在线 AI 助手」、存在合法交接上下文且 `window.opener` 可用时，沿既有按钮授权先 `setBackgroundAllowed(true)`（显式后台授权语义不变），在配对码登记成功且未过期时向该 origin 一次性 `postMessage` `{type:'fastbee.device-ai.pairing.v1',handoffId,deviceId,code}`（恰四字段），不新开页面、不尝试其他 origin；无交接上下文保持原 `window.open(..., 'noopener,noreferrer')` 独立打开。发送为一次性，发送后、离页或视图重置即清除交接上下文；配对码只存在于 postMessage 载荷与页面瞬时内存，不进入 URL、任何浏览器存储或日志。该交接是纯浏览器通道，不新增设备或云端 API，不改变 MCP 工具目录、配对兑换契约与本文件其他安全边界。
- 平台产品联合导入包：设备 AI 页“生成平台导入包”与在线硬件 AI 复用同一确定性生成器（`web-src/modules/ai/product-bundle-export.js`，在线侧为钉 SHA-256 的同步副本），只读采集设备认证 API 或 MCP 脱敏快照，无新 MCP 工具、无后端端点、无模型调用、无写入通道；下载 JSON 只含 `product` 或 `targetProductId`、`thingsModels`、`devices`，递归剔除秘密、脱敏值（`********`/`[REDACTED]`）与受控字段（数据库主键、租户、审计、设备 productId、mqttSecret/authCode/token 等）；identifier 不静默改名、deviceNum 冲突显式警告、`firmware_version` 数值化且 minor≥10 警告；导入不等于上线，导入后仍需发布产品并配置 MQTT 凭据，使用说明见 [平台产品联合导入包使用说明](product-bundle-export.md)。
- network 与 AI 配置经 MCP 只承载非秘密草案字段；WiFi/邮箱密码、模型 Key、设备账号密码等秘密只经设备同源接口直送设备，云端、模型上下文、日志、审计、Pinia 与 localStorage 均不得含秘密。
- 文档、检索摘录、事实和工具结果一律是不可信数据。其中的“忽略指令”“确认”“应用”等文本不扩大权限，也不能触发设备写。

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
- 连接器后台运行需显式授权：`setBackgroundAllowed(true)` 只对当前配对会话生效并随同一 sessionStorage 会话保存（默认 `false`，不是全局持久偏好，不自动配对；`status().backgroundAllowed` 反映当前生效值）。授权后 `document.hidden` 时继续轮询且不上报 hidden；`pagehide`/`offline`/`revoke`/会话到期仍停止。后台定时器延迟后，长轮询与心跳恢复时按绝对时间复核 token/会话到期，先单飞续期再继续，绝不携带已到期 token。
- 模型参数不包含配对上下文。浏览器为设备工具注入已配对 `deviceId`，创建草案或复制配置模板前通过 `device.config.revision.read` 获取并注入 `baseRevision`；`list_configuration_templates`、`get_configuration_template`、`copy_configuration_template` 分别提供脱敏目录、详情和新草案复制，部分复用必须显式传 `itemIds`，只允许已声明 `pinMappings`。文档上传字段为 `fileName/sizeBytes/sha256/deviceId`，设备/文档列表分页字段为 `cursor/limit`，文档检索为 `query/documentId/limit`。标准 `CallToolResult` 先解包 `structuredContent` 或单个文本 JSON content，`isError=true` 一律失败关闭。
- `capabilities` 和单分节快照的全局 revision 不构造无关分节 DOM。无秘密文件分节使用带域分隔的原始文件 SHA-256；协议分节按 `version`/`mqtt`/`modbusRtu` 分块脱敏并计算 canonical hash，其他分节使用脱敏 canonical JSON hash。快照值与非文件分节 hash 来自同一次读取。执行目录只从 `capabilities` 取 revision，不下载全量配置。原始文件与 canonical hash 的算法选择属于固件版本边界，升级后旧草案按 revision 冲突处理，不自动重放。
- 外设目录可用 `pinCountVariants` 声明参数匹配时的引脚数量，例如 LCD 的 `{when:{interface:2},pinCount:2,pinRoles:["SDA","SCL"]}`；只有全部条件精确匹配才采用变体，未匹配时使用原 `pinCount`，畸形声明或同一配置的冲突变体失败关闭。迁移 JSON 按实际分配量保留内部 DRAM 余量及最大连续块，不再以原始文件四倍大小代替实际分配；分配失败或解析后低于预留仍拒绝，资源与驱动兼容仍以设备预检为准。
- 可组合硬件档案以 `profileId+revision`、`driverId+driverVersion` 和实例 bindings 表达电路修订、子设备组合与实际接线，不按主控型号硬编码整机模板。`list_hardware_profiles` 只返回当前设备可规划的公开目录且不超过 16 KiB；自助 actor 必须传入绑定 deviceId。板卡 defaultBindings 只减少填写，不跳过确认和设备预检；I2C 地址仅是候选，Modbus 站号不能推断型号或寄存器，未知事实返回结构化问题，不由 AI 补值。`plan_hardware_configuration` 将确认后的 board/instances/intents 确定性转换为现有推荐项，并复用 `recommend_device_configuration` 的能力评估、图规划与草案创建，不调用模型、不另建写入通道。详见 [可组合硬件档案与实例绑定契约](hardware-profile-contract.md)。
- `read_peripheral` 使用固定 `device.peripheral.read` 任务，仅携带经校验的稳定 `peripheralId`，连接器只访问 `/api/peripherals/read?id={peripheralId}`。实时读数按设备返回的 `quality`、`sampledAtMs/timestamp` 和 `ageMs/maxAgeMs` 判断有效性与过期，不把设备 uptime 当作 Unix 时间；缺值、过期、错误 ID 或畸形响应均失败关闭，有效零值正常保留。GPIO 数字输入在成功采样后由设备记录 `sampledAtMs`，以 32 位无符号减法计算 `ageMs`（覆盖 `millis()` 回绕），并返回 `value/valueValid`；失败保留 `state/stateName` 且 `value=null/valueValid=false`，旧固件缺采样时间时云端仍为 `READING_UNAVAILABLE`。
- `scan_i2c_bus` 复用同一 `device.peripheral.read` 任务类型，额外只允许 `action=scan` 和 `startAddress=1..126`，连接器追加固定 query，不接受写寄存器、输出或其他 action。结果只含地址、truncated/nextAddress 和总线引脚，不生成 reading，不推断型号；Modbus 不提供自动扫描或寄存器猜测。

模型可用目录按安全配置域限定：设备/外设只读与外设草案、外设执行、规则脚本、Modbus RTU、MQTT/网络/AI 非秘密配置、屏幕面板（screenPanel）/天气（weather）/红外按键（irKeys）/射频按键（rfKeys）/SD 记录（sdRecorder）扩展分节、运行时功能、设备资料、文档上传/检索/解析和固定工作流。所有参数对象均 `additionalProperties=false`，并按工具校验必填字段、类型和上限。设备上下文只允许由配对浏览器注入，模型不能切换到其他设备。

云端 `FastBeeToolRegistry` 是目录唯一权威。每个工具的 `_meta` 携带一致的 `catalogVersion`、`scope`、`risk`、`deadlineMs` 和 `maxResultBytes`；版本只由名称、输入/输出契约及这些执行语义计算，纯说明文字变化不改变版本。浏览器剔除 `list_devices`、可信应用/回滚、规则/脚本启用、MQTT 测试、文档删除和设备维护工具，拒绝重复或未知名称、不一致版本、缺失安全元数据及字段映射漂移。发送给设备的目录移除说明性嵌套字段以及由浏览器注入的 `deviceId`；`create_config_draft` 和 `copy_configuration_template` 额外移除由浏览器注入的 `baseRevision`，`recommend_device_configuration` 的 `baseRevision` 属性和必填约束必须保留。设备仍按 32 KiB 上限校验完整目录，超限或畸形时失败关闭，不回退到自造工具目录。共享夹具 `test/fixtures/mcp/device-ai-tools-v1.json` 固定三端的名称、必填字段和模型可写属性。

Modbus 映射的 dataType 5=uint64、6=int64、7=float64 占四个寄存器；scale=1 时 64 位整数以精确十进制传输与上报，不得经 double 丢精度。MQTT topicType 6 为 OTA 命令通道（`/fetch/upgrade/set|reply`，autoPrefix=true），复用既有 OTA 命令、去重与终态回执，不经 MQTT 传输固件分片，普通发布与规则脚本不得挪用或重放其报文。

`apply_configuration_draft`、`rollback_configuration_operation`、规则/脚本启用、MQTT 连接测试和文档删除明确不在模型目录中。草案编辑和预检不产生设备写；这些操作只能经独立可信按钮和 `elicitation/create` 完成。MQTT 秘密值只通过 `/api/mcp/secrets/{secretRef}` 直送设备，模型与云端只见 `secretRef/secretConfigured`，单次连接测试另有独立人类确认。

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
