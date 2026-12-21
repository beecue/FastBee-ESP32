# FastBee-ESP32 项目协作说明

本文件适用于仓库根目录及子目录；子目录的 `AGENTS.md` 可补充更具体的约定。用户当前任务的明确要求优先。本文件只保留协作规则和关键边界，具体设计以实现、测试及专项文档为准。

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

## 项目定位与目录

FastBee-ESP32 是面向 ESP32 系列的零代码 Web 物联网固件：通过外设配置初始化硬件，通过外设执行配置触发器、条件、动作和联动规则，支持 MQTT/MQTTS 与 Modbus RTU 主站。固件使用 C++、Arduino 和 PlatformIO；Node.js 仅用于 Web 构建及主机测试。芯片、Flash、PSRAM、分区和功能裁剪以 `platformio.ini` 及板卡配置为准。

跨仓改动前检查各仓库的分支、适用的 `AGENTS.md` 与 `git status --short`。本机路径、工具链与复验命令见 [三仓协作与文档检查](scripts/README.md#三仓协作与文档检查)，助手边界见 [设备 AI MCP 工具与文档契约](docs/ai-mcp-tool-contract.md)。

| 改动 | 维护位置 | 联动检查 |
| --- | --- | --- |
| 设备配置、受控 API、MCP 连接器和共享 JS | FastBee-ESP32 的固件与 `web-src/` | 工具参数、浏览器注入字段、Doc 副本及 Admin 注册表 |
| 设备手册、在线烧录、配网与在线助手 | FastBee-doc 的 `docs/` 与 `tools/` | 合并镜像和 manifest、共享 JS 摘要及跨仓契约，禁止手改 vendor 副本 |
| MCP 云服务与管理后台 | fastbee-admin 的 `springboot/fastbee-ai-mcp/` 与 `vue/` | 工具注册、自助与企业会话边界、草案及回读 |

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

## 修改原则

- 固件沿用现有 manager/service/driver 分层，同步检查头文件、调用方和错误路径。外设访问、资源仲裁及电机动作须通过既有服务，不得在 Web 路由或页面中绕过。
- 区分“已编译”“用户已启用”和“运行时可用”。新增能力须同步检查编译宏、运行时开关、依赖、资源预算、API 和 Web 展示。
- 可选且占用额外资源的功能应复用 `RuntimeFeatureManager`、`features.json` 和资源预算机制，默认关闭并保留用户已有选择，不另建平行开关。`aiAssistant` 已从运行时功能注册表移除；MCP 入口由编译能力提供，不得内置任何凭据，出厂 AI 配置只含非秘密默认值。
- 功能开关须控制实际资源生命周期：关闭后停止任务并安全释放可回收资源；需要重启或无法动态回收时明确说明。运行时关闭不等于减少 Flash 体积，裁剪通过编译配置完成。
- 修改配置结构、逻辑 ID 或协议字段须兼容旧配置；迁移失败不得静默重置用户配置。新增 API 或改变裁剪行为时检查 `scripts/device-api-test-matrix.json` 和契约测试。
- Web 只编辑 `web-src/`，再通过构建脚本生成发布资源。不得直接修改生成的 bundle、`.gz` 或 Service Worker 清单。`data/www/assets/logo.png` 与 `favicon.ico` 是受 Git 跟踪的源资产例外。
- 发布资源采用 gzip-only 和现有清单检查流程。界面文案使用 UTF-8 中文硬编码，并检查窄屏、加载、失败提示及离页异步回调。
- 遵循 `.editorconfig`、相邻代码风格和 `.clang-format`，不顺手格式化无关文件。底层库改动通过现有配置及 `patches/` 维护，不交付对 `.pio/` 或 `node_modules/` 的手工修改。

## 构建矩阵与稳定性

正式环境以 `platformio.ini`、`README.md` 和 [生成的能力矩阵](docs/generated-build-capabilities.md) 为准：

| 芯片 | 构建环境 |
| --- | --- |
| ESP32 | `esp32-F4R0`、`esp32-F8R0`、`esp32-F8R8` |
| ESP32-C3 | `esp32c3-F4R0` |
| ESP32-C6 | `esp32c6-F4R0`、`esp32c6-F8R0` |
| ESP32-S3 | `esp32s3-F8R0`、`esp32s3-F8R8`、`esp32s3-F16R0`、`esp32s3-F16R8` |

环境名中的 `F` 表示 Flash，`R` 表示 PSRAM，但实际容量、总线模式和初始化结果仍须实测。自定义板卡及 RGB 专用构建不得直接继承正式环境的结论；环境增删须同步本文和测试清单。

### 实现约束

- **内存准入**：分别评估内部 DRAM、最大连续块、任务栈和 PSRAM，PSRAM 不能替代内部 RAM 预留。新建、修改、导入和启动加载采用一致容量校验；超限须保留原有效配置及运行态，分配失败可恢复。
- **有界调度**：队列、缓存、历史、日志、连接和并发任务均须有容量、回收及超时规则。沿用任务池、总线仲裁和非阻塞调度；看门狗不得掩盖阻塞，计时须处理回绕和 NTP 校时。
- **降级与恢复**：功能生效须同时满足编译、启用、依赖、资源和初始化条件。临时降级保留用户启用意图并显示原因和恢复条件。断线恢复后验证连接和业务数据，不得擅自重放过期或结果不明的输出动作。
- **持久化与数据**：配置写入使用既有事务或原子替换，覆盖失败、断电和重启恢复。避免采样轮询写 Flash。缺失、过期或错误读数不得以零值伪装成功；HTTP 完整正文、SSE 心跳、指令入队和物理动作不可相互替代。

### 稳定性验证与发布准入

- 验证前固定设备身份、固件/Web 摘要、配置版本、功能和预期负载，覆盖无/有 PSRAM、资源受限及组合峰值。离线模拟通过不代表全部硬件通过。
- 正常负载长测与故障注入分开记录。跨芯片公共变更按影响范围覆盖正式矩阵；缺少硬件或证据时标记“待验证”，不以单台设备代表其他组合。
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
| 指定固件 | `npm run test:firmware -- esp32s3-F16R8`；不带环境则运行全部正式环境，不烧录 |
| Web 资源 | `node scripts/build-web-assets.js --env=esp32s3-F16R8` |
| 浏览器收集/离线回归 | `npm run test:e2e:collect`、`npm run test:e2e:offline`；不代表实机通过 |
| 默认完整构建 | `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-all.ps1`，含 static/native/build 和十个正式环境 |

表中环境仅为示例，应按改动选择目标。`test:e2e`、`test:e2e:device` 是设备测试入口，不能当作离线测试。逻辑和行为变更应补充覆盖原问题的测试，并检查 `scripts/validate-test-coverage.js` 的登记要求。

多步骤测试或部署失败后，修复问题并从失败步骤续跑；最终整体验证或根因不明时才全量重跑。发布前补跑 `./scripts/test-all.ps1 -Checks static,native,build,artifacts` 和 `npm run test:e2e:offline`，设备与实物验收仍须另行授权执行。

## 构建与共享资源

- 同一工作区的 PlatformIO、Host/Native、Web 构建，以及同一设备的串口和部署操作须串行。共享操作使用 `scripts/firmware-build-lock.ps1`；锁被占用时等待，不删锁或终止其他进程。
- `deploy.ps1`、`test-all.ps1` 和 Native/固件入口已接锁；直接运行 `npm test`、Web 构建等未包锁命令时，在外层获取同一把锁并检查退出码。
- `deploy.ps1` 已处理 PlatformIO penv 的 PATH 和 Python 环境。正式构建须固定源码、配置和测试输入并保留摘要；构建期间输入变化则产物证据失效。
- 只构建不烧录可用 `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/deploy.ps1 -Env esp32s3-F16R8 -BuildOnly`。不带 `-BuildOnly` 会写入设备；专用板卡不能使用通用构建替代。

## 发布与在线烧录同步

- `scripts/build-all-artifacts.ps1` 生成 `dist/firmware/all-latest/fastbee-<env>.bin` 合并固件，包含 bootloader、分区表、应用和从仓库根目录 `data/` 打包的 LittleFS。正式环境缺一不可，禁止只发布应用 bin。
- 出厂配置须为基本空的默认配置，不得包含现场备份、用户启用项、WiFi/MQTT/模型 Key、设备账号或配对码；不得用 `docs/` 示例或现场提取配置替代。
- 发布产物生成后，先按[路径说明](scripts/README.md#三仓协作与文档检查)核对目标并预演。非相邻检出须显式指定 `--fim-dir` 或设置 `FASTBEE_FIM_DIR`。正式同步必须执行 `node scripts/sync-fim-to-docs.js`，同步到 FastBee-doc 的 `docs/device/fim/`，再用 `node scripts/validate-fim-manifest.js --require` 复核。构建入口可使用 `-SyncFimDocs`；脚本参数及覆盖方式见 `scripts/README.md`。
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
- 设备端文档本机路径见 [scripts/README.md](scripts/README.md#三仓协作与文档检查)，本机目录不存在时查阅[在线设备端文档](https://fastbee.cn/doc/device/)。
