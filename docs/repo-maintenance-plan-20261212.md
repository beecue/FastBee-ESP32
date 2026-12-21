# FastBee-Arduino 仓库维护与三仓协作执行计划

2026-12-12 · 已按审核意见执行 · 主仓分支 `ai-assistant`

2026-12-17 追加了 [D2 历史构建归档与清理](#d2-历史构建归档与清理)。以下首轮结论按 12 月 12 日的执行范围保留。

本轮执行 A、B、C、D1、E。C2 采用保留兼容接口的方案，只补测试和文档，不改变固件行为。D2 仅保留清单，未执行清理。首轮测试误用了历史输出路径，受影响的证据和修复记录见第 6 节。本轮未提交、发布、同步写入、访问设备或调用模型。

## 1. 执行结果

| 批次 | 状态 | 关键结果 |
| --- | --- | --- |
| A | 已完成 | 修正中英文升级指引、三仓入口、审计路径和配置样例索引。对旧路径的示例测试也一并修正 |
| B | 已完成 | 源图标可正常加入 Git，生成文件和本地环境文件仍被忽略。单次 meta 仅运行一次保留清单契约 |
| C | 本地验证完成 | 复现本地模式 503 和云模式 409，保持兼容接口，未启用本地对话 |
| D | D1 预览与 D2 专项处理完成 | 12 月 12 日记录 11 个环境。12 月 17 日按授权处理独立历史缓存，保留专用工具链、工作树和设备备份 |
| E | 已完成 | Doc 和 Admin 各仅补充根 README。副本一致性检查见第 6 节 |

执行前重新检查相关仓库分支、目录级 AGENTS、暂存区和工作区。遇到同文件在途改动，先对照最新内容，已解决的问题跳过并记录。每批只保留本批差异。回退按执行前的文件内容逐块撤回本批修改，保留其他人的改动和暂存状态。

本计划与[原系统改进计划](project-audit-and-improvement-plan-20261013.md)并行，后者继续管理固件资源、屏幕与实物验收。在本计划记录各批结果，避免重复建账。

## 2. 三个仓库怎样配合

| 仓库 | 负责什么 | 改动时要同步核对什么 |
| --- | --- | --- |
| FastBee-Arduino | ESP32 固件、设备管理 Web、出厂配置、受控 API、浏览器 MCP 连接器、合并固件和共享 JS 上游 | [构建目标](../platformio.ini)、[能力矩阵](generated-build-capabilities.md)、[设备 AI 契约](ai-mcp-tool-contract.md)、[导入包契约](product-bundle-export.md) |
| FastBee-doc | VitePress 设备手册、在线烧录、串口配网、引导向导和在线硬件助手 | `docs/device/`、`docs/device/fim/`、`docs/.vitepress/theme/components/`、`tools/device-ai-upstream.json`。遵守根及 docs、tools 的分层规则 |
| fastbee-admin | Spring Boot 内的 `springboot/fastbee-ai-mcp` 提供工具注册、配对、会话、草案和操作管理，`vue/src/views/mcp` 是管理界面，文档处理由独立 worker 承担 | `FastBeeToolRegistry.java`、自助会话与草案测试、管理端页面。区分自助助手与后台管理权限 |

- **设备本地运行**从 [main.cpp](../src/main.cpp) 进入 [FastBeeFramework](../src/core/FastBeeFramework.cpp)，由运行时功能、外设、规则和协议管理器控制资源和执行。Web 源码在 `web-src/`，发布资源生成到 `data/www/`。普通设备配置不要求部署另外两个仓库。
- **在线烧录**由 Arduino 生成十个正式环境的合并镜像，发布时经 [同步脚本](../scripts/sync-fim-to-docs.js) 写到 Doc 的 `docs/device/fim/`，由烧录组件消费。Doc 仍有独立构建与部署步骤。镜像与 manifest 是交付物。
- **在线助手**使用 Doc 的 DeviceAssistant 页面和 Admin 的服务。设备管理页的连接器桥接受控设备 API。改工具参数时，对照 Admin 注册表、Arduino 浏览器参数注入规则、Doc 共享副本和测试夹具。写入确认、回读和实物反馈分开记录。
- **共享代码**以 Arduino 的 `web-src/modules/ai/` 下 `ai-mcp-tools.js`、`ai-mcp-documents.js`、`product-bundle-export.js` 为上游。Doc 经 `tools/sync-device-ai-tools.mjs` 同步并钉扎摘要，禁止手改 vendor 副本。类型声明单独核对。无需把三仓合并或新增一套同步机制。

## 3. 原计划与执行勾选

下列问题描述及行号以执行前工作区为准。第 6 节记录实际改动、验证结果和限制。

### A · 先把文档中的操作风险和过期入口改准

- [x] **A1 升级说明。** [中文 README](../README.md) 第 77–79 行和 [英文 README](../README.en.md) 第 68 行附近先讲备份和布局核对，再列写入命令。当前 [8MB 分区表](../partitions/8MB.csv) 相对 HEAD 将 app1 从 `0x390000` 移至 `0x3B0000`，LittleFS 从 `0x710000` 移至 `0x750000`，960 KiB 缩至 704 KiB。Doc 的 `docs/device/v2/dev/partition-layout.md` 已提示旧版迁移风险。中英文均须说明 4MB、8MB 旧布局不能靠 OTA 或 `-SkipFs` 迁移。先核对实际分区、活动槽、同机备份和恢复容量。把 `-BuildOnly` 示例放在写设备示例之前。这里不变更分区、脚本写入逻辑或现场配置。
- [x] **A2 修正路径。** [scripts/README.md](../scripts/README.md) 第 11–17 行和 [审计脚本](../scripts/audit-device-docs.mjs) 的 Usage 仍指向不存在的 `FastBee-doc/src/device`。改用 `docs/device`，提供可直接执行的单行 PowerShell 示例，去掉反斜杠续行。分开说明不带审核单的静态扫描和带 `--review-dir` 的逐页审核。后者要求已有完整的审核记录。
- [x] **A3 补协作入口。** 在 [AGENTS.md](../AGENTS.md) 项目定位处增加三仓变更对照表，把路径和命令示例集中在 scripts/README。当前默认 `../FastBee-doc` 在本机不存在，环境变量也未预设。明确 FIM 的 `--fim-dir` 或 `FASTBEE_FIM_DIR`，发布脚本的 `-SyncFimDocs` 可用后者。跨仓测试显式指定两个仓库根目录。保留构建锁、设备授权、备份、资源准入、一次性确认和验收边界，避免复制长篇协议。正式环境增删仍同步 AGENTS 与测试清单。
- [x] **A4 统一中英文和索引。** [配置索引](README.md) 及 [文档契约测试](../test/unit/test_documentation_contract.py) 有六个样例入口。改中文第 244 行、英文第 124 行关于五个样例的描述，保留独立的五设备测试台示例。英文补 `npm run test:e2e:offline`，两版补浏览器依赖和共享构建锁指引。合并中文“支持的构建环境”和“预定义环境”重复说明，两版保留十个环境名称。给 docs/README 补设备 AI 契约与本计划链接，复核根目录文件索引。

**验收**　运行 UTF-8、本地链接、构建矩阵和文档契约检查，按第 5 节复跑路径示例。检查中英文都有旧分区警告、只构建入口、六个样例和离线测试边界。不得为核对示例实际烧录。

### B · 修正忽略规则和重复执行

- [x] **B1 修正源资产例外。** [忽略规则](../.gitignore) 修改前忽略了整个父目录，后续取反无效。`git ls-files -ci --exclude-standard` 仅命中两个源资产。已跟踪文件的改动仍会被 Git 记录，但重新添加时会被忽略。已替换该段并更新过期的分级说明。

```gitignore
/data/www/*
!/data/www/assets/
/data/www/assets/*
!/data/www/assets/logo.png
!/data/www/assets/favicon.ico
```

- [x] **B2 补保护和测试。** 参考 Doc，忽略 `.env` 与 `.env.*`，保留 `.env.example`、`.env.sample`、`.env.template`，先确认无受跟踪文件被误伤。删除已被 `/tmp/` 覆盖的 `tmp/test-results/` 前先检查嵌套路径是否还依赖它。保留 [项目卫生门禁](../scripts/validate-project-hygiene.js) 要求的精确规则。复用 [已有 Git 行为测试](../scripts/test-project-hygiene-credentials.js)，用虚拟路径验证忽略结果，无须创建真实环境文件。
- [x] **B3 去掉重复测试调用。** [package.json](../package.json) 的 `test:meta` 先运行凭据测试，再显式运行 [保留清单测试](../scripts/test-repository-retention.js)。前者末尾又直接加载后者。建议保留显式命令，移除末尾间接调用，先核对单独运行凭据测试的调用方。保留静态门禁中独立的项目卫生检查，避免减少覆盖。

**验收**　用 `git check-ignore -q --no-index` 逐项验证。两个图标、环境模板和 Web 源文件应返回 1，生成的 .gz、未列出的 assets 文件、临时产物、备份和本地环境文件应返回 0，其他退出码视为错误。`git ls-files -ci --exclude-standard` 应为空。持锁串行运行项目卫生检查、`npm run test:meta` 和 `npm test`，确认一次 meta 中保留清单契约只执行一次。检查覆盖登记与最终 diff。

### C · 单项复现本地 AI 状态不一致

**主机已复现，实机待验证。** [注册表测试](../test/unit/test_ai_web_contract.py) 明确要求移除 `aiAssistant`。[运行时管理器](../src/core/RuntimeFeatureManager.cpp) 对未知键返回 false，但 [syncAiFeature](../src/core/FastBeeFramework.cpp) 仍查该键。[生命周期函数](../src/core/AiFeatureLifecycle.cpp) 在未启用且实例为空时不启动 worker。[路由](../src/network/handlers/AiRouteHandler.cpp) 也用旧键报告状态，缺少 manager 时返回 `503 AI_NOT_ACTIVE`。本轮已修正设备 AI 契约原先对本地对话可用性的承诺。当前仅 `esp32s3-F16R8` 编入本地对话，十个环境的 MCP 页签另按 `mcpConfigBridge` 判断。

- [x] **C1 先写回归。** 用主机替身覆盖本地模式配置有效、云模式、未配置、资源不足和模式切换，检查实际启动决策、状态返回与 job 结果。云模式保留 `409 AI_CLOUD_ASSISTANT_SELECTED`，不启动本地 worker。不要访问真实模型或设备。
- [x] **C2 审核产品选择。** 若继续支持本地对话，按现有配置意图和预算控制单 worker 的启动、停止与恢复，保留默认关闭和失败可恢复。若仅保留兼容接口，明确返回语义并同步契约和文案。两种选择都不恢复旧开关或把 MCP 绑定到它。C1 结论确认前不改固件行为。
- [x] **C3 本地验收。** 先跑定向回归、主机与 Native，再覆盖 F16R8 和裁剪目标，公共代码变更按影响补正式矩阵、离线 UI 与三仓契约。旧配置读取和模式切换通过主机测试。实机资源、恢复和物理结果待验证。

### D · 文件保留与空间盘点

**已跟踪内容没有直接删除候选。** Git 索引共 2,083 项，扣除工作区已删除的 `data/config/ai.json` 后，对 2,082 个在盘文件按原始字节做 SHA-256 分组。7 组相同内容按每组保留一份计算仅多 19,036 字节。未跟踪的新文件未纳入此统计。旧 AI 文件删除属于在途配置迁移，保留兼容读取和测试，本计划不处理其 Git 状态。

| 相同内容 | 组数 | 处置依据 |
| --- | ---: | --- |
| `.dummy/arduino-lib-builder-*` | 1 | 三个空文件被同目录 CMakeLists 显式列为不同语言的构建输入，保留 |
| 出厂配置与 `test/fixtures/factory-config/` | 3 | features、periph_exec、peripherals 是独立测试输入，保留 |
| 两套板卡样例的 rule_scripts.json | 1 | 各自配置包须完整，保留 |
| BoardProfile.cpp 与历史 .inc | 1 | [布局回归](../test/unit/test_board_profile_layout.py) 固定历史源码摘要，保留 |
| 两个驱动 mock 的 freertos/semphr.h | 1 | 独立模拟环境，共享只节省 921 字节，暂缓 |

**本地占用不等于可释放容量。** 下表为普通文件逻辑大小近似值，跳过链接、Git 元数据、私有备份目录及无法访问项，不统计物理去重。只检查 Arduino 主工作区。快照对比限于 `src/`、`include/`、`web-src/` 相对路径和内容，差异可能包含历史版本。

| 目录 | 约 MiB | 决策 |
| --- | ---: | --- |
| `.pio/build/` | 3,761 | 首选盘点对象。十个正式目标和 native 均存在，按环境核实无人使用、证据已留存和可重建后再单独审批 |
| `tmp/` | 828 | 仅列出能确认归属、已结束且可再生的任务子目录，跳过未知和仍在使用的文件 |
| `fastbee-ai-assistant/` | 9,979 | 保留。595 个源码路径中有 1 个当前主目录不存在，236 个同路径内容不同，且含历史产物 |
| `fastbee-ai-baseline/`、`fastbee-mcp-integration/` | 179、79 | 均是已注册 worktree，分别有 1、38 条状态记录，不动 |
| `fastbee-screen-build/`、`fastbee-screen-core/`、`fastbee-u8g2-fallback/` | 1,125、5,914、1,270 | 专用构建、冻结 SDK 和回退材料。回退目录有 8 个当前主目录不存在的源码路径，保留 |
| `artifacts/`、`dist/` | 39,456、4,175 | 证据、专用构建输入、历史交付物。按清单和版本管理，排除通用清理 |

- [x] **D1 只生成预览。** 在独立的 `tmp/` 子目录记录候选相对路径、所有者、用途、环境、占用、重建命令和保留理由。跳过所有 worktree、链接、备份、证据、专用工具链和未知目录。候选为空也可验收。
- [x] **D2 已按追加授权执行历史缓存专项处理。** 若以后要移除受跟踪文件，依照[保留清单](repository-retention-manifest.json)确认负责人、替代命令、消费者迁移、主机与打包回归，并隔离观察一个发布周期。共享构建操作持仓库锁，禁止按 `fastbee-*` 或忽略列表整批删除。

#### D2 历史构建归档与清理

2026-12-17，主仓 R19 正在构建，当前维护仅使用 [存储维护脚本](../scripts/README.md#历史构建归档与清理) 的 `-HistoryOnly -Apply` 模式。已复核旧工作区入口失效及历史任务归属，未操作正在使用的构建目录。执行报告为本机 `artifacts/storage-maintenance/20261217T1127315153964Z.json`。

- R4 九环境中 7,859 个清单匹配的编译缓存共 1,950,005,320 B，归档为九份 ZIP 共 568,207,724 B。第二次独立逐条读回校验 SHA-256 全部一致。保留清单、八份 ELF、九份 map 和现有固件。
- 清理 R6 的 57 个 SCons 索引、两项 C6 的 1,025 个索引及散列缓存。两份旧符号文件经 NTFS 压缩后摘要一致。未移除发布镜像、验收或失败记录。
- 隔离仓库回归覆盖预览、二次执行、原件变更、链接和 Git 保护。完整只读复查返回 0 项候选，保留六个未满足条件的暂存目录。脚本按规则处理后续增量，已生成的 ZIP 不自动过期。

### E · 可选的跨仓维护改进

- [x] **Doc** 在根 README 增加设备助手和烧录维护入口，链接现有分层说明。检查十个正式 bin 的 Git 例外与 manifest 集合一致，保留 `deploy/file-mtimes.json` 和 vendor 源码。若改动涉及主题或工具，按 Doc 规则使用 Node ≥22.12 和 pnpm 复验。
- [x] **Admin** 在 README 增加自助助手、企业配对和管理后台的职责对照，指向工具注册表与现有测试。当前 `springboot/fastbee-ai-document-worker/app/facts.py` 与 `docker/java/ai-doc-worker/app/facts.py` 摘要相同，后者用于部署。查现有同步检查，缺失时再考虑补一致性测试。不删除部署副本。仅改文档时验证链接和命令来源。

## 4. 执行前核查基线

| 仓库 | 分支与 HEAD | 起始状态，按 Git 短状态行计 |
| --- | --- | --- |
| FastBee-Arduino | `ai-assistant` · `5c588f03` | 168 修改、1 删除、10 未跟踪 |
| FastBee-doc | `vitepress` · `748dbcc4` | 53 条，含 19 条暂存后又修改 |
| fastbee-admin | `mcp` · `a505522` | 32 修改 |

工作区输入 SHA-256 前 12 位供复核。Arduino 的 AGENTS、.gitignore、中文和英文 README 分别为 `925e56f65d06`、`8b220185579e`、`09f9db100a26`、`5918bc8cc4f5`。8MB.csv 为 `c455868be5ad`。Doc 的 device-ai-upstream.json 和 FIM manifest 分别为 `10c1a37803ea`、`d485b8fa0e43`。Admin 的 FastBeeToolRegistry.java 为 `7568fc3e614a`。

| 计划制定时的只读核查 | 结果与边界 |
| --- | --- |
| `node scripts/audit-repository-retention.js` | 退出 0。10 张图片，未引用 0、重复组 0、警告 0。该门禁不判定所有源码是否可删 |
| 设备手册静态扫描 | 退出 0。184 个文件、198 个 JSON 块、720 个本地链接。未传人工审核单，逐页审核数 0 |
| 合并镜像预演与 FIM 校验 | 均退出 0。十个环境、0 个孤立 bin。额外逐文件比较 all-latest 与 Doc 的 SHA-256，10/10 相同。不能证明现有镜像由当前工作区构建 |
| Doc 共享脚本与跨仓测试 | Node 24.24.0，均退出 0。三份上游、清单和副本摘要相同。显式指定 Arduino、Admin 路径，15 项通过、0 跳过 |
| 制定计划时尚未执行 | 完整主机与 Native 回归、固件构建、Doc 站点构建、Admin 服务联调、部署、烧录、设备与长稳测试均为 `NOT_RUN` |

## 5. 复验入口

以下为本机 PowerShell 示例。先确认仓库路径与 Node 版本。Arduino 使用 Node 20+，Doc 使用 Node ≥22.12。检查各命令退出码，任何非零立即停止该批，保留失败记录。共享构建和主机测试按 [AGENTS.md](../AGENTS.md) 持同一把锁串行执行。

```powershell
# 在 FastBee-Arduino 根目录运行，以下仅检查现有内容
$docRoot = 'D:\project\gitlab\FastBee-doc'
$fim = Join-Path $docRoot 'docs\device\fim'
node scripts/audit-device-docs.mjs --docs-root (Join-Path $docRoot 'docs\device')
node scripts/sync-fim-to-docs.js "--fim-dir=$fim" --dry-run
node scripts/validate-fim-manifest.js "--fim-dir=$fim" --require
```

```powershell
# 在 FastBee-doc 根目录的新会话运行，仅检查，不同步
$env:FASTBEE_ARDUINO_REPO = 'D:\project\gitee\FastBee-Arduino'
$env:FASTBEE_ADMIN_REPO = 'D:\project\gitlab\fastbee-admin'
node tools/sync-device-ai-tools.mjs --check
node --test tools/device-ai-cross-repo-contract.test.mjs
```

每批执行后在对应勾选项下补日期、变更路径、输入摘要、命令、退出码、证据目录和未验收项。出现输入变化时重新取样。只记录已验证的范围。

## 6. 2026-12-12 执行记录

本机证据目录为 `tmp/repo-maintenance-20261212-422757/`，已被 Git 忽略。`before.json` 和 `after.json` 记录关键文件工作区摘要，`results.txt` 保存分步退出码。以下结论仅适用于本轮输入。三个分支和 HEAD 与第 4 节一致。

### A、B · 文档与 Git 规则

- 修改 AGENTS、中英文 README、docs 和 scripts 的索引、审计命令帮助及对应测试。按 `docs/device` 静态扫描 184 份文档、198 个 JSON 块、720 个本地链接，退出 0。未进行逐页人工审核。v2 样例测试初次失败，原因是既有审核单含 64 个样例及 1 份屏幕指南。改为精确核对这 65 条路径和数量，三项测试通过。未改历史审核单。见 `device-docs.json`、`examples.log`、`examples2.log` 和 `docs.log`。
- 先增加 Git 行为测试，原规则在 `.env` 用例退出 1。修正后退出 0，`git ls-files -ci --exclude-standard` 为空。项目卫生门禁和 `npm run test:meta` 均退出 0，后者仅一次打印保留清单契约成功。见 `red.log`、`ignore.log`、`hygiene.log`、`meta.log`。

### C · 本地对话兼容性

[主机测试](../test/unit/test_ai_compatibility.py)与 [C++ 替身](../test/unit/cpp/ai_compatibility_harness.cpp) 编译生产代码的注册表查询、启动决策、配置响应和请求校验后的 job 准入片段。模拟配置读取、已通过校验的请求、任务分配与响应，未接入实际 HTTP、模型或外设。定向测试退出 0，见 `ai.log`。

| 输入 | 实际启动次数 | job 准入 |
| --- | ---: | --- |
| 未填写模型 Key、已配置本地模式 | 0 | `503 AI_NOT_ACTIVE` |
| 切到云模式 | 0 | `409 AI_CLOUD_ASSISTANT_SELECTED` |
| 切回本地、模拟分配不可用及恢复 | 0 | `503 AI_NOT_ACTIVE` |

本地编译标志和 MCP 桥为 true，本地 enabled、active 均为 false。旧功能键查询已阻止启动，因此资源不足场景没有进入分配路径，不能据此判定资源回收、重试或物理设备通过。用户选择保留当前行为，已对齐中英文 README 和 [AI 契约](ai-mcp-tool-contract.md)。没有修改 `src/`、`include/` 或出厂配置。

### D、E · 空间与跨仓协作

- `space-preview.json` 记录构建前十个固件目标和 native 共 3,943,452,872 字节的缓存，每项均为保留。构建后目录大小会变化。未将归属不明的 tmp 子目录列为候选。
- 两个关联仓库各自仅修订根 README。Doc 的正式目标、Git 例外、跟踪镜像、磁盘镜像和 manifest 集合一致，十个合并镜像与现有发布目录逐个 SHA-256 相符。FIM 预演、强制校验均退出 0，无孤立 bin。上游三个共享 JS 与清单和副本一致。Admin 的 worker 源目录与 Docker 部署目录九个 Python 文件逐一相符，采用本次只读核验，未新增部署依赖。见 `cross-check.json`、`fim-dry.log`、`fim.log`。

### 测试中发现的问题与复验

1. **历史输出被覆盖。** 首轮 `npm test` 的嵌套 Playwright 运行复用了 `artifacts/test-results/offline-ui/`，旧的 `.last-run.json` 和设备 MCP 截图目录已被替换。三仓未找到可核实的旧截图副本。共享的 `ui/` 和 `com15-regression/` 也被写入，其原有内容未做快照，无法确认覆盖范围。本轮新图仅代表本次结果。
2. **输出隔离。** [共享证据路径](../test/browser/evidence-paths.ts) 和三个离线配置已优先使用本次指定路径、Web 包装器新建目录或独立运行目录。更新了 [运行器测试](../test/unit/test_browser_runner_safety_contract.py)。两个连续的默认运行各通过 2 项，第二轮结束后第一轮 10 个文件的 SHA-256 全部不变。嵌套路径另通过 2 项。见 `repeat-check.log`。如指定 `FASTBEE_TEST_ARTIFACT_ROOT`，每轮应使用新的绝对路径。
3. **首轮主机失败。** `npm test` 的 22 个静态检查和契约阶段通过，单元阶段 4,900 项中有 3 项失败、354 项错误和 249 项跳过，整体退出 1。Windows 的 `Path` 经复制后与新建的 `PATH` 冲突，子进程丢失 Node.js 和 PowerShell。已在[单元运行器](../scripts/run-unit-tests.js)复用原有路径键，并将[会话契约测试](../test/unit/test_ai_mcp_connector.py)改为同时检查共享判断函数、自助与显式许可条件和离页停止。未修改连接器行为。保留 `host.log`、`path-fixed.log`。后续从单元阶段续跑，受影响的浏览器入口独立重验，未将首轮改写为通过。

| 复验 | 本次结果 | 证据 |
| --- | --- | --- |
| `npm run test:unit` | 退出 0，4,943 项，4,941 通过，2 跳过 | `host-unit-retry.log` |
| `npm run test:native` | 退出 0，2,519 项通过 | `native.log` |
| `npm run test:firmware -- esp32s3-F16R8 esp32c3-F4R0` | 退出 0，两个环境的应用和 LittleFS 构建、产物校验通过 | `firmware.log`、`build-digests.json` |
| 离线浏览器、设备控制、Web 配置 | 均退出 0，分别通过 350、84、121 项，各组有重合 | `offline-isolated.log`、`isolated-device-control.log`、`web-config-recheck/configuration.log` |
| 运行器、覆盖登记、三仓契约 | 退出 0，运行器 14 项、覆盖登记、Doc 共享副本检查和跨仓 15 项通过 | `runner-contract.log`、`coverage.log`、`vendor.log`、`cross.log` |

两项跳过分别因 Windows 没有创建文件符号链接的权限，以及未提供专用 RGB 验收二进制。未修改公共固件逻辑，其他八个正式目标未重新编译。Doc 站点构建、Admin 服务联调、实机、长稳及上线均为 `NOT_RUN`。三仓均保留既有未提交修改，执行期间新增的独立 ESP-IDF 计划及其索引不属于本任务。
