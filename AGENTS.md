# FastBee-ESP32 项目协作说明

本文件供在本仓库工作的 AI 编程助手使用，也供维护者审核和调整协作约定。适用于仓库根目录及子目录；子目录如有更具体的 `AGENTS.md`，在该目录范围内遵循其补充要求。用户当前任务中的明确要求优先于本文的默认约定。

## 工作约定

- 临时约定（2026-11-04 起）：后续功能开发统一直接在 `ai-assistant` 分支进行，不再新建功能分支；开始工作前确认当前分支，避免在 `master` 或其他分支提交。
- 默认使用简体中文沟通，代码标识符、命令和日志字段保持原文。
- 开始修改前检查 `git status --short`，按任务需要阅读相关源码、配置、测试和文档；不要把历史报告当作当前工作区的验证结果。
- 保留已有未提交修改和其他任务的工作，只修改本次任务相关文件。不要擅自执行 `git reset --hard`、`git checkout --`、`git clean` 或批量清理证据目录。
- 不要过度优化项目内容。围绕当前需求和已确认的问题做必要修改，优先复用现有实现；避免没有明确收益的重构、抽象、依赖引入及无关优化。
- 保持项目简洁，不生成无用或重复的文件。优先更新已有文件；本次会话创建且不属于交付内容、也无需保留为验证证据的临时文件，必须在会话结束前删除。清理仅限本次创建且确认不再需要的文件，保留用户文件、其他任务成果、必要的测试及历史验证证据。
- 项目相关的文件生成（隔离构建目录、工作区快照、临时脚本、草稿和中间产物等）统一放在仓库根目录下，通过 `.gitignore` 配置过滤不提交；不得在 `C:\`、`D:\` 等仓库外路径散落创建（历史反例如 `C:\p11`、`C:\px-rgb20`、`D:\project\fastbee-*`，已于 2026-10-15 清理）。隔离构建目录和工作区快照以 `fastbee-` 开头命名，临时产物放入已忽略的 `tmp/`。
- “只评估”“只诊断”“审核”按只读任务处理；“修改”“实现”“完善测试”则完成相应实现和验证。已明确授权的常规步骤继续执行，遇到目标设备不明、改动冲突或需要扩大范围时再说明具体阻塞。
- 用户要求继续完成某份计划时，以该计划及其当前实施记录为工作清单，逐项落实并更新证据；不要只输出方案，也不要把存在实物依赖的项目标成全部完成。
- 未要求提交或发布时，将结果保留为可审核的本地改动。

## 项目定位与目录

FastBee-Arduino 是面向 ESP32 系列的零代码 Web 物联网固件，通过“外设配置”定义并初始化硬件资源，通过“外设执行”配置触发器、条件、动作及联动规则，通过 MQTT/MQTTS 与物联网平台通信，通过 Modbus RTU 主站接入现场设备。

固件使用 C++、Arduino 框架和 PlatformIO；Node.js 用于 Web 资源构建及主机测试，不是设备运行时。芯片、Flash、PSRAM、分区和功能裁剪以 `platformio.ini` 及对应板卡配置为准。

AI 助手的 MCP 云服务在独立仓库 `D:\project\gitlab\fastbee-admin` 开发：该仓库的 `springboot/` 是后端（包含 MCP 服务及文档处理 worker），`vue/` 是配置与监测管理前端。本仓库负责设备配置契约、固件受控应用 API、设备端 AI 和浏览器 MCP 连接器，不在此实现 Java/Python 云端服务。跨仓库改动须先检查双方 `AGENTS.md` 与 `git status --short`，保留各自既有功能；配置与工具边界见 [设备 AI MCP 工具与文档契约](docs/ai-mcp-tool-contract.md)。

| 路径 | 职责与修改入口 |
| --- | --- |
| `src/`、`include/` | 固件实现及对应头文件，按同名模块组织（`core`、`network`、`peripherals`、`protocols`、`screen`、`security`、`systems`、`utils`） |
| `src/core/` | 框架、外设管理、执行调度、规则和电机控制服务 |
| `src/network/`、`src/network/handlers/` | 网络适配、Web 服务和 API 路由 |
| `src/protocols/`、`src/peripherals/` | MQTT、Modbus RTU 及外设驱动 |
| `src/screen/`、`src/security/`、`src/systems/`、`src/utils/` | 屏幕交互、认证、配置存储、日志、健康管理和通用工具 |
| `web-src/` | HTML、JavaScript、CSS、页面模块和中英文文案源码 |
| `data/config/` | LittleFS 默认配置，不代表在线设备当前配置 |
| `data/www/` | 自动生成的 Web 发布资源；源资产例外见下文 |
| `partitions/`、`platformio.ini` | 分区布局、依赖、构建环境和编译能力 |
| `scripts/` | 构建、资源生成、部署、验证及诊断入口 |
| `test/` 根目录 `test_*.cpp` | Native 主机测试用例（`run_tests.cpp` 为入口） |
| `test/unit/`、`test/helpers/`、`test/mocks/`、`test/fixtures/` | 主机测试、C++ 测试辅助代码、模拟依赖及测试数据 |
| `test/browser/` | Playwright 离线/设备测试（设备发现辅助在 `test/helpers/`） |
| `docs/` | 公开配置样例、专项设计、改进计划和验收说明 |
| `images/` | 文档及 README 引用的图片 |
| `vendor/` | 仓内固化的第三方源码（如 `esp-idf-rgb-*`），配合 `patches/` 维护 |
| `managed_components/` | ESP-IDF 组件管理器输出，可由 `dependencies.lock` 恢复，不提交 |
| `tmp/` | 本地临时产物，不提交 |
| `.pio/`、`node_modules/`、`dist/`、`artifacts/` | 构建缓存、npm 依赖、发布产物和本地验证证据，不作为业务源码编辑 |

## 发布与在线烧录同步（2026-11-10）

- 正式发布固件默认内置 `data/` 配置：`scripts/build-all-artifacts.ps1` 产出的 `dist/firmware/all-latest/fastbee-<env>.bin` 是合并固件（bootloader + 分区表 + 应用 + LittleFS），LittleFS 由 `pio run --target buildfs` 打包整个 `data/` 目录生成，因此烧录后设备即带 `data/config/` 默认配置（网络、外设、协议等）和 `data/www/` Web 资源；用户首次启动按 AP 配网流程使用，公开 `docs/` 样例不代表出厂配置。
- 在线烧录页 https://www.fastbee.cn/doc/esp32-flasher.html 的固件来自 FastBee-doc 仓库 `docs/device/fim/`（本机 `D:\project\gitlab\FastBee-doc\docs\device\fim`）：该目录存放 10 个环境的合并固件和 `manifest.json`，FastBee-doc 的 `FastBeeArduinoFlasher.vue` 在 docs 构建期打包该目录，因此发布固件后必须把 `dist/firmware/all-latest/*.bin` 手动复制到该目录、保持 `manifest.json` 的环境清单与 `platformio.ini` 发布矩阵一致，再在 FastBee-doc 执行构建和部署才对新用户生效。
- 自动同步：发布产物生成后必须执行 `node scripts/sync-fim-to-docs.js`（默认源 `dist/firmware/all-latest`、目标 `..\FastBee-doc\docs\device\fim`，可用 `--source=`/`--fim-dir=`/`FASTBEE_FIM_DIR` 覆盖，`--dry-run` 预演），脚本校验发布清单中的 size/sha256 与每个合并固件一致后复制 10 个镜像、重写 flasher 格式 `manifest.json`、清理目录中未被引用的 `.bin`，最后强制重跑 WP-95 校验，任一环失败即整体失败；构建入口可加 `-SyncFimDocs`（`scripts\build-all-artifacts.ps1 -SyncFimDocs`）在产物校验后自动接同步。**所有正式环境的合并固件缺一不可，禁止只上传应用 bin 或漏同步某个环境。**脚本只写 fim 目录内的 `*.bin` 和 `manifest.json`，不代替 FastBee-doc 侧的提交、`pnpm docs:build` 和部署——这两步完成后线上烧录页才更新；同步后用 `node scripts/validate-fim-manifest.js --require` 复核（校验器默认取相邻 checkout `..\FastBee-doc\docs\device\fim`，也可用 `FASTBEE_FIM_DIR` 或 `--fim-dir=` 指定；目录或清单缺失时仅告警，`--require` 才判失败）。
- **发布配置与烧录验收（2026-11-19）**：合并固件的 LittleFS 固定从仓库根目录 `data/` 打包，使用基本为空的出厂默认配置，不包含现场备份、用户启用项、WiFi/MQTT/模型 Key、设备账号或配对码；不得用 `docs/` 示例或现场提取配置替代。每次发布还必须完成 FastBee-doc 在线烧录页构建与部署，并核对环境选择、manifest 下载地址、浏览器实际下载、烧录后启动、AP 配网和 AI 助手入口可用；未执行真实浏览器下载或设备烧录时明确标 NOT_RUN，不能只以 manifest 通过宣称用户可烧录使用。
- FastBee-doc 侧约束以该仓库 `AGENTS.md` 为准：在线烧录页为 `docs/esp32-flasher.md` 与 en 镜像，`FastBeeArduinoFlasher` 依赖 `docs/device/fim/`，移动固件目录须同步改组件。

## MCP 能力补全边界（2026-11-05）

- 配置契约新增 `screenPanel`/`weather`/`irKeys`/`rfKeys`/`sdRecorder` 扩展分节及 network/ai 非秘密配置；秘密（WiFi/邮箱密码、模型 Key、设备账号密码等）只经设备同源接口写入设备，不进入云端、模型上下文、日志、审计或浏览器持久存储。
- 本地 AI 复用 `AiConversationManager` 单任务 worker 和有界上下文，通过浏览器 MCP 使用 `recommend_device_configuration`/`adjust_device_configuration` 完整推荐草案；固定任务包裁剪工具目录，`channel` 区分 DEVICE_AI_MCP 与 DEVICE_AI_STANDALONE。工具目录移除由浏览器注入的 `deviceId`，`create_config_draft` 与 `copy_configuration_template` 额外移除由浏览器注入的 `baseRevision`；推荐工具的 `baseRevision` 属性及必填约束必须保留，否则目录校验会失败关闭。配置模板目录/详情/复制使用 `list_configuration_templates`/`get_configuration_template`/`copy_configuration_template`，复制只生成新草案，部分复用须显式选择 itemIds，映射只接受已声明 pinSlots。不得为完整能力在固件引入模型权重、视觉/PDF/OCR、向量数据库或第二套推荐器，附件原文只由浏览器直传云端。
- 可组合硬件档案按“主控能力 + 电路板 profileId/revision + 子设备 driverId/driverVersion + 实例 bindings + 业务意图”组织，不按设备型号固定整机引脚或子设备。`list_hardware_profiles` 只返回当前设备公开目录且有界，自助 actor 必须传入绑定 deviceId；板卡 defaultBindings 只减少填写，UNVERIFIED 不进入默认推荐，I2C/Modbus 地址不得直接推断型号、寄存器、电气极性或接线，缺失事实必须显式确认。详见 [可组合硬件档案与实例绑定契约](docs/hardware-profile-contract.md)。
- Modbus 寄存器映射支持 dataType 5=uint64、6=int64、7=float64（四寄存器）；scale=1 时 64 位整数以精确十进制传输与上报，不得经 double 丢精度。
- MQTT topicType 6 为 OTA 命令通道（`/fetch/upgrade/set|reply`，autoPrefix=true），复用既有 OTA 命令、去重与终态回执；不得经 MQTT 传输固件分片，普通发布与规则脚本不得挪用或重放其报文。
- 设备维护（`ManagedMaintenanceService`）独立承载 OTA_UPLOAD/RESTART/FACTORY_RESET/ACCOUNT_UPDATE/ACCOUNT_UNLOCK/OUTPUT_COMMAND：120 秒一次性确认绑定 actor/device/action/target/参数/revision/channel；`AiMcpToolBridge` 的 `MODEL_TOOLS` 不含 `execute_device_maintenance`，模型直接调用只返回 `CONFIRMATION_REQUIRED`。设备 API：`/api/mcp/maintenance/execute`、`/api/mcp/maintenance/operations/{id}`、`/api/mcp/maintenance/ota`；OTA 仅浏览器本地 File 直传设备并校验大小/SHA-256。
- UNKNOWN 只做只读恢复；`accepted/persisted/readback/observed/physicalConfirmed` 相互独立、不互相推导。
- 浏览器 MCP 连接器后台运行需显式授权：`setBackgroundAllowed(true)` 只对当前配对会话生效并随同一 sessionStorage 会话保存（默认 `false`，不是全局持久偏好，不自动配对；`status().backgroundAllowed` 反映当前生效值）。授权后 `document.hidden` 时继续轮询且不上报 hidden；`pagehide`/`offline`/`revoke`/会话到期仍停止，20 秒长轮询上限、15 分钟前续期、8 小时总会话上限、连续失败停机和固定任务白名单不变。后台定时器延迟后，长轮询与心跳恢复时按绝对时间复核 token/会话到期，先单飞续期再继续，绝不携带已到期 token。
- 设备自助配对码链路（2026-11-17，Task 13/14/15）：设备经已认证同源的 `POST /api/ai/pairing-code` 按需生成配对码（10 字符，字符表 `ABCDEFGHJKMNPQRSTUVWXYZ23456789` 排除 0/1/I/L/O，5 分钟有效，`esp_fill_random`，不写 Flash，无免认证读取或 GET 接口）。打开已认证设备 AI 页面时优先恢复同标签页有效会话，未配对或会话已过期才自动生成并登记一次：未配对走连接器 `POST {mcpBaseUrl}/connector/v1/device-pair`（`{code, origin, device}`，设备信息与既有 `pair()` 一致但不携带公司授权码，自助命名空间 dept/user 0），已配对走 `POST /connector/v1/device-pairing-code`（既有 Bearer 会话）；页面可见且到期自动更新一次，隐藏页不周期刷新，手动“更新配对码”复用同一单航班管线并立即使旧码失效，旧异步响应不得覆盖最新码，失败只提供手动重试。文档站设备助手以设备编号（非秘密标识）+ 配对码经 `POST {mcpBaseUrl}/device-ai/v1/exchange` 兑换 30 分钟单设备 RS256 token（`device_id` 声明、scope 恰为 `fastbee.read fastbee.configure`、云端显式工具白名单强制单设备范围）。配对码只作为 HTTPS 请求正文与页面内存变量，不进入 URL、任何浏览器存储、日志、Git 或默认固件配置；打开在线助手的链接仍只携带 `deviceId`。旧的管理员 OAuth/公司授权码配对移入设备 AI 页高级兼容区，企业授权流程保持可用。
- 设备 AI 页一次性自动配对交接（2026-11-22，onboarding handoff）：文档站向导以 `?onboarding=<32 位小写十六进制交接 ID>` 打开设备 AI 页；页面读取后立即用 `history.replaceState` 从设备 URL 清理该 ID，非法 ID 直接丢弃，交接状态（`{handoffId, targetOrigin}`）只存页面内存。`targetOrigin` 只从固件已验证的 `onlineAssistantUrl`（https）解析；仅当用户显式点击既有“打开在线 AI 助手”按钮、存在合法交接上下文且 `window.opener` 可用时，才在该次点击内先执行现有 `setBackgroundAllowed(true)`，再向该 origin `postMessage` 一次 `{type:'fastbee.device-ai.pairing.v1',handoffId,deviceId,code}`，不新开页面、不尝试其他 origin；无交接上下文时保持原 `window.open(..., 'noopener,noreferrer')` 独立打开。点击前不得隐式开启后台授权；配对码未登记成功、未配对、部署不匹配、无 opener、非法 query、旧代际或已过期码一律不投递；发送为一次性，发送成功后立即清除交接状态并 `window.opener = null` 切断设备页保留的 opener（在线向导自持 `deviceWindow` 引用，设备页保持打开与后台授权；独立打开分支不切断），pagehide/视图重置同样清除交接状态；在线向导不接受或发送失败时保留手动复制配对码路径。交接不新增任何设备或云端 API，复用既有配对码生成/登记管线。
- `FASTBEE_ENABLE_MCP_MAINTENANCE` 控制维护执行器的编译期裁剪；ESP32-F4R0、ESP32-C3-F4R0、S3-F8R0/F8R8 与 esp32c6-F4R0 因 app 分区预算默认关闭并保留既有 MCP 配置功能，`FASTBEE_ENABLE_OTA=0` 环境的本地 OTA 返回 `CAPABILITY_UNSUPPORTED`。ESP32-F4R0 与 esp32c6-F4R0 另外关闭 RF 学习模块；ESP32-F4R0、ESP32-C3-F4R0 与 esp32c6-F4R0 关闭 IR 并排除 `IRremoteESP8266`；S3-F8R0/F8R8 另外关闭远程资源包和 LCD GB2312 字库。这些目标不得宣称支持对应裁剪能力。修改维护代码必须覆盖这些受限构建，不能通过删除容量检查或伪造支持状态交付。
- 串口配网（2026-11-24）：`FASTBEE_ENABLE_SERIAL_PROVISION=1` 覆盖十个正式构建环境，使用换行 JSON `fastbee=serial-provision-v1`，仅在匿名纯 AP 或未联网 APSTA 下受理，启动 10 分钟后停止；它是编译能力，不是用户运行时开关，不增加 BLE 资源。WiFi 密码只在浏览器与设备串口之间传输并复用既有 `beginWifiProvisioning` 试连，不进入 URL、浏览器存储、云端、模型上下文或日志；临时串口与载荷缓冲区用后覆盖，同 `requestId` 不重复触发试连。普通串口日志必须忽略，真实串口 hello、错误密码、断线重试和 AP 回退未验收时标记 `NOT_RUN`。
- 验证边界：真实 broker OTA、MCP 本地 OTA_UPLOAD/RESTART、恢复出厂及现场恢复、账号变更/解锁、GPIO 逻辑输出已有单项实机证据；外部实物反馈仍待验证。按用户 2026-11-07 的要求，本轮不执行连续 8h/24h/72h 观察，不得据此宣称长期稳定通过。Native 构建须保持单一 MSYS2 工具链及其 DLL 路径一致，全量结果以本次命令输出为准，历史成功或失败日志均不作为当前通过证据。
- 平台产品联合导入包（2026-11-18）：设备端 AI 与文档站在线硬件 AI 的“生成平台导入包”共用确定性生成器 `web-src/modules/ai/product-bundle-export.js`（`build`/`validate`/`download`，不调用模型/网络、不读秘密；FastBee-doc 侧为同一 manifest 钉 SHA-256 的 vendor 同步副本，只经其同步脚本生成）。设备页面板 `web-src/modules/ai/product-bundle-panel.js` 只读采集 `/api/mcp/capabilities`（revision 首尾比对）及 device/system/network/peripherals/periph-exec/protocol 只读接口，不要求开发者模式、不调用写接口；包内绝不包含秘密、脱敏值（`********`/`[REDACTED]`）与受控字段，传感器 identifier 取固件实际上报 `dataField`，改名不静默替换（须与固件实际上报 ID 一致），deviceNum 冲突显式警告，`firmware_version` 数值化且 minor≥10 警告不塌缩。使用说明与导入后发布/MQTT 步骤见 [平台产品联合导入包使用说明](docs/product-bundle-export.md)；真实平台 dryRun/导入/发布/MQTT 闭环属另行授权验收，未执行时保持 NOT_RUN。

## 修改原则

- 固件修改沿用现有 manager/service/driver 分层，同时检查对应头文件、调用方和错误路径。外设访问、资源仲裁及电机动作通过既有服务处理，避免在 Web 路由或页面中绕开它们。
- 区分“已编译”“用户已启用”和“运行时实际可用”。增加能力时同步检查编译宏、运行时开关、资源预算、API 和 Web 展示，不能只让页面显示为可用。
- 对具有额外内存开销、且并非所有设备都必需的功能，优先纳入现有“功能配置”，复用 `RuntimeFeatureManager`、`features.json` 和资源预算机制，让用户按需启用。新增可选功能默认关闭，保留已有设备的用户选择，避免另建平行开关体系；按用户 2026-11-13 的明确要求，`aiAssistant` 是默认启用的例外，出厂预置 `https://ca.fastbee.cn`，但不内置 token、配对码、模型 Key 或设备凭据，配对码不预置于出厂配置或 Git，裁剪环境仍按编译能力和资源准入降级。出厂 `data/config/ai.json` 只含非秘密默认（`baseUrl=https://api.deepseek.com`、`model=deepseek-chat`、`mcpBaseUrl`、`onlineAssistantUrl=https://www.fastbee.cn/doc/ai-assistant.html`、`useCloudAssistant=false`，无 `apiKey`），旧配置缺字段按默认兼容；`PUT /api/ai/assistant-mode` 正文恰为 `{useCloudAssistant:boolean}`，沿用认证/同源/开发者模式有界写入且只改模式偏好，云模式下直接本地 job 以 `409 AI_CLOUD_ASSISTANT_SELECTED` 拒绝、不启动本地模型 worker，在线入口仅在 `active && 已配对 deviceId && (selfService || mcpReady)` 时先 `setBackgroundAllowed(true)` 再携带 `deviceId` 打开（自助配对码会话无需 OAuth `mcpReady`，旧管理员会话仍要求 `mcpReady`），自定义 MCP 部署与默认在线页不匹配时禁用并提示。生成的能力矩阵（`docs/generated-build-capabilities.md`）含派生的“AI 助手能力语义”小节：AI 助手入口与 MCP 配置桥及 AI 页面资产覆盖十个正式环境（由 `FASTBEE_ENABLE_MCP_CONFIG=1` 承载），本地模型对话 job 仅 `esp32s3-F16R8` 编译；`FASTBEE_ENABLE_AI` 未声明按固件默认 0 处理，不得读作设备没有 AI 助手。
- 功能开关应控制实际资源生命周期：未启用时避免初始化专属资源或启动后台任务，关闭后停止相关任务并安全释放可回收的专属 RAM/PSRAM；需要重启才能生效或无法动态回收的资源应明确说明。资源节省区分估算与实测，运行时关闭不等于减少固件 Flash 体积，Flash 体积优化通过编译期裁剪处理。
- 修改配置结构、逻辑 ID 或协议字段时保留旧配置兼容；迁移失败不能静默重置用户配置。新增 API 或改变裁剪行为时检查 `scripts/device-api-test-matrix.json` 及相应契约测试。
- 修改 Web 页面只编辑 `web-src/`，再通过构建脚本生成发布资源。`data/www/assets/logo.png` 与 `data/www/assets/favicon.ico` 是受 Git 跟踪的源资产例外，隔离构建时必须保留。
- HTML/JS/CSS 发布资源采用 gzip-only 形式，使用现有清单和资源检查流程；不要直接修改生成的 bundle、`.gz` 或 Service Worker 清单来修复问题。
- 界面文案直接以中文硬编码（UTF-8），与现有硬编码文案保持一致；新增或修改文案时检查窄屏布局、加载状态、失败提示和离页后的异步回调。
- 遵循 `.editorconfig` 和相邻代码风格，避免顺手格式化无关文件。文本使用 UTF-8；C/C++ 以 `.clang-format` 为参考。
- 依赖或底层库补丁通过现有配置及 `patches/`、补丁脚本维护，不把对 `.pio/`、`node_modules/` 的手工修改作为交付结果。

## 跨芯片与长期稳定性约束

项目目标是让 ESP32、ESP32-C3、ESP32-C6、ESP32-S3 在各自受支持的硬件、内存配置和声明负载范围内长期稳定运行。资源不足时必须明确拒绝超限配置或进入可恢复的保护状态，不得崩溃、静默丢失配置或伪造业务成功。本文规定开发与验收要求，不代表设备已经通过长期验证。

### 覆盖范围

正式发布矩阵以 `platformio.ini`、`README.md` 和生成的能力矩阵为准；当前包括：

| 芯片 | 构建环境 |
| --- | --- |
| ESP32 | `esp32-F4R0`、`esp32-F8R0`、`esp32-F8R8` |
| ESP32-C3 | `esp32c3-F4R0` |
| ESP32-C6 | `esp32c6-F4R0`、`esp32c6-F8R0` |
| ESP32-S3 | `esp32s3-F8R0`、`esp32s3-F8R8`、`esp32s3-F16R0`、`esp32s3-F16R8` |

- 环境名中的 `F` 表示 Flash，`R` 表示 PSRAM；内部 RAM 还需按芯片和运行时实际可用量评估。部署时核实实际容量、总线模式及初始化结果，不能只按环境名推断内存可用。
- 跨芯片公共逻辑、内存管理、调度、协议或构建配置变更，应覆盖全部正式构建环境，并按芯片、PSRAM 有无及容量、板卡和业务负载分别记录实机结果。缺少对应硬件或证据时标记“待验证”，不以一台 S3 的结果代表其他组合。
- 其他容量、厂商自定义板卡及 RGB 专用构建需单独核验配置、资源预算和实机行为，不能直接继承正式环境的通过结论。新增或删除正式环境时同步本表及相关测试清单。
- 离线浏览器覆盖以 `test/browser/offline-device-profiles.json` 和实际执行用例为准；检查其与目标矩阵的差异，不能把部分模拟配置通过描述为全部内存组合通过。

### 实现约束

- **内存与容量准入**：分别统计内部可按字节访问的 DRAM、最大连续块、任务栈和 PSRAM；PSRAM 余量不能代替内部 RAM 预留。组合预算计入外设、规则、首次执行、日志、Web 响应及网络缓冲峰值，分配失败须可处理。新建、修改、导入和启动加载使用一致的容量校验，超限时保留原有效配置及运行态。
- **有界调度与积压**：队列、缓存、历史、日志、连接数和并发任务均设置容量及回收规则，通信、锁等待和重试有明确超时。沿用既有任务池、总线仲裁和非阻塞调度，避免拖住主循环或长期饿死采集任务；看门狗反映实际任务进展，不能靠盲目喂狗掩盖阻塞。计时逻辑覆盖计数器回绕及 NTP 校时变化。
- **功能与保护状态**：功能生效须满足编译支持、用户启用、依赖就绪、资源预算和初始化成功，并受运行期保护状态约束。临时限流或降级保留用户原有启用意图，显示原因和恢复条件，不因一次资源不足永久关闭规则或删除配置。
- **断线与外设故障恢复**：WiFi、MQTT 和外设通信失败采用有界超时与退避，恢复后验证连接、订阅和业务数据。具备离线运行条件的本地采集及规则继续工作；无响应外设不能阻塞其他任务。过期、结果不明或未获准的电机、继电器等动作不得在恢复后擅自重放。
- **持久化与 Flash 寿命**：配置保存、导入及迁移使用既有事务或原子替换机制，覆盖写入失败、断电和重启恢复；失败时保留可恢复的有效版本。避免每次采样或轮询写 Flash，按需求合并写入、限制频率并轮转日志，文件空间不足时明确报错。
- **业务数据完整性**：采集值保留时间及有效性，缺失、过期或错误读数不能用零值伪装成功；有效的零值仍应正常处理。HTTP 成功需包含完整正文，SSE 心跳不代表业务数据更新，按钮确认或指令入队不代表动作完成。

### 稳定性验证与发布准入

- 验证前固定设备身份、固件/Web 摘要、配置版本、启用功能、预期业务及负载范围；按同一套配置和执行模型覆盖无 PSRAM、带 PSRAM、资源受限及组合峰值场景。预期功能依据用户配置确定，不能从故障后的降级状态反推验收目标。
- 相关变更覆盖重复启停、持续采集与上报、浏览器访问、断网重连、外设超时、分配失败及配置恢复。正常负载长测与超负载/故障注入分开记录；后者预先定义预期错误、恢复时限和输出安全状态，不能把预期注入故障混入正常窗口后忽略失败。
- 正式长期验收按 `scripts/README.md` 的 8 小时 Web 功能验收、24 小时及后续 72 小时设备观察流程执行，逐硬件组合核实实际时长、采样覆盖和预期业务持续有效。只读探活不能替代 MQTT/Modbus 数据、规则执行及必要的实物反馈证据；特殊场景有更严格要求时遵循对应计划。
- 内存、延迟、失败率和重启门槛复用 `scripts/device-stability-thresholds.json` 及对应验收脚本，按实际硬件条件选择并核验。新增容量分档需有测量依据，不为取得通过结论放宽阈值；报告同时保留内部 RAM、最大连续块、PSRAM、任务栈、积压量及其趋势，缺少相关采样时明确说明覆盖不足。
- 正常声明负载下的异常重启、OOM/看门狗复位、持续内存泄漏、超阈值下降、正文截断、非预期失败、`no-memory` 降级或 WebGuard `503` 均不得判定为严格稳定性通过。超负载下的保护行为需另外验证拒绝有界、状态可见、恢复后业务正常。
- 只有本次报告的退出状态、结果字段、时长、覆盖和业务门槛均满足要求，才能对对应组合报告“长期稳定通过”。中断、跳过或不足时长不得判通过；支持续跑的观察须保留原始证据且停机时间不计入有效时长，要求连续运行的窗口不能靠拼接中断前后数据满足。

## 工具与本地验证

以下命令从项目根目录执行。使用 Node.js 20+、Python 3 和 PlatformIO；本机 `python` 可能指向旧版本，执行 Python 脚本前确认解释器，优先使用已配置的 PlatformIO 虚拟环境或脚本支持的 `FASTBEE_PYTHON`。Native 测试还需要可用的主机 C++ 工具链。

需要首次安装或恢复锁定依赖时执行；已有可用依赖时不必重复安装：

```powershell
npm ci
npm ci --prefix test/browser
npx --prefix test/browser playwright install chromium
```

按改动范围选择检查，命令定义以当前 `package.json`、`test/browser/package.json` 和脚本为准：

**断点续跑原则（2026-10-15 约定）**：测试链、部署流程和其他多步骤脚本在某一步报错时，修复该处问题后从失败步骤继续执行，不要每次从头全量重跑（如 `npm test` 失败于 test:contracts，就修复后先单独重跑对应脚本/套件，确认绿后再视需要补跑后续段；部署四台设备失败于第二台，就修复后从第二台继续，不重复已成功的第一台）。全量重跑只用于最终整体验证或失败根因不明的场合。

| 场景 | 入口 | 验证范围 |
| --- | --- | --- |
| 纯文档修改 | `node scripts/check-utf8-text.js AGENTS.md`，将文件参数替换为实际改动路径 | 编码；另检查链接和 diff，不要求固件编译 |
| 日常代码回归 | `npm test` | 静态门禁、契约与主机单元测试；包含 Web 资源生成 |
| 定向单元回归 | `npm run test:unit` 或对应测试脚本 | 受影响逻辑，不能自动替代其他相关门禁 |
| C++ Native | `npm run test:native` | 主机编译与 Native 用例，不连接设备 |
| 主机加 Native | `npm run test:regression` | 主机门禁和 Native 回归 |
| 指定固件环境 | `npm run test:firmware -- esp32s3-F16R8` | 固件、LittleFS 构建及当前产物校验，不烧录 |
| Web 发布资源 | `node scripts/build-web-assets.js --env=esp32s3-F16R8` | 生成目标环境的 `data/www/`，不上传 |
| 浏览器用例收集 | `npm run test:e2e:collect` | 检查用例能否解析，不证明界面功能通过 |
| 离线浏览器回归 | `npm run test:e2e:offline` | 本地模拟服务上的交互及布局，不代表实机结果 |
| 默认构建回归 | `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-all.ps1` | 默认启用 `static/native/build`：主机回归、Native 和十个正式固件环境构建；不含独立 `artifacts` 阶段及完整离线浏览器矩阵 |

表中的 `esp32s3-F16R8` 只是示例，必须按实际改动选择目标环境。`npm run test:firmware` 不带环境参数会运行全部正式环境。`npm run test:e2e`、`test:e2e:device` 属于设备测试入口，不能当作默认离线测试执行。

发布前应补齐产物与浏览器检查：在 PowerShell 中执行 `./scripts/test-all.ps1 -Checks static,native,build,artifacts`，并单独执行 `npm run test:e2e:offline`。这些检查仍属于本地验证；设备检查、部署和实物验收按本次发布范围及授权另行执行，不能以默认命令通过代替全部发布验收。

逻辑和行为变更应补充能覆盖原问题的测试，并检查 `scripts/validate-test-coverage.js` 的登记要求。修改芯片宏、驱动、库或分区时执行相关固件构建；跨芯片改动和发布验证按影响范围扩展矩阵。仅文字调整使用文档检查即可。

## 构建与共享资源

- 同一工作区的 PlatformIO、Host/Native 回归、Web 资源生成，以及同一设备的串口读写和部署需串行安排；共享构建或设备操作使用 `scripts/firmware-build-lock.ps1`。锁被占用时等待，不删除锁文件或终止其他任务的进程。
- `deploy.ps1`、`test-all.ps1` 和 Native/固件测试入口已接入锁；直接运行 `npm test`、Web 构建或其他未包锁命令时，在外层获取同一把锁。Web 构建自身的发布锁不能代替整个构建/部署流程的协调。
- `deploy.ps1` 入口固定 `~/.platformio/penv/Scripts` 到 PATH 最前并清除 `PYTHONHOME`/`PYTHONPATH`（penv 环境守卫），防止旧版 mingw64/Git 运行时抢占导致 pio 子进程随机失败；主机单元测试由 `scripts/run-unit-tests.js` 做同样的编译器运行时前置。
- 多个任务正在修改源码时，正式构建应固定源码、配置和测试输入并保留摘要。构建期间输入变化，产物不能作为该次发布的有效证据。

手动包锁示例，`try` 内替换为本次需要的命令，并检查每条命令的退出码：

```powershell
. ./scripts/firmware-build-lock.ps1
$taskBuildLock = Enter-FastBeeFirmwareBuildLock -ProjectRoot (Get-Location).Path -Label 'host-regression'
try {
    npm test
    if ($LASTEXITCODE -ne 0) { throw "npm test failed: $LASTEXITCODE" }
}
finally {
    Exit-FastBeeFirmwareBuildLock -Handle $taskBuildLock
}
```

需要统一构建入口且不烧录时，可执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/deploy.ps1 -Env esp32s3-F16R8 -BuildOnly
```

`deploy.ps1` 不带 `-BuildOnly` 会进入设备写入流程；执行前必须满足下节的目标核验和配置保留要求。RGB 触屏等专用板卡还需对应板级配置，不能仅凭同为 ESP32-S3 就使用通用构建替代。

## 设备操作与配置保护

- ESP32-C3 原生 USB 需保留 GPIO18/19。Windows 设备管理器显示 COM 口后，分开确认 USB 枚举、串口开口、启动日志与 STA 身份。设备管理器代码 43 先查线材和 USB 接口，开口 WinError 31 查设备状态，WinError 5 查串口占用与权限。用 `scripts/serial-diagnostics.py` 默认无复位方式检查，零字节表示启动状态未知。重枚举后重新核对身份，禁止凭旧端口或旧 IP 直接写入。
- C3 下载失败时先核对同一 USB 父设备是否当前在场、最近到达和移除时间。历史 COM 号或驱动状态正常不能证明设备仍在线。区分未枚举、自动进下载失败、已在 ROM 等待、应用启动后 USB 消失。仅在授权范围内做启动对照，保留原应用和配置。
- C3 手动下载要求复位采样时 GPIO9 低、GPIO8 高。核对 BOOT、外接负载和上下拉，尤其是将 GPIO8 配为输出的板卡。应用配置不能证明复位瞬间电平。按住 BOOT，短按并松开 RESET，再松开 BOOT，重新核实身份及 ROM 响应。若仅应用启动后掉线，再查 GPIO18/19 复用、USB 控制器和睡眠。不要强驱绑带引脚或凭串口错误清空 Flash。见[乐鑫启动模式](https://docs.espressif.com/projects/esptool/en/latest/esp32c3/advanced-topics/boot-mode-selection.html)及[原生 USB 限制](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32c3/api-guides/usb-serial-jtag-console.html)。
- 本项目已核对的 ESP32-C3FH4 OLED 板图中，RST2 接 GPIO9（BOOT），RST1 接 EN（复位）。GPIO8 有 R1 10 kΩ 上拉，板载 LED2 低电平点亮。OLED 的 SDA/SCL 分别接 GPIO5/6。板载 LED 亮灭不能证明下载状态，其他 C3 板按各自图纸核对。
- C3 的 `reset run` 可能仍停在 ROM 下载等待。先核对启动模式、固件计时和联网状态。只有确认仍在下载等待、BOOT 已释放且有重启授权，才尝试一次整芯片复位并复查。不能仅凭 CPU running 断定应用启动，不能因串口静默反复重烧。

- 设备测试、烧录、配置导入、重启和外设动作必须处于用户已授权范围。代码修改本身不代表要操作任何已连接设备；已有明确部署授权时，不重复询问相同授权。
- 每次访问设备前核对连接目标与预期 MAC/芯片身份；网络访问核对当前 STA 地址，串口访问核对当前端口。历史 IP、串口编号和相同构建环境都不能单独证明是同一台设备。
- 烧录、分区调整或文件系统写入前，再核对 Flash/PSRAM、分区布局及适用时的活动 OTA 槽。只读 API/Web 巡检无需为这项写入预检额外打开串口或让设备进入下载模式。
- 升级在线设备时，先备份并保留设备身份、网络、认证、MQTT、外设、协议、规则、屏幕布局及非 Web 文件。公开 `docs/` 样例和 `data/config/` 不能直接覆盖现场配置，不能把另一台设备的备份套用到目标设备。
- 区分完整固件更新与仅 Web 更新。仅 Web 更新应保留应用固件、启动和分区信息、NVS 及非 Web 文件；写入范围、当前产物摘要和校验结果必须可追溯。普通全量烧录不能默认视为配置保留升级。
- 设备轮询保持适当间隔，按现有脚本处理超时及限流；不要用高并发重试、无效零值、反复重启或关闭用户功能掩盖异常。
- 电机、继电器和其他输出遵循现有资源仲裁、行程准入及故障保护。电机提示 `TRAVEL_REFERENCE_REQUIRED` 时检查参考位置和准入条件，不通过取消保护或自动重试启动来消除提示。
- `.device-config-backups/`、Flash 备份、认证 Cookie 和含凭据的日志属于私有材料，不提交、不写入公开样例，也不在回复中输出其敏感内容。

## 验收与交付

| 结论 | 所需证据与边界 |
| --- | --- |
| 本地通过 | 本次相关测试的退出码、结果和输入版本；不代表设备通过 |
| 构建通过 | 对应环境的实际编译及产物校验；不代表已经写入设备 |
| 部署完成 | 本次目标设备、产物摘要、写入与读回校验；使用部署报告时核实本次 `written=true`、`verified=true` 等字段，不能沿用旧报告 |
| 设备 API/Web 通过 | 当前设备的请求、资源和界面证据；按钮响应或寄存器读回不证明物理动作 |
| 实物通过 | 实际触摸、输出动作、测量或现场反馈；电机运动不能仅凭 UI 确认或 Modbus 成功判断 |
| 长期稳定通过 | 对应芯片、内存配置和负载满足上述长期验收的时长、采样、资源及业务门槛；短时恢复或其他硬件的通过不能替代 |

- 未执行、缺少硬件、输入变化、观察中断或时长不足时，明确标记“待验证”及原因。
- 新一轮验证使用独立输出目录，保存输入摘要、日志和报告；脚本支持的同一轮断点续跑可在核对原设备、版本和配置后向原目录追加记录。保留历史失败，不能覆盖失败文件，也不能让后续恢复把整个观察窗口改成通过。
- 最终交付说明修改了什么、验证了什么、尚缺哪些证据，并给出关键文件及报告路径。涉及既有计划时同步维护对应实施记录，不扩大完成范围。

## 按任务查阅的文档

- 设备端文档维护在独立的 `FastBee-doc` 仓库，本机目录为 `D:\project\gitlab\FastBee-doc\docs\device`。修改前先检查该仓库适用的 `AGENTS.md` 和 `git status --short`，保留已有改动；本机目录不存在时，查阅[在线设备端文档](https://fastbee.cn/doc/device/)。
- 项目能力与构建环境：[README.md](README.md)、[生成的能力矩阵](docs/generated-build-capabilities.md)。
- 测试、部署和诊断脚本：[scripts/README.md](scripts/README.md)。
- 公共资源、容量准入及恢复要求：[资源与稳定性验收约束](docs/generic-resource-stability-contract.md)；量化验收门槛：[设备稳定性阈值](scripts/device-stability-thresholds.json)。历史实施记录不作为本次通过证据。
- 设备样例与私有备份边界：[docs/README.md](docs/README.md)，再按目标板卡查看对应子目录。
- 系统改进任务：[项目审计与改进计划](docs/project-audit-and-improvement-plan-20261013.md)（含顺序执行步骤与在途事项接管）；2026-10-01 系统改进计划集群与 2026-10-05 交接文档已于 2026-10-13 清理，历史内容见 git 记录。
- 持续集成检查：[.github/workflows/ci.yml](.github/workflows/ci.yml)。
- `AGENTS.md` 文件约定：[OpenAI 官方说明](https://learn.chatgpt.com/docs/agent-configuration/agents-md)。
