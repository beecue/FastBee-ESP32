# FastBee-ESP32 项目协作说明

本文件适用于仓库根目录及子目录；子目录的 `AGENTS.md` 可补充更具体的约定。用户当前任务的明确要求优先。本文件只保留协作规则和关键边界，具体设计以实现、测试及专项文档为准。

## 编程助手的模型与推理强度选择

- 开始任务和切换阶段时，分别评估执行难度（步骤、依赖、影响范围、回滚成本）和内容难度（专业性、歧义、正确性要求），按较高者自动选档。用户明确指定模型或推理强度时优先遵从。
- **简单任务**优先使用快速模型和低推理强度，适合明确的文案修订、定位文件、执行既定命令和整理结果。
- **常规任务**使用通用模型和中等推理强度，适合单模块开发、定位可复现问题、补充测试和常规审查。
- **复杂或高风险任务**优先使用推理能力强的模型和高推理强度，适合跨仓契约、架构迁移、权限与数据安全、并发故障、设备写入和发布决策。重大且难以回滚的决策可使用最高可用推理强度。
- 遇到证据冲突、根因不明、验证失败或影响范围扩大时，重新评估并按需升级。方案明确后，重复执行和结果汇总可降档。不得为提速省略必要的授权、测试、回读或验收。
- 仅在运行环境支持且允许时自动选择或切换模型。模型固定时沿用当前模型，在可调范围内调整推理强度；两者均固定时按任务难度调整分析和复核深度，不声称已切换模型。

## 工作约定

- 功能开发直接在 `ai-assistant` 分支进行，不新建功能分支；开始工作前确认当前分支，避免在其他分支提交。
- 默认使用简体中文沟通，代码标识符、命令和日志字段保持原文。
- 修改前检查 `git status --short`，按任务阅读相关源码、配置、测试和文档。历史报告不能作为当前工作区的验证结果。
- 保留已有未提交修改和其他任务的成果，只改本次相关文件。不得擅自执行 `git reset --hard`、`git checkout --`、`git clean` 或批量清理证据目录。
- 围绕当前需求做必要修改，优先复用现有实现，避免无关重构、抽象、依赖引入和过度优化。
- 优先更新已有文件，不生成无用或重复文件。本次创建且无需交付或留证的临时文件须在结束前清理；不得清理用户文件、其他任务成果和历史证据。
- 项目临时产物统一放在仓库内：隔离目录和工作区快照以 `fastbee-` 开头，其他临时产物放入已忽略的 `tmp/`，并通过 `.gitignore` 排除；不得散落到仓库外。
- “只评估”“只诊断”“审核”按只读任务处理；“修改”“实现”“完善测试”须完成实现和验证。继续既有计划时逐项落实并更新证据，不把有实物依赖的项目提前标为完成。
- 未要求提交或发布时，保留为可审核的本地改动。

## 从 Gitee 同步到 GitHub

本机镜像任务默认只处理 `FastBee-ESP32`。脚本 `D:\project\github\sync.bat` 调用同目录的 `sync.py`，每次读取 Gitee 远程 `master`。它不切换或提交当前开发分支，未推送的改动、其他分支和标签不会同步。

| 用户要求 | PowerShell 命令 |
| --- | --- |
| 只检查差异 | `& 'D:\project\github\sync.bat' --check FastBee-ESP32` |
| 获取最新代码到本地镜像，不推送 | `& 'D:\project\github\sync.bat' --pull-only FastBee-ESP32` |
| 把本项目同步到 GitHub | `& 'D:\project\github\sync.bat' --sync FastBee-ESP32` |

- 批量操作时将末尾的项目名换成用户点名的列表，如 `FastBee-Edge FastBee-Robot`。只有明确要求全部五个项目时才换成 `--all`。支持 `FastBee`、`FastBee-App`、`FastBee-ESP32`、`FastBee-Edge`、`FastBee-Robot`。
- `--pull-only` 只快进 `D:\project\github\FastBee-ESP32` 的本地 `master`。用户明确要求同步到 GitHub 时直接执行 `--sync`，它会先获取最新代码，再按需快进、推送并核验。两个选项都不再提示确认。
- 检查 `$LASTEXITCODE`，逐项报告提交 ID、是否推送及跳过或失败原因。保留未提交改动，遇到分叉不强推。详细用法见 `D:\project\github\AGENTS.md`。

## 四仓多会话协调

| 仓库 | 本机主检出 | 开发分支 | 职责 |
| --- | --- | --- | --- |
| FastBee-ESP32 | `D:/project/gitee/fastbee-esp32` | `ai-assistant` | 固件能力、烧录与配网协议、个人配对、设备配置和共享脚本上游 |
| FastBee-Edge | `D:/project/gitee/fastbee-edge` | `master` | Linux 安装、本机能力、设备预检、停用保存、回读、导入导出和批量应用 |
| FastBee-Doc | `D:/project/gitlab/FastBee-doc` | `vitepress` | 双语设备初始化、AI 助手、资料授权、方案审核、单台 HTTPS 交接和共享脚本副本 |
| FastBee-Admin | `D:/project/gitlab/fastbee-admin` | `mcp` | MCP 工具目录、文档解析、在线规划、授权、审计、方案库及批次预检 |

1. **确定范围**　新开、续接或追加任务时，先对照四仓职责确定影响。检查涉及仓库的根目录及就近 `AGENTS.md`、分支、工作树和 `git status --short --branch`，保留在途改动。各仓独立构建、验权和发布。本机路径只用于定位和显式联测，产品和常规构建不依赖相邻源码。单仓任务按本仓流程处理，无需为无关功能构建其余仓库。
2. **登记与分工**　新开、续接、追加均先查 ESP32 主检出的 `artifacts/coordination/ACTIVE.md`、所指批次总表和 `artifacts/coordination/inbox/`。只读讨论不写文件。修改前已有专项更新自己的交接，新专项独占新建 `<日期时间>-<任务短名>.md`，追加需求标为进行中。登记负责人、仓库、文件或改动块、设备范围、依赖和待测项。复查交叉登记，同一改动块只由一个会话负责，冲突时先做独立项。仅主协调会话更新入口和总表。入口缺失或过期时核对在途作业，有并行任务时登记并在回复中保留交接。无活动批次时按本仓约定继续。不建立或恢复额度轮询。
3. **同步开发**　按任务风险和可用模型分工。接口变更先对齐版本、字段、权限、失败行为和公开样例，同步更新受影响仓库的实现、用例与说明。修改公共协作规则时同步更新四份根 `AGENTS.md`，统一换行后逐字比对本节。共享脚本从上游生成并校验摘要，禁止手改 Doc 的 vendor 副本。
4. **统一验收**　有活动批次时，专项按分工补用例，收齐前不重复启动公共回归或构建。主协调会话核对在途作业、冻结实际输入，按各仓锁和工具链组织验收。ESP32 主机测试、Native、Web 和固件构建按 `scripts/firmware-build-lock.ps1` 串行。保留已启动作业及其锁和日志。仅复用输入、环境、工具链、范围一致且成功的结果。缺仓、跳过、输入已变的旧收据及未执行项均不能算通过。
5. **交接与授权**　结束或阻塞时标明就绪或阻塞、是否停止修改输入、各仓分支和提交、未提交输入范围、测试结果与剩余条件。登记和交接不含凭据、原始私有配置或日志，不提交本机登记。模拟、实际进程、实机、真实租户分别记录。USB 与设备方案由主线汇总到 Edge 的 `docs/device-onboarding-ai-plan.md` 和 `docs/device-onboarding-field-acceptance.md`，各仓其他计划入口不变。跨仓任务不自动授权连接现场、写设备、部署、提交或推送。

### 四仓联动测试

按变更选择下列联测，并保留各仓原有门禁。路径以所属仓库根目录为准。显式联测前按 ESP32 的 `scripts/README.md` 设置 PowerShell 变量 `$docRepo`、`FASTBEE_ARDUINO_REPO`、`FASTBEE_ADMIN_REPO`、`FASTBEE_EDGE_REPO`。后三项是环境变量，均指向可信仓库根目录。Doc 契约测试另设 `FASTBEE_REQUIRE_CROSS_REPO=1`。逐项核对退出码、实际用例和跳过数。

| 变更 | 联测入口与验收重点 |
| --- | --- |
| 设备类型、USB、配网或恢复 | Doc 的 `tools/e2e/device-onboarding.spec.mjs` 和 `tools/e2e/edge-onboarding.spec.mjs` 核对双语切换、串口释放和身份隔离。Linux 安装联跑 Doc 的 `tools/edge-bootstrap-pty.mjs`、Edge 的 `edge_bootstrap_test.py` 和 `bootstrap_serial_live.py`。结果不明只查原任务 |
| ESP32 工具、配对或共享脚本 | Doc 运行 `node tools/sync-device-ai-tools.mjs --source="$env:FASTBEE_ARDUINO_REPO" --check`，联验 `device-ai-sync`、`device-ai-cross-repo-contract`、`device-ai-screen` 和 Admin 的 `DeviceAiToolContractTest`。MCP 测试 JVM 的 `fastbee.device.ai.contract` 指向 ESP32 的 `test/fixtures/mcp/device-ai-tools-v1.json` 绝对路径。配置桥另验 ESP32 Native 与浏览器 52～55，56 实机单列 |
| 方案版本、分节、转换或绑定 | 从 Edge 根目录执行 `node test/integration/device_scheme_interop.mjs "$docRepo" "$env:FASTBEE_ADMIN_REPO" "$env:FASTBEE_ARDUINO_REPO"`。联验 ESP32 的 `test_device_scheme.mjs`、`device-scheme-review.mjs`，Doc 的 `device-scheme-paired.test.mjs`、`edge-onboarding.test.mjs`，Edge 的 `DeviceSchemeTest`、`GatewayLive.Schemes` 和 Admin 的 `GatewaySchemeTest`。将 MCP 测试 JVM 的 `fastbee.gateway.web` 指向 Edge 的 `web-src` 绝对路径 |
| MCP、资料、权限或回执 | 联验 Doc 的助手、Edge 的本地助手与浏览器、Admin 的工具注册表、授权、方案库、管理前端和受影响的 Worker 用例。企业预检另跑 `GatewayLive.SchemeConnector` 和 `EdgeSchemeLibraryTest`。覆盖旧端降级、越权、撤销、断线、重复提交、重启和拒绝后状态 |

ESP32 个人配对、MCP 用户和网关登录身份不得互换。仅网关工具发现使用 `/mcp?client=fastbee-gateway-web`，握手、文档工具发现和调用保留原 `/mcp` 地址与代理前缀。上传原件与发送摘录分别确认。模型、文档和方案不能授予权限。未知版本或分节保留原文并提示升级。目标机重新核对能力、绑定和修订，保存、回读、启采及现场输出分别验收。ESP32 个人方案仅单台确认、停用保存和回读，当前仅模拟验证，保持 `batchApply=false`。Edge 浏览器批量导入逐台授权，先试点再分组。企业预检 `/connector/v1/edge` 默认关闭，只读，不允许写配置、执行系统命令或控制设备。

## 项目定位与目录

FastBee-ESP32 是面向 ESP32 系列的零代码 Web 物联网固件：通过外设配置初始化硬件，通过外设执行配置触发器、条件、动作和联动规则，支持 MQTT/MQTTS 与 Modbus RTU 主站。固件使用 C++、Arduino 和 PlatformIO；Node.js 仅用于 Web 构建及主机测试。芯片、Flash、PSRAM、分区和功能裁剪以 `platformio.ini` 及板卡配置为准。

跨仓工具链与命令见[四仓协作与文档检查](scripts/README.md#四仓协作与文档检查)，助手边界见[设备 AI MCP 工具与文档契约](docs/ai-mcp-tool-contract.md)。

| 改动 | 维护位置 | 联动检查 |
| --- | --- | --- |
| 设备配置、受控 API、MCP 连接器和共享 JS | FastBee-ESP32 的固件与 `web-src/` | 工具参数、浏览器注入字段、Doc 副本及 Admin 注册表 |
| 设备手册、在线烧录、配网与在线助手 | FastBee-doc 的 `docs/` 与 `tools/` | 合并镜像和 manifest、共享 JS 摘要及跨仓契约，禁止手改 vendor 副本 |
| MCP 云服务与管理后台 | fastbee-admin 的 `springboot/fastbee-ai-mcp/` 与 `vue/` | 工具注册、自助与企业会话边界、草案及回读 |
| Linux 网关初始化与跨产品设备方案 | FastBee-Edge 的 `scripts/`、`src/web/SchemeRoutes.cpp` 和 `web-src/` | Doc 的 DEBUG 串口向导、Admin 的网关工具、ESP32 的方案转换与目标机预检 |

### AI 助手与 MCP 的四仓联动

- **FastBee-ESP32** 维护设备 API、编译能力、MCP 连接器和共享脚本上游 `web-src/modules/ai/`。变更工具名、参数、配置分节或读写行为时，按[设备 AI MCP 契约](docs/ai-mcp-tool-contract.md)核对设备实际能力、认证、版本冲突和回读。新增设备 API 不自动授予模型调用权限。
- **FastBee-doc** 维护在线设备助手、手册和浏览器端工具执行。共享脚本按该仓 `docs/AGENTS.md` 和 `tools/AGENTS.md` 同步并校验摘要，禁止手改 vendor 副本。**fastbee-admin** 的 `springboot/fastbee-ai-mcp/` 维护云端工具注册表 `FastBeeToolRegistry`、会话授权与调用校验，`vue/` 维护管理界面。涉及 Edge 时联查 `web-src/js/mcp.js` 和 `src/web/SchemeRoutes.cpp`。按产品逐项核对工具参数、浏览器注入的设备身份和基准版本、自助与企业权限、草案确认及执行后回读。
- 涉及上述契约时，按[四仓协作与文档检查](scripts/README.md#四仓协作与文档检查)将 `FASTBEE_ARDUINO_REPO` 和 `FASTBEE_ADMIN_REPO` 指向实际检出，在 FastBee-doc 根目录设置 `FASTBEE_REQUIRE_CROSS_REPO=1`，依次执行 `node tools/sync-device-ai-tools.mjs --source="$env:FASTBEE_ARDUINO_REPO" --check` 和 `node --test tools/device-ai-sync.test.mjs tools/device-ai-cross-repo-contract.test.mjs tools/device-ai-screen.test.mjs`。屏幕编辑器由固件仓 `scripts/export-screen-editor.mjs` 导出。需更新副本时用同一同步命令去掉 `--check`，随后复验。改动云端工具时另在 Admin 运行 `DeviceAiToolContractTest`。分别记录各仓版本和结果，缺仓或跳过时标记待验证。涉及网关或方案适配时，按[四仓联动测试](#四仓联动测试)追加对应验证。

| 路径 | 职责 |
| --- | --- |
| `src/`、`include/` | 固件实现及头文件，按 `core`、`network`、`peripherals`、`protocols`、`screen`、`security`、`systems`、`utils` 分层 |
| `web-src/` | HTML、JavaScript、CSS 和页面模块源码 |
| `data/config/` | LittleFS 出厂默认配置，不代表现场配置 |
| `data/www/` | 自动生成的 Web 发布资源；源资产例外见修改原则 |
| `partitions/`、`platformio.ini` | 分区、依赖、构建环境和编译能力 |
| `scripts/` | 构建、资源生成、部署、验证及诊断入口 |
| `test/` | Native、主机及 Playwright 测试；`run_tests.cpp` 为 Native 入口 |
| `docs/`、`images/` | 公开样例、设计、验收文档及图片 |
| `vendor/`、`patches/` | 固化第三方源码及其补丁 |
| `managed_components/` | ESP-IDF 组件管理器输出，不提交 |
| `tmp/` | 本地临时产物，不提交 |
| `.pio/`、`node_modules/`、`dist/`、`artifacts/` | 构建缓存、依赖、发布产物和验证证据，不作为业务源码编辑 |

### FastBee-Edge 设备方案与四仓联动

- **设备初始化**　Doc 的 `docs/.vitepress/theme/components/DeviceOnboarding/` 分开处理 ESP32 烧录与配网、已有 Linux 的 Edge 安装。Edge 的 `FBEDGE1` 只用于用户选定的私密 DEBUG 控制台。切换设备类型时核对串口释放和会话隔离，禁止将控制台内容、口令或安装授权发给 MCP，配对凭据不得进入模型上下文。安装不依赖 Admin。
- **方案兼容**　以 Edge 的 `docs/device-scheme-v1.schema.json` 和本仓 [device-scheme.mjs](scripts/device-scheme.mjs) 支持的交集为准。当前仅转换双方支持的温湿度意图，具体映射见[方案说明](docs/device-scheme.md)。逐台重新核对能力、当前库存、绑定与修订，禁止沿用源设备引脚、地址、凭据或确认。未知版本或分节保留原文并提示升级。缺少目标能力时不开放保存。ESP32 个人配对只限本机单台，停用保存须逐次确认并回读，当前仅模拟验证，保持 `batchApply=false`。Edge 批量导入逐台授权，通过目标机 `/api/schemes/` 预检后先试点再分组。
- **MCP 边界**　按 Admin 的 `docs/gateway-chat.md` 区分 ESP32 工具与 `fastbee_gateway_*`。仅网关工具发现使用 `/mcp?client=fastbee-gateway-web`，ESP32 沿用原目录。个人配对、平台用户和网关登录身份不能互换。企业预检 `/connector/v1/edge` 默认关闭，只读，不能写配置或控制设备。预检结果不证明已保存或已执行。

联测按[共享锁约定](#构建与共享资源)和[脚本说明](scripts/README.md#四仓协作与文档检查)执行。固件配置桥改动重点核对 Native 的 `test_ai_mcp_tools.cpp`、`test_mcp_config_apply.cpp`。个人配对缺能力时保留原流程，验证取消、撤销、迟到回执及 `UNKNOWN` 只读恢复。

## 修改原则

- 屏幕设计功能统一放在现有屏幕面板，不新增细分菜单。各芯片共用设计器，按编译能力与硬件开放。组件须有配置校验、资源预算和渲染测试，交互须验证触摸及安全边界，预览不能控制实物。颜色、主题、模板须兼容旧配置并保留用户选择。同步核对 Web、固件、API、MCP 和手册，开发抽测代表环境，发布前验证完整矩阵。详见[屏幕设计专项](docs/screen-visual-designer-upgrade-plan-20261224.md)。

- 应用桌面复用 `page-link`、逻辑页面 ID 和现有屏幕任务。图标只导航，确认与故障提示最后绘制。LVGL 仅在 P4 或带 PSRAM 的 S3 定制构建验证，依赖归档先核对摘要。修改时同时测轻量回退、中文裁剪、壁纸切换、分条像素一致性、动画停止、内存准入及退出重入。离屏图标明分辨率和渲染路径，不能用主机数据推断实机稳定性。

- 新增驱动按[驱动验收规范](docs/peripheral-driver-reliability-plan-20261224.md)登记芯片、资源生命周期、故障处理、契约和 L0～L5 证据。同批补正常、异常、退出重入和冲突测试，执行 `npm run test:drivers` 及对应主机回归。模拟实现仅限测试目录，未经实物核验不得宣称实物通过或默认推荐。

- 固件沿用现有 manager/service/driver 分层，同步检查头文件、调用方和错误路径。外设访问、资源仲裁及电机动作须通过既有服务，不得在 Web 路由或页面中绕过。
- 区分“已编译”“用户已启用”和“运行时可用”。新增能力须同步检查编译宏、运行时开关、依赖、资源预算、API 和 Web 展示。
- 可选且占用额外资源的功能应复用 `RuntimeFeatureManager`、`features.json` 和资源预算机制，默认关闭并保留用户已有选择，不另建平行开关。`aiAssistant` 已从运行时功能注册表移除；MCP 入口由编译能力提供，不得内置任何凭据，出厂 AI 配置只含非秘密默认值。
- 功能开关须控制实际资源生命周期：关闭后停止任务并安全释放可回收资源；需要重启或无法动态回收时明确说明。运行时关闭不等于减少 Flash 体积，裁剪通过编译配置完成。
- 修改配置结构、逻辑 ID 或协议字段须兼容旧配置；迁移失败不得静默重置用户配置。新增 API 或改变裁剪行为时检查 `scripts/device-api-test-matrix.json` 和契约测试。
- Web 只编辑 `web-src/`，再通过构建脚本生成发布资源。不得直接修改生成的 bundle、`.gz` 或 Service Worker 清单。`data/www/assets/logo.png` 与 `favicon.ico` 是受 Git 跟踪的源资产例外。
- 发布资源采用 gzip-only 和现有清单检查流程。界面文案使用 UTF-8 中文硬编码，并检查窄屏、加载、失败提示及离页异步回调。
- 遵循 `.editorconfig`、相邻代码风格和 `.clang-format`，不顺手格式化无关文件。底层库改动通过现有配置及 `patches/` 维护，不交付对 `.pio/` 或 `node_modules/` 的手工修改。

## 构建矩阵与稳定性

统一按主控芯片和容量命名，共 5 个系列、12 个环境。下表是命名范围。已准入的常规构建以 `platformio.ini`、`scripts/idf/libraries.json` 和 [生成的能力矩阵](docs/generated-build-capabilities.md) 为准。

另列开发目标 `esp32s3-F4R0`，在 `platformio.ini` 和 `scripts/idf/development.json` 登记，须显式指定。仅供本地单槽、无 PSRAM 验证。`esp32s3-F4R0-ros` 和 `esp32s3-F4R2-ros` 由[独立遥测工程](docs/robot-micro-ros-build.md)生成。三个开发目标均不进入十档常规发布、FIM 自动匹配或 P4 板级验收。不可用同容量替代硬件档案。

| 芯片 | 构建环境 |
| --- | --- |
| ESP32 | `esp32-F4R0`、`esp32-F8R0`、`esp32-F8R8` |
| ESP32-C3 | `esp32c3-F4R0` |
| ESP32-C6 | `esp32c6-F4R0`、`esp32c6-F8R0` |
| ESP32-S3 | `esp32s3-F8R0`、`esp32s3-F8R8`、`esp32s3-F16R0`、`esp32s3-F16R8` |
| ESP32-P4 | `esp32p4-F16R32`、`esp32p4-F32R32`（板级验证中，尚未准入常规发布） |

- `F` 为 Flash、`R` 为 PSRAM，单位为 MiB。厂商、板型、屏幕、联网协处理器只进入硬件档案、驱动与镜像匹配条件，不另设构建环境。历史名称只用于兼容识别，解析时保留原板型约束。
- OSPTek 4 Pro 归入 `esp32s3-F16R8`，保留 OPI、RGB、触摸与语音档案。幻尔 P4+C5 归入 `esp32p4-F16R32`，微雪 7B、7B-C 归入 `esp32p4-F32R32`，两版分别核验。其他 P4+C6 按实测容量匹配，禁止根据协处理器推断容量。
- 同名不保证镜像可互刷。实测主控、容量、总线、板卡修订、分区与驱动，核验硬件档案、镜像标识及摘要。匹配不明确时停止写入。P4 的探针、临时 ELF 或实验镜像均不得自动成为下载或发布候选。环境变化须同步入口、测试、Doc、Admin 与本文。

### 实现约束

- **两级资源管理**：按容量环境维护推荐编译项，开发者用 `npm run configure:features -- <环境>` 查阅。先预览，指定 `--write` 才写入该环境。以 `platformio.ini` 的最终宏驱动两套构建、依赖和 Web 裁剪。定制产物不能混入通用发布。新增可裁剪功能须验证开启、关闭和恢复推荐配置，保留硬件档案、分区和安全约束。
- **运行时功能**：在现有功能配置页区分编译能力、用户选择、启动状态、资源准入和实例观察。保存后回读，重启生效、按需分配和清理未完成分别提示。用应用长度与 Web 压缩体积核对编译收益，用同负载的启用前、运行中和停用后的内存数据核对运行收益。未取得实测数据时只标估算。
- **内存准入**：分别评估内部 DRAM、最大连续块、任务栈和 PSRAM，PSRAM 不能替代内部 RAM 预留。新建、修改、导入和启动加载采用一致容量校验；超限须保留原有效配置及运行态，分配失败可恢复。
- **有界调度**：队列、缓存、历史、日志、连接和并发任务均须有容量、回收及超时规则。沿用任务池、总线仲裁和非阻塞调度；看门狗不得掩盖阻塞，计时须处理回绕和 NTP 校时。
- **降级与恢复**：功能生效须同时满足编译、启用、依赖、资源和初始化条件。临时降级保留用户启用意图并显示原因和恢复条件。断线恢复后验证连接和业务数据，不得擅自重放过期或结果不明的输出动作。
- **持久化与数据**：配置写入使用既有事务或原子替换，覆盖失败、断电和重启恢复。避免采样轮询写 Flash。缺失、过期或错误读数不得以零值伪装成功；HTTP 完整正文、SSE 心跳、指令入队和物理动作不可相互替代。

### 稳定性验证与发布准入

- 验证前固定设备身份、固件/Web 摘要、配置版本、功能和预期负载，覆盖无/有 PSRAM、资源受限及组合峰值。离线模拟通过不代表全部硬件通过。
- 日常按影响和风险抽测少量代表环境，复用同输入、同工具链的有效收据。优先覆盖出现过回归的环境、容量边界及关键差异。记录实际验证范围、跳过项和原因。不要为日常测试补编历史版本或重复整个矩阵。
- 正常负载长测与故障注入分开记录。缺少硬件或证据时标记“待验证”。抽测结果仅对已测环境有效。
- 正式长期验收按 `scripts/README.md` 的 8 小时 Web、24 小时及后续 72 小时流程执行，并满足 `scripts/device-stability-thresholds.json`。只读探活不能替代 MQTT/Modbus 数据、规则执行和必要的实物反馈。
- 正常负载下出现异常重启、OOM/看门狗复位、泄漏、正文截断、非预期失败、`no-memory` 降级或 WebGuard `503`，不得判为严格稳定通过。中断、跳过、时长不足或拼接窗口均不算通过。
- 不为取得通过结论放宽阈值；保留内部 RAM、最大连续块、PSRAM、任务栈、积压及趋势，采样不足须明确说明。

## 工具与本地验证

命令从仓库根目录执行，使用 Node.js 20+、Python 3 和 PlatformIO。本机 `python` 可能过旧，优先使用 PlatformIO 虚拟环境或脚本支持的 `FASTBEE_PYTHON`；Native 测试还需主机 C++ 工具链。

首次安装或恢复锁定依赖时执行（已有可用依赖则跳过）：

```powershell
npm ci
npm ci --prefix test/browser
npx --prefix test/browser playwright install chromium
```

| 场景 | 入口与边界 |
| --- | --- |
| 纯文档 | `node scripts/check-utf8-text.js AGENTS.md`（替换为实际文件），另检查链接和 diff |
| 日常回归 | `npm test`：静态门禁、契约、主机测试及 Web 资源生成 |
| 定向/Native/主机加 Native | `npm run test:unit`、`npm run test:native`、`npm run test:regression` |
| 指定固件 | `npm run test:firmware -- esp32s3-F16R8`，可显式选择多个环境，省略时仅抽测，不烧录 |
| Web 资源 | `node scripts/build-web-assets.js --env=esp32s3-F16R8` |
| 浏览器收集/离线回归 | `npm run test:e2e:collect`、`npm run test:e2e:offline`；不代表实机通过 |
| 日常综合检查 | `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-all.ps1`，含 static/native/build，构建默认抽测 |

表中环境仅为示例，应按改动选择目标。`test:e2e`、`test:e2e:device` 是设备测试入口，不能当作离线测试。逻辑和行为变更应补充覆盖原问题的测试，并检查 `scripts/validate-test-coverage.js` 的登记要求。

多步骤测试或部署失败后，从失败步骤修复并续验。发布前才按同一版本对完整发布矩阵运行 `./scripts/test-all.ps1 -Checks static,native,build,artifacts` 和 `npm run test:e2e:offline`，逐项比较资源、归档并验收。当前十项常规目标与两项 P4 待验目标分列，P4 准入时同步扩充全量检查。不得把少量抽测或十项通过写成十二项全部通过。设备和实物操作遵守实际授权范围。

## 构建与共享资源

- 同一工作区的 PlatformIO、Host/Native、Web 构建，以及同一设备的串口和部署操作须串行。共享操作使用 `scripts/firmware-build-lock.ps1`；锁被占用时等待，不删锁或终止其他进程。
- `deploy.ps1`、`test-all.ps1` 和 Native/固件入口已接锁；直接运行 `npm test`、Web 构建等未包锁命令时，在外层获取同一把锁并检查退出码。
- `deploy.ps1` 已处理 PlatformIO penv 的 PATH 和 Python 环境。正式构建须固定源码、配置和测试输入并保留摘要；构建期间输入变化则产物证据失效。
- 只构建不烧录可用 `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/deploy.ps1 -Env esp32s3-F16R8 -BuildOnly`。不带 `-BuildOnly` 会写入设备。需要特定硬件档案的设备不得用同名通用镜像替代。

## 发布与在线烧录同步

- `scripts/build-all-artifacts.ps1` 生成 `dist/firmware/all-latest/fastbee-<env>.bin` 合并固件，包含 bootloader、分区表、应用和从仓库根目录 `data/` 打包的 LittleFS。正式环境缺一不可，禁止只发布应用 bin。
- 出厂配置须为基本空的默认配置，不得包含现场备份、用户启用项、WiFi/MQTT/模型 Key、设备账号或配对码；不得用 `docs/` 示例或现场提取配置替代。
- 发布产物生成后，先按[路径说明](scripts/README.md#四仓协作与文档检查)核对目标并预演。非相邻检出须显式指定 `--fim-dir` 或设置 `FASTBEE_FIM_DIR`。正式同步必须执行 `node scripts/sync-fim-to-docs.js`，同步到 FastBee-doc 的 `docs/device/fim/`，再用 `node scripts/validate-fim-manifest.js --require` 复核。构建入口可使用 `-SyncFimDocs`；脚本参数及覆盖方式见 `scripts/README.md`。
- 同步脚本不代替 FastBee-doc 的提交、`pnpm docs:build` 和部署。线上烧录验收须覆盖环境选择、manifest 下载、真实浏览器下载、烧录启动、AP 配网和 AI 入口；未执行的步骤明确标记 `NOT_RUN`。
- FastBee-doc 侧以其 `AGENTS.md` 为准；移动 `docs/device/fim/` 时须同步修改 `FastBeeArduinoFlasher` 组件。

## MCP、AI 与扩展能力边界

- 秘密信息（WiFi/邮箱密码、模型 Key、设备账号密码、配对码、token 等）只能经受控链路使用，不得进入云端、模型上下文、URL、日志、审计、浏览器持久存储、Git 或出厂配置。
- 本地 AI 复用 `AiConversationManager` 单任务 worker 和有界上下文，不引入第二套推荐器、模型权重、视觉/PDF/OCR 或向量数据库。工具目录、模板复制、revision 注入等契约以 `docs/ai-mcp-tool-contract.md` 和测试为准。
- 硬件档案按主控、板卡、驱动、实例绑定和业务意图组合。不得由 I2C/Modbus 地址推断型号、寄存器、电气极性或接线；UNVERIFIED 不进入默认推荐，缺失事实须显式确认。
- 设备维护由 `ManagedMaintenanceService` 承载，必须经 120 秒一次性确认；模型不得直接执行维护。本地 OTA 只允许浏览器文件直传设备并校验大小和 SHA-256。
- MCP 后台运行：自助 AI 配对会话在设备管理页面仍打开时自动允许 hidden 后台连接，不提供关闭开关；其他配对会话仍须对当前会话显式授权。所有会话的离页、离线、撤销或到期仍须停止。配对码只短期保存在页面内存；自动交接只能在用户点击、合法目标 origin 和有效配对上下文下执行一次，并及时清理 URL 与交接状态。
- UNKNOWN 只做只读恢复；`accepted/persisted/readback/observed/physicalConfirmed` 相互独立，不得互相推导。
- `FASTBEE_ENABLE_MCP_MAINTENANCE`、OTA、IR/RF、远程资源和本地模型等能力按构建环境裁剪，详见生成的能力矩阵。不得删除容量检查、伪造支持状态或把本地模型能力误认为全部 AI 入口能力。
- 串口配网是编译能力，仅在匿名纯 AP 或未联网 APSTA 的启动限时窗口受理；WiFi 密码只在浏览器与设备串口间传输，不进入其他存储或日志。
- 平台产品联合导入包复用确定性生成器，只读采集公开配置且不得包含秘密或脱敏占位值。真实平台导入、发布和 MQTT 闭环未验收时保持 `NOT_RUN`；详见 [平台产品联合导入包使用说明](docs/product-bundle-export.md)。

## 设备操作与配置保护

- 设备测试、烧录、配置导入、重启和外设动作必须在用户授权范围内；代码修改本身不代表授权操作设备。已有明确部署授权时不重复询问同一授权。
- 访问前核对当前端口、STA 地址及预期 MAC/芯片身份。历史 IP、串口编号或构建环境不能单独证明设备身份。
- ESP32-C3 原生 USB 需保留 GPIO18/19。Windows 设备管理器显示 COM 口后，分开确认 USB 枚举、串口开口、启动日志与 STA 身份。设备管理器代码 43 先查线材和 USB 接口，开口 WinError 31 查设备状态，WinError 5 查串口占用与权限。用 `scripts/serial-diagnostics.py` 默认无复位方式检查，零字节表示启动状态未知。重枚举后重新核对身份，禁止凭旧端口或旧 IP 直接写入。
- C3 下载失败时先核对同一 USB 父设备是否当前在场、最近到达和移除时间。历史 COM 号或驱动状态正常不能证明设备仍在线。区分未枚举、自动进下载失败、已在 ROM 等待、应用启动后 USB 消失。仅在授权范围内做启动对照，保留原应用和配置。
- C3 手动下载要求复位采样时 GPIO9 低、GPIO8 高。核对 BOOT、外接负载和上下拉，尤其是将 GPIO8 配为输出的板卡。应用配置不能证明复位瞬间电平。按住 BOOT，短按并松开 RESET，再松开 BOOT，重新核实身份及 ROM 响应。若仅应用启动后掉线，再查 GPIO18/19 复用、USB 控制器和睡眠。不要强驱绑带引脚或凭串口错误清空 Flash。见[乐鑫启动模式](https://docs.espressif.com/projects/esptool/en/latest/esp32c3/advanced-topics/boot-mode-selection.html)及[原生 USB 限制](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32c3/api-guides/usb-serial-jtag-console.html)。
- 本项目已核对的 ESP32-C3FH4 OLED 板图中，RST2 接 GPIO9（BOOT），RST1 接 EN（复位）。GPIO8 有 R1 10 kΩ 上拉，板载 LED2 低电平点亮。OLED 的 SDA/SCL 分别接 GPIO5/6。板载 LED 亮灭不能证明下载状态，其他 C3 板按各自图纸核对。
- C3 串口不可用且已获烧录授权时，可核对同一 USB 父设备下的 WinUSB 调试接口，尝试乐鑫 OpenOCD 的 `board/esp32c3-builtin.cfg` 直接烧录。用 `adapter serial` 按 USB 序列号原始大小写锁定目标，再核对芯片 MAC，不能只按 VID/PID 选板。仍须持锁、同机备份、保留配置并读回验证。JTAG 写入成功后单独检查串口与 STA，见[实测记录](docs/peripheral-execution-optimization-plan-20261213.md#87-c3-内置-usb-jtag-升级)。
- C3 的 `reset run` 可能仍停在 ROM 下载等待。先核对启动模式、固件计时和联网状态。只有确认仍在下载等待、BOOT 已释放且有重启授权，才尝试一次整芯片复位并复查。不能仅凭 CPU running 断定应用启动，不能因串口静默反复重烧。
- 烧录、分区调整或文件系统写入前，再核对 Flash/PSRAM、分区布局及活动 OTA 槽。只读 API/Web 巡检无需为此进入下载模式。
- 升级前备份并保留设备身份、网络、认证、MQTT、外设、协议、规则、屏幕布局及非 Web 文件。不得用公开样例、默认配置或另一台设备的备份覆盖现场配置。
- 区分完整固件与仅 Web 更新。仅 Web 更新须保留应用、启动/分区信息、NVS 和非 Web 文件；写入范围、产物摘要和读回校验必须可追溯。普通全量烧录不等于配置保留升级。
- 设备轮询保持适当间隔并处理超时和限流，不得用高并发重试、无效零值、反复重启或关闭用户功能掩盖异常。
- 电机、继电器等输出遵循资源仲裁、行程准入和故障保护。出现 `TRAVEL_REFERENCE_REQUIRED` 时检查参考位置和准入条件，不得取消保护或自动重试启动。
- `.device-config-backups/`、Flash 备份、认证 Cookie 和含凭据日志属于私有材料，不提交、不写入公开样例，也不在回复中输出敏感内容。

## 验收与交付

| 结论 | 所需证据与边界 |
| --- | --- |
| 本地通过 | 本次测试退出码、结果和输入版本，不代表设备通过 |
| 构建通过 | 对应环境实际编译及产物校验，不代表已写入设备 |
| 部署完成 | 当前目标、产物摘要、写入与读回校验；核实本次 `written=true`、`verified=true` 等字段 |
| 设备 API/Web 通过 | 当前设备的请求、资源和界面证据；按钮响应或寄存器读回不证明物理动作 |
| 实物通过 | 实际触摸、输出动作、测量或现场反馈 |
| 长期稳定通过 | 对应硬件和负载满足规定时长、采样、资源及业务门槛 |

- 未执行、缺少硬件、输入变化、观察中断或时长不足时，明确标记“待验证”及原因。
- 新一轮验证使用独立输出目录并保存输入摘要、日志和报告。断点续跑须核对原设备、版本和配置；保留历史失败，不得覆盖失败或把中断窗口改写为通过。
- 交付说明修改内容、验证结果、缺失证据及关键文件/报告路径；涉及既有计划时同步更新实施记录，不扩大完成范围。

## 按任务查阅

- 能力与构建：[README.md](README.md)、[生成的能力矩阵](docs/generated-build-capabilities.md)。
- 测试、部署和诊断：[scripts/README.md](scripts/README.md)。
- AI MCP 边界：[设备 AI MCP 工具与文档契约](docs/ai-mcp-tool-contract.md)。
- 硬件档案：[可组合硬件档案与实例绑定契约](docs/hardware-profile-contract.md)。
- 资源与稳定性：[资源与稳定性验收约束](docs/generic-resource-stability-contract.md)、[设备稳定性阈值](scripts/device-stability-thresholds.json)。
- 设备样例与备份边界：[docs/README.md](docs/README.md) 及目标板卡子目录。
- 系统改进：[项目审计与改进计划](docs/project-audit-and-improvement-plan-20261013.md)。
- 持续集成：[.github/workflows/ci.yml](.github/workflows/ci.yml)。
- 设备端文档本机路径见 [scripts/README.md](scripts/README.md#四仓协作与文档检查)，本机目录不存在时查阅[在线设备端文档](https://fastbee.cn/doc/device/)。
