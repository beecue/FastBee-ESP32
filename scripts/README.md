# scripts 目录说明

`scripts` 目录放置项目构建、部署、Web 资源处理、设备冒烟测试和维护诊断脚本。日常开发优先使用下面的统一入口，单用途脚本只在定位问题时使用。

> **跨平台提示**：以下 PowerShell 脚本支持 Windows / Linux / macOS，后两者需安装 [PowerShell Core](https://learn.microsoft.com/powershell/scripting/install/installing-powershell) 并使用 `pwsh` 替代 `powershell`。

<a id="三仓协作与文档检查"></a>

## 四仓协作与文档检查

设备文档全量审计用 `FASTBEE_DOC_ROOT` 指定文档目录。复验时可用 `FASTBEE_DOC_REVIEW_DIR` 指向本次独立的 `*-review.json` 评审记录目录。未指定时仍读取 `artifacts/device-doc-audit-20261011`。保留旧记录，在新目录重新核实失效的来源，所有文档仍须逐一匹配评审记录并通过源码、JSON 与链接检查。

固件仓库为 [fastbee-esp32](https://gitee.com/beecue/fastbee-esp32)，本机检出目录为 `D:\project\gitee\fastbee-esp32`。跨仓检查沿用 `FASTBEE_ARDUINO_REPO`，从固件根目录获取实际路径。请在新路径重新生成 PlatformIO 的 VS Code 配置和依赖本机绝对路径的 IDF Python 环境。既有构建收据和历史日志记录的是生成时的路径。

下列 PowerShell 示例从 FastBee-ESP32 根目录执行，路径按本机检出位置调整。按[四仓多会话协调](../AGENTS.md#四仓多会话协调)核对涉及仓库的分支、工作区、协作说明与批次登记。Arduino 用 Node.js 20+，FastBee-doc 用 Node.js ≥22.12 和 pnpm。主机测试与构建按 [共享锁约定](../AGENTS.md#构建与共享资源)串行执行。逐条检查退出码，失败时停止。

```powershell
$docRepo = 'D:\project\gitlab\FastBee-doc'
$env:FASTBEE_ARDUINO_REPO = (Get-Location).Path
$env:FASTBEE_ADMIN_REPO = 'D:\project\gitlab\fastbee-admin'
$env:FASTBEE_EDGE_REPO = 'D:\project\gitee\fastbee-edge'
$env:FASTBEE_FIM_DIR = Join-Path $docRepo 'docs\device\fim'
```

**设备手册。** 静态扫描覆盖 UTF-8、代码围栏、完整 JSON 和本地链接。未传审核单时 `reviewed=0`。逐页审核另需指定已有的审核目录，其中的 `*-review.json` 必须完整覆盖所选文档根目录，每条包含 `path`、`sources`、`findings`、`changed`，源码路径须在固件仓库中存在。审核范围仅为 v2 时选择 `docs\device\v2`。报告保存输入 SHA-256，实机验证保持 `not-performed`。

```powershell
node scripts/audit-device-docs.mjs --docs-root (Join-Path $docRepo 'docs\device')
# 逐页审核示例，先将两个占位路径换成本次审核单目录和新的报告路径
node scripts/audit-device-docs.mjs --docs-root (Join-Path $docRepo 'docs\device\v2') --review-dir '<review-dir>' --output '<new-report.json>'
```

**在线烧录。** 默认位置为相邻检出的 `../FastBee-doc/docs/device/fim`。非相邻检出使用上面的会话环境变量，或为两个 Node 命令分别传 `--fim-dir=<绝对路径>`。发布入口 `build-all-artifacts.ps1 -SyncFimDocs` 继承该变量。先预演并校验现有目标。正式发布时复核要移除的孤立 bin，再去掉 `--dry-run` 执行同步并再次校验。Doc 的构建和部署独立进行。

```powershell
node scripts/sync-fim-to-docs.js --dry-run
node scripts/validate-fim-manifest.js --require
```

**在线助手。** 共享脚本以 Arduino 的 `web-src/modules/ai/` 为上游。Doc 的 `--check` 校验站内副本与摘要，联测时显式指定 ESP32 与 Admin 根目录。网关方案另需 Edge 检出。需要更新副本时按 Doc 的 `tools/AGENTS.md` 操作。

```powershell
Push-Location $docRepo
try {
    $env:FASTBEE_REQUIRE_CROSS_REPO = '1'
    node tools/sync-device-ai-tools.mjs --source="$env:FASTBEE_ARDUINO_REPO" --check
    if ($LASTEXITCODE -ne 0) { throw 'Device AI vendor check failed' }
    node --test tools/device-ai-sync.test.mjs tools/device-ai-cross-repo-contract.test.mjs tools/device-ai-screen.test.mjs
    if ($LASTEXITCODE -ne 0) { throw 'Device AI contract failed' }
} finally { Pop-Location }
```

**跨产品方案。** 在 ESP32 根目录使用上方变量及同一共享锁。以下用例读取可信本地检出和脱敏样例，仅验证离线契约和模拟交互。Edge 与 Admin 的服务端验收另见 Edge 的 `docs/release-checks.md`「USB 和设备方案」。

```powershell
node --test test/unit/test_device_scheme.mjs test/browser/device-scheme-review.mjs
if ($LASTEXITCODE) { throw 'ESP32 scheme checks failed' }
Push-Location -LiteralPath $docRepo -ErrorAction Stop
try {
    $env:FASTBEE_REQUIRE_CROSS_REPO = '1'
    node --test tools/device-scheme-paired.test.mjs tools/edge-onboarding.test.mjs
    if ($LASTEXITCODE) { throw 'Doc scheme checks failed' }
} finally { Pop-Location }
Push-Location -LiteralPath $env:FASTBEE_EDGE_REPO -ErrorAction Stop
try {
    node test/integration/device_scheme_interop.mjs "$docRepo" "$env:FASTBEE_ADMIN_REPO" "$env:FASTBEE_ARDUINO_REPO"
    if ($LASTEXITCODE) { throw 'Device scheme interop failed' }
} finally { Pop-Location }
```

## 推荐入口

| 脚本 | 用途 | 常用命令 |
|------|------|----------|
| `doctor.ps1` | 检查 PlatformIO、Node、Git、串口和 native 工具链，部署或测试前优先运行 | `powershell -ExecutionPolicy Bypass -File scripts\doctor.ps1 -Port <serial-port>` |
| `npm test` | 日常主机回归入口；运行静态门禁、Node/Python 单元测试、配置/UI/内存契约，与 CI 使用同一套清单 | `npm test` |
| `test-all.ps1` | 默认运行主机回归、Native 测试与两个代表环境的 ESP-IDF 构建，逐环境校验同源 PIO 基线、LittleFS 和完整合并镜像 | `powershell -ExecutionPolicy Bypass -File scripts\test-all.ps1` |
| `deploy.ps1` | 默认使用 ESP-IDF，先用 `-BuildOnly` 核验目标和产物 | `powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env <env> -BuildOnly` |
| `build-all-artifacts.ps1` | 为所有版本生成发布固件包和 `manifest.json`；加 `-SyncFimDocs` 在产物校验后自动把合并镜像同步到 FastBee-doc 的 fim 目录（供在线烧录页使用） | `powershell -ExecutionPolicy Bypass -File scripts\build-all-artifacts.ps1 -CleanOutput` |
| `sync-fim-to-docs.js` | 把 `dist\firmware\all-latest` 的合并发布镜像同步到 FastBee-doc `docs\device\fim`：校验 size/sha256、重写 flasher `manifest.json`、清理孤儿 `.bin`、强制 WP-95 复验；只写 fim 目录内 `*.bin`/`manifest.json`，提交与 docs 构建部署仍在 FastBee-doc 手动执行 | `node scripts/sync-fim-to-docs.js [--source=<dir>] [--fim-dir=<dir>] [--dry-run]` |
| `flash-release.ps1` | 直接烧录 `dist\firmware\all-latest` 中的合并发布镜像，适合量产和现场恢复 | `powershell -ExecutionPolicy Bypass -File scripts\flash-release.ps1 -Env <env> -Port <serial-port>` |
| `smoke-test-device.ps1` | 对已上线设备执行一轮 API 冒烟测试；运行期功能被用户 features.json 关闭导致的确定性 503（"disabled by runtime feature config"）默认分类为 SKIPPED(feature-gated) 不计失败，`-RequireEnabledFeatures` 恢复旧的严格判定 | `powershell -ExecutionPolicy Bypass -File scripts\smoke-test-device.ps1 -BaseUrl http://<device-ip> -Profile unified -RequireNetworkConnected` |
| `device-web-smoke.ps1` | 按间隔检查发布清单中的全部 Web 资源并输出 CSV，可选强制清单与延迟门槛 | `powershell -ExecutionPolicy Bypass -File scripts\device-web-smoke.ps1 -BaseUrl http://<device-ip> -RequireManifest -Rounds 2 -DelayMs 1000 -TimeoutSec 15 -MaxElapsedMs 5000` |
| `test-screen-panel-device.mjs` | 实物设备的面板/历史/远程资源能力、鉴权与 API 契约检查；可选保存相同布局验证持久化和版本冲突，不派发外设动作 | `node scripts/test-screen-panel-device.mjs --url=http://<device-ip> --report=artifacts/panel-device.json` |
| `test-screen-panel-browser-device.mjs` | 实机浏览器导航、配置草稿和桌面/手机截图检查；默认只读。显式 `--exercise-switch` 仅在未绑定显示外设时临时启用面板，最终恢复原开关，不保存布局或执行控制 | `node scripts/test-screen-panel-browser-device.mjs --url=http://<device-ip> --output=artifacts/panel-browser` |
| `soak-test-device.ps1` | 对已上线设备循环执行 API 稳定性测试并输出 CSV | `powershell -ExecutionPolicy Bypass -File scripts\soak-test-device.ps1 -BaseUrl http://<device-ip> -Profile unified -Rounds 100` |
| `run-device-fleet-tests.ps1` | 对多台设备执行 STA/mDNS/API/资源汇总；支持 JSON 编队配置 | `powershell -ExecutionPolicy Bypass -File scripts\run-device-fleet-tests.ps1 -DeviceConfig <local-fleet-config.json> -BrowserTests:$false` |
| `long-term-device-monitor.ps1` | 严格只读的串口、STA HTTP GET、重启和覆盖缺口长期监测；支持 live fleet、逐设备 P95/P99、curl 18/28/HTTP 503、连续失败/恢复及断点续跑 | 见下方 24/72 小时严格只读命令 |
| `fleet-stability-monitor.mjs` | Playwright 登录、全部可见菜单、资源请求、内存趋势和响应时间长期验收；支持部署后 live fleet JSON。它会登录和注销，因此不属于零 POST 的严格只读监控 | 见下方 8 小时 Web 功能验收命令 |
| `e2e-ota-test.js` | OTA 升级端到端测试：状态查询/URL 校验/begin-cancel 会话；追加 `--firmware fw.bin` 执行完整升级与重启恢复验证 | `node scripts/e2e-ota-test.js --url http://<device-sta-ip> --user admin --pass 123456 --allow-begin` |

npm 脚本入口以 `package.json` 的 `scripts` 字段为准；`scripts/` 下每个 `test-*`/`validate-*` 的 `.js`/`.cjs`/`.mjs` 脚本必须按 `validate-test-coverage.js` 的登记要求被 npm 脚本（含 `test`/`test:host`/`test:static`/`test:contracts` 链或手动设备入口）、`test/unit` 主机包装器或已注册脚本引用，零引用脚本会被门禁判为孤儿。设备类 `test-*.py` 脚本不进 npm 链，须在门禁的显式豁免名单中登记并保持对应主机包装器引用。本文只列常用命令，新增或下线入口时同时更新两处。

`deploy.ps1` 默认会清理继承的 `PLATFORMIO_DATA_DIR`，避免上传旧的 LittleFS staging；只有需要指定外部 PlatformIO 数据目录时才传入 `-DataDir <path>`。

`deploy.ps1` 优先从 `PLATFORMIO_CORE_DIR` 查找 penv，未设置时使用 `~/.platformio`。Windows 将 `penv/Scripts`、Linux 和 macOS 将 `penv/bin` 放在 PATH 最前，并清除 `PYTHONHOME` 和 `PYTHONPATH`，避免旧版 MinGW 或 Git 自带的 Python 运行时干扰 PIO。派生入口经嵌套调用同样生效。

保配置升级须先独占目标串口，核实芯片、MAC、Flash、PSRAM、分区及活动槽，用 `read-device-flash-safe.py` 备份同机完整 Flash 并校验。调用 `deploy.ps1` 时同时提供 `-Env`、`-Port`、`-FieldBackup`、`-ExpectedBackupSha256`、`-ExpectedMacSha256`（按六个原始字节计算）和 `-ExpectedPsramMiB`（实测容量）。可加 `-UseExistingBuild` 复核并使用最新同源构建。回退至同源 PIO 参考应用时保留上述参数，加 `-Framework pio`。单独切换框架不会还原历史应用及配置。

建议先构建并比对，再在同一次台架独占期间备份和部署。备份脚本要求持有仓库固件锁，并用 `--expected-mac-sha256` 传入独立核实的 MAC 摘要，算法与 `-ExpectedMacSha256` 一致。身份不匹配时不加载 stub，不发出后续复位。遇到安全下载、安全启动或 Flash 加密时停止备份。备份脚本默认复位，应用重启后可能更新 NVS 或 LittleFS。准备立即部署时可用 `--stay-in-bootloader`，校验备份成功后保留下载状态。部署会先重新核对芯片和整片，现场发生变化时必须核查差异并重新备份。两种框架的保配置部署均需要同源双入口构建及比较收据。单独运行 `test:firmware:pio` 不生成这些收据。

部署按分区比较 4096 字节扇区，仅合并同一分区内连续变化的扇区。写入前验证按范围应用与目标镜像一致，并做逆向还原和损坏恢复模拟。模拟不会触发现场自动回滚。空差异时不写入，`verified=true` 与 `written=false` 可以同时出现。

仅更新 Web 时在上述保配置流程中加 `-SkipFirmware`。核对输出报告、分区偏移和摘要，逐字节读回验证应用、启动区、NVS、配置、历史和非 Web 文件均未改变。使用新输出路径，禁止覆盖既有备份、直接执行 `pio run --target uploadfs` 或用无现场参数的 PIO 上传覆盖已配置设备。

penv 的 PlatformIO Core 版本钉在 `scripts/platformio-core-pin.json`（当前 6.1.19）。pioarduino platform-espressif32 55.03.38 与 Core 6.2.x 组合会在每次 PIO 调用时重解析平台 GitHub URL，网络不稳时依赖复核偶发失败（2026-10-14 D11 构建证据）。`deploy.ps1`、`test-all.ps1` 构建矩阵和 `npm run test:firmware` 会在构建或部署前核对版本。版本不符时，使用当前 penv 的 Python 安装 `platformio==<钉版>`。调整钉版时只改 `platformio-core-pin.json`。

`device-fleet.example.json` 中的五组 IP 与串口是当前实验室拓扑示例，不是设备的固定分配，也不声明菜单验收意图。使用 `run-device-fleet-tests.ps1`、`long-term-device-monitor.ps1 -FleetFile` 或 `fleet-stability-monitor.mjs --device-config` 前先生成本次部署的 live fleet 文件；每项必须包含 `label`、`ip`、`profile`、`domain`、`serial`。可选的 `expectedMenus` 是非空菜单名数组：配置后作为硬验收契约，即使设备因 `no-memory` 降级并隐藏菜单也会判定失败；省略时继续按 `/api/system/status` 的运行时功能状态推导菜单，仅用于兼容受限设备、旧清单或探索性监测。正式验收必须根据部署前已确认的 `features.json` 配置意图或部署清单显式生成 `expectedMenus`；不能在故障发生后从已经降级的运行态反推期望集合。用户明确关闭可选菜单时，契约应只列出实际要求的 7 个核心菜单，不能按 S3 等硬件型号强制写成 11 个。

### 8 小时 Web 功能验收

Web 探针的 `headersMs` 记录收到响应头的时间，`rtt` 计至正文读完。状态请求重试、设备降级、活动末或冷却后内部 DRAM 缺样均阻断验收。只把 `dram8Free` 和 `dram8Largest` 用作内部内存指标。旧报告仍可查看墙钟跨度，设置 `--min-duration-hours` 时还要求同一进程、连续周期的状态采样单调时间跨度达标，且周期前、后和冷却阶段的状态字段齐全。首尾探针耗时不同会影响实际跨度，预留额外周期。

每次使用新的输出目录；`--min-duration-hours 8` 会按每台设备首末样本的实际时间窗执行门禁，不能用较多但不足 8 小时的周期代替。命令完成后只有退出码为 0 且 `fleet-stability-verdict.json` 为 `PASS` 才算通过：

```powershell
$runDir = "artifacts/final-stability-{0}" -f (Get-Date -Format "yyyyMMdd-HHmmss")
$fleetConfig = "artifacts/device-acceptance/fleet-live.json"
node test/browser/fleet-stability-monitor.mjs `
  --device-config $fleetConfig `
  --interval 180 --max-cycles 161 --min-duration-hours 8 `
  --report-every 8 --cycle-timeout 420 --output-dir $runDir
```

严格门禁要求 live fleet 中选定的设备全时段在线、浏览器每周期完整覆盖、登录和期望菜单成功，无重试、HTTP/控制台/页面错误、WebGuard 503、任何 `no-memory` 功能降级或异常重启；同时检查内部 DRAM、最大连续块、响应 p95 及其首尾趋势。报告分别保留周期前、周期后的 `no-memory` 历史峰值，并只把最后一个周期的采样标为“最新/最终”；最后周期缺采样时明确显示“无采样”，不会拿较早值冒充当前值。配置包含非空 `domain` 时监测器优先验证该域名，并以同项 `ip` 作为回退；任何域名失败后回退都会计入严格门禁。该命令本身是验收方法，不代表设备已经通过真机测试。

### 24/72 小时严格只读验收

在 Windows 上用 `-FleetFile` 和 `-PinIdentity` 固定已独立核身的设备，每机提供唯一 `mac`。同时使用 `-NoMqtt` 时还需 `usbInstanceSha256`，即该串口的 Win32_PnPEntity.PNPDeviceID 按原大小写编码为 UTF-8 后的 SHA-256。仅用 `-PinIdentity` 的旧清单会在启动时冻结 USB 摘要。恢复时核对原摘要。采集前后及 HTTP 请求前核验 USB，至少两条完整 STA 与清单一致，再核实 SendARP、唯一可达邻居和公开状态 MAC。核身失败停止，不自动重绑。STA 每 30 秒输出一次时建议每板预留至少 75 秒，间隔须容纳各板串行采集与 HTTP。

暂停消息实测时，HTTP 诊断使用 `-NoMqtt -PinIdentity`，仅串口使用 `-NoMqtt -NoHttp`。全菜单和全量压力入口不能保证排除消息页面与用例，传入 `--no-mqtt` 或 `-NoMqtt` 会在启动前拒绝。正式 Web 验收必须显式传设备清单并使用新目录。首末有效采样同时核对墙钟与单调时钟，编号中断、进程变化或超过调度与超时预算的间隔均不能计入连续时长。

暂停采集 MQTT 时，加 `-NoMqtt` 和显式 `-FleetFile`。单板独立观察可在持主仓锁并重新核身后使用 `node scripts/test-device-health.js --no-mqtt --port COM7 --seconds 750 --json <新的报告路径>`。此模式使用 PlatformIO Python 流式提取白名单指标，省略 MQTT 统计。D6 低水位行的 `owner` 只代表当次启动确认的归属，旧格式无该字段，`unknown` 保持未知。最多保留 4096 个相对时间事件，其余计入 `eventsOmitted`。同时检查实际串口样本跨度、跳过原因及缺失间隔。短窗与中断续跑均不计入连续 24 小时 D6。

独立 D6 连续诊断在持仓库锁后给 `long-term-device-monitor.ps1` 传入已核身的单机清单和 `-NoMqtt -NoHttp -PinIdentity -DurationHours 24 -SerialSeconds 87840 -MaxCycles 1`。额外时间用于覆盖首末完整组。父进程每 30 秒复核 USB，子进程从临时环境读取预期 STA，串口身份检查不会发送网络请求。短于 24 小时、未绑定或多次开口均不能合成有效窗口。历史 UART 和 HTTP 诊断目录可用 `python -B scripts/review-d6-window.py <窗口目录> --result-sha256 <独立留存的结果摘要>` 离线复核。缺失收据、样本不足或健康异常时退出非零。工具不跟随输入清单中的外部路径，原始输入仍需独立复核。

每个 D6 采样周期的 `d6Flags` 位值 1、2、4、8、16 分别记录日志过滤、串口关闭、短写、格式化异常、采样跳过。同一次启动按 `d6Ms` 去重。零值只说明发送端未报告异常，仍须收到完整分组。旧固件缺字段时维持未知。损坏、跳过、重启或低于 512 B 的水位均会使诊断失败。

串口记录中的 `telemetry.dramFree` 只采用内部 8 位 DRAM 指标，`psramFree` 只采用显式 PSRAM 指标。`heap8` 是协议日志的 MALLOC_CAP_8BIT 合计，`bootHeap` 是启动时 ESP.getFreeHeap()，两者都不能代替内部 DRAM。缺少内部指标时单独复核采样覆盖。

`telemetry.taskStack` 对每次串口捕获保存完整 D6 汇总行数、最小水位（字节）、最后一条汇总、跳过原因计数、最多 48 条低水位明细和超额条数。明细与汇总可能分属不同周期，不能按任务编号跨启动推断归属。未捕获汇总时最小值为 null。每分钟 8 秒的短窗可能持续错过约 360 秒一次的 D6，须另取逐任务连续证据。`telemetry.mqtt` 按连接状态、有符号失败码和前台延迟分别计数，不能替代平台送达或规则执行结果。

使用支持 gzip 的 curl。监测器不跟随重定向，要求 HTTP 200、传输完成和有效 UTF-8。首页须有登录标题和 HTML 结束标签。健康和状态接口须返回成功的 JSON、对应时间字段及健康状态或匹配的 STA 地址。正文无效、设备报告降级或内存危急均记为失败。受控 503 单独统计，仍阻止严格通过。首页检查不能替代清单摘要、页面交互或业务验收。

该入口只发送公开 HTTP GET，并以 `--dtr 0 --rts 0` 读取串口，不登录、不注销、不执行外设动作、不重启、不修改配置。使用 curl 7.84 或更新版本读取声明长度。`summary.json` 按设备记录检查/周期成功率、宿主总时延 P95/P99、HTTP 状态码、curl 18/28、HTTP 503、连续失败和恢复。传输分段见 HTTP 明细。每台设备的各通道均须有双时钟覆盖的有效首末样本。休眠时间不能补足首末跨度。中断后可用原 live fleet 和运行目录续跑诊断，但续跑不能通过连续验收。正式结论还须核查业务和资源证据。

```powershell
$fleetConfig = "artifacts/current-device-fleet-20260920.json"
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\long-term-device-monitor.ps1 `
  -DurationHours 24 -IntervalSeconds 60 -HttpTimeoutSec 10 -SerialSeconds 8 `
  -FleetFile $fleetConfig -OutputDir artifacts\long-term-monitor-final-24h

# 中断后从 state.json 对应的运行目录继续，不新建一轮：
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\long-term-device-monitor.ps1 `
  -ResumeRunDir artifacts\long-term-monitor-final-24h\<run-id> `
  -FleetFile $fleetConfig

# 24 小时 summary.json 为 completed、durationComplete=true、exitCode=0 后再启动 72 小时：
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\long-term-device-monitor.ps1 `
  -DurationHours 72 -IntervalSeconds 60 -HttpTimeoutSec 10 -SerialSeconds 8 `
  -FleetFile $fleetConfig -OutputDir artifacts\long-term-monitor-final-72h
```

### 候选设备绑定生成

`scripts/monitor-device-candidate.py` 所需的私有 binding（字段与契约见 `docs/examples/testing/monitoring.md`）由 `scripts/make-candidate-binding.py` 在部署验证完成后生成，不再手工编写。脚本登录一次读取系统信息与各配置导出，按 monitor 的 `config_fingerprint` 同一口径计算配置哈希，冻结 deployment.json 摘要并同时生成 monitor Binding 契约要求的 identity.json（mac/port/deploymentReportSha256/sourceSha256）。binding 与 identity 均以排他方式写入，不覆盖既有证据，重跑须换新输出路径；凭据只经 `FASTBEE_PASSWORD`/`FASTBEE_USERNAME` 环境变量传入，输出为私有材料，不提交、不写入公开样例。

```powershell
$env:FASTBEE_PASSWORD = '<设备密码>'
python scripts/make-candidate-binding.py `
  --device-id <设备ID> --mac <实测MAC> --url http://<设备STA地址> --port-name <串口名> `
  --deployment-report <deployment.json> --source-sha256 <64位hex> --web-sha256 <64位hex> `
  --out <私有目录>/binding.json
```

固件与文件系统分开部署的情形（如触屏 screen 变体的 app 槽写入 + 独立 web 同步），用 `--filesystem-report <phase=filesystem报告>` 追加第二份报告：此时 `--deployment-report` 作为 firmware 阶段证据（schemaVersion=2 无 phase 字段的 app 槽报告按 firmware 受理），生成 firmware/filesystem 两条 deploymentEvidence，各配独立的 identity-firmware.json / identity-filesystem.json（deploymentReportSha256 分别绑定各自报告）。单报告用法及既有 binding 口径不变。

### 两级功能选择

**固件开发者按容量环境裁剪代码和 Web 资源。** 推荐组合来自 [platformio.ini](../platformio.ini)。[编译开关工具](configure-build-features.js)显示所选环境的推荐、当前和目标值。以下以不需要 Modbus 和 RFID 的 S3 为例。

```powershell
node scripts/configure-build-features.js esp32s3-F16R0
node scripts/configure-build-features.js esp32s3-F16R0 --off modbus,rfid
node scripts/configure-build-features.js esp32s3-F16R0 --off modbus,rfid --write
npm run test:firmware -- esp32s3-F16R0
```

- 省略 `--write` 时仅预览。写入时持仓库构建锁，只在对应环境的 `build_flags` 和 `build_unflags` 中维护带 `fastbee-feature-override` 标记的行。保留原推荐组合、其他环境及现场配置。不要手工拆分标记行。
- 使用页面同名的功能键。每次可用 `--off` 关闭多项，或用 `--on` 恢复已裁剪项。每个参数最多出现一次。它们可同时使用，但不能指定相同的键。工具不支持强开未准入的硬件能力。板级音视频、分区、OTA、网络适配器、认证与基础服务仍按原有板卡、容量和依赖检查。
- `npm run configure:features -- esp32c3-F4R0 --product` 预览[各芯片产品候选](../docs/micro-ros-robot-peripherals-plan-20261231.md#chips)。十个常规环境均可使用。候选只减去非主营功能，保留原推荐配置。定制前核对外设、网络适配器、规则和日志等依赖，存在已有定制时拒绝覆盖。追加 `--write` 才应用。应用后可用原有 `--on`、`--off` 调整，例如在原本支持的环境单独恢复 `ethernet` 或 `cellular`。`--reset --write` 恢复该环境推荐值，切换配置后重建应用和 Web。该命令不修改设备上的配置或镜像。
- `npm run configure:features -- esp32s3-F4R0 --product` 可预览独立开发档的单槽精简组合。用 `npm run test:firmware -- esp32s3-F4R0` 显式构建，IDF 对照用 `npm run test:firmware -- --framework=idf esp32s3-F4R0`。开发产物须含 `developmentOnly: true`，不允许加入发布清单。此环境无 PSRAM、屏幕面板、OTA、机器人或 ROS。独立串口遥测候选 `esp32s3-F4R0-ros` 与 `esp32s3-F4R2-ros` 使用[另一套显式构建入口](../docs/robot-micro-ros-build.md)，没有 Web、配网、控制或 OTA。
- `npm run configure:features -- esp32s3-F16R8 --on robotPreview` 在 8 / 16 MiB 通用 S3 上预览只读「机器人」页。普通镜像不含此页面。经典 ESP32、C3、C6、P4 和未确认专板均不开放机器人管理固件。
- `npm run configure:features -- esp32s3-F8R0 --on pcnt` 可单选计数器。同样可单选 `dcMotor`、`pidControl`、`imuIcm42670p`、`robotBattery` 或 `lidarMs200`，均不引入 ROS。带反馈底盘可在通用 S3 上选择 `--on dcMotor,pcnt,pidControl,motorClosedLoop,chassis,odometry`。`lidarFullScan` 依赖 `lidarMs200`，仅带 PSRAM 的 S3 开放，F8R8 只允许这两项单独成组。
- `npm run configure:features -- esp32s3-F16R8 --robot-dev --on microRos,microRosUdp,microRosScalar` 为首轮 [micro-ROS 开发试验](../docs/robot-micro-ros-build.md)。编译前须准备并固定 Jazzy 静态包。默认试验发布 1 Hz 的 `uptimeSeconds`。另编入 `microRosOdometry` 及本地里程依赖后可改为 `/odom_raw` 单发，须有已核验的标定和有效反馈。离线验证其他消息的格式和限额，不授权执行器订阅。
- 上述命令均为预览。`--write` 仅修改指定环境，`--reset --write` 恢复该档推荐值。选中实际模块会自动编入管理页，运行时在功能配置中分别启用 `robot` 和所需的 `microRos`。两项默认关闭。保存草案不签发驾驶许可。未经受信板档核实接线、独立停机和反馈时不放行运动。定制镜像不能进入通用发布，验收见[机器人计划](../docs/micro-ros-robot-peripherals-plan-20261231.md)。
- 通用 `esp32s3-F16R8` 推荐编入 `wifiMap`（测点覆盖图、CSV）、`sensorTrends`（温湿度波形、露点、CSV）和 `engineeringPreview`（工程量换算预览）。在现有页面按需使用，不增加持久开关。可用 `npm run configure:features -- esp32s3-F16R8 --off wifiMap,sensorTrends,engineeringPreview` 预览全部裁剪，也可逐项选择。其他常规环境依旧按需选入并检查依赖和体积。
- 波形依赖 `deviceControl`、`periphExec` 和提供事件流的 `modbus`。通用 S3-F16R8 关闭大屏或 Modbus 会同时裁掉推荐波形，恢复依赖时保留显式关闭波形的选择。换算预览依赖 `periphExec` 和 `sensorDriver`。
- 仅通用 `esp32s3-F16R8` 支持 `--on wifiCsi` 或 `--on espNow`，两项试验互斥，出厂关闭。切换可用 `--off wifiCsi --on espNow`。三项浏览器工具独立保留，`--reset` 会恢复该环境全部推荐值。只有实际构建才能确认容量，分档条件与原门槛对照见[实用工具计划第 13.6 节](../docs/practical-tools-wifi-sensing-lora-plan-20261226.md)。
- `screenPanel` 同步控制图形界面，`logViewer` 同步控制文件日志，`ruleScript` 同步控制命令脚本。若已编入中文字库，关闭显示须写 `--off lcd,lcdGb2312`。启用字库也需要保留显示。
- 默认 ESP-IDF 构建与同源 PlatformIO 对照、Web 资源解析均使用这份配置。改动使旧构建收据失效，须重新构建应用与 LittleFS。以实际应用大小、静态 RAM 和文件系统余量判断收益，不能把宏数量或可选库的安装体积直接换算为节省量。
- 定制产物的环境清单带 `customFeatures: true`，只供本地开发。正式矩阵检查、发布归档和下载同步使用推荐配置。恢复某一项或当前环境的全部推荐值后，按需重建。以下两条是独立用法。

```powershell
node scripts/configure-build-features.js esp32s3-F16R0 --on modbus --write
node scripts/configure-build-features.js esp32s3-F16R0 --reset --write
```

**设备用户在功能配置页选择已编入的功能。** `features.json` 保存用户意图。设备还要检查硬件、依赖、资源预算和实例状态。关闭功能只能释放其可回收的运行时资源，需要重启的项目以设备提示为准。不会改变已烧录的固件大小。定制镜像与正式镜像都应核对硬件档案，不可直接用出厂合并镜像覆盖现场。

## 测试矩阵

**离线浏览器证据。** `npm run test:e2e:offline` 和设备控制回归默认将 Playwright 报告、运行记录与 UI 截图隔离到 `artifacts/offline-runs/<时间戳>-<进程号>/`。由 `scripts/test-web-configuration.js` 启动时，默认写入该脚本创建的本次证据目录。自定义 `FASTBEE_TEST_ARTIFACT_ROOT` 时使用全新的绝对路径，避免 Playwright 重建已有输出目录。
### COM15 大屏与观察器离线回归

运行 npm run test:com15-recovery，集中验证本会话中的 PM/土壤数据有效性、继电器首轮读回、SSE恢复、独立执行卡片布局及观察报告。测试使用本地 fixture、模拟请求和虚拟时钟，不连接设备、不打开串口、不部署，也不启动真实长时观察。

    npm run test:com15-recovery
    npm run test:com15-recovery -- --out=artifacts/com15-recovery-local-new

依赖 Node.js 20+、Python 3（需 requests）和 test/browser 已安装的 Playwright/Chromium。入口优先使用 FASTBEE_PYTHON 指定的解释器，否则依次检查用户 PlatformIO虚拟环境、python3和python；均核实 Python 3，指定解释器不可用时明确失败，不自动安装依赖。Python环境不确定时可先设置：

    $env:FASTBEE_PYTHON = 'C:/Users/kerwin/.platformio/penv/Scripts/python.exe'

默认在 artifacts/com15-recovery-offline 下创建独立时间戳目录。指定 --out 必须位于 artifacts 下且从未存在；失败重跑也须使用新目录。各阶段依次执行，保留完整stdout/stderr、浏览器JSON报告、测试计数及本轮输入文件SHA256；任何阶段失败、全部测试未执行、跳过用例或受测文件运行期间变化，汇总均不判PASS。报告中的PASS仅表示离线回归通过。

覆盖边界：

- 响应体截断/解码错误记录为 response_body；HTTP 200不能掩盖正文失败，未知响应头不猜测、不保存凭据值。
- SSE短暂断流或JSON解析失败即使随后恢复也保留累计计数；重复快照不重复计数，heartbeat不冒充测量更新。
- PM无响应、缺失/部分/过期数据不能用零补齐；接线恢复后的新有效窗口不能覆盖之前失败。
- 继电器首屏等待真实读回；刷新期间明确显示待读回，收到完整四路布尔结果后恢复。离页后的迟到结果和事件失效，测试不写输出。
- 执行一次动作保留独立卡片，传感器和Modbus控制展示保持分开；覆盖桌面/窄屏布局与重复刷新。
- RUNNING、观察时长不足、覆盖不足均不等于PASS；土壤占位/无效质量不算有效测量，合法且有有效质量证据的0仍可有效。

真实设备观察仍由 test-device-soak.py / test-device-monitor-soak.mjs 的显式设备命令执行，本入口不会调用它们的实机main。不可将离线PASS当作设备部署、物理标定、灯光反馈或八小时稳定性验收。历史 artifacts 内的运行快照和失败报告不可随工作区脚本更新而修改。

### 跨模块防回归

修复缺陷时先保留能重现问题的最小输入，再用独立的业务预期验证结果。例如屏幕布局跨过编辑、保存和重启后，要核对原始目标页面 ID 和实际命中坐标。读写两端都可能把同一字段改错。给正常输入加一个仍能被解析的错误变体，确认测试能发现差异。将关键场景登记到 `scripts/validate-test-coverage.js` 的 `CRITICAL_REGRESSION_CONTRACTS`。

`npm run test:unit` 会执行 `test_regression_discovery.py`。它用 Python 语法树检查主机测试类和测试方法重名，核对登记的完整 Python 方法名是否仍有实现。注释、文档字符串和空函数不能代替用例。该检查只负责发现登记或定义丢失，行为仍需运行对应测试。静态覆盖门禁及其自测分别用 `node scripts/validate-test-coverage.js` 和 `node scripts/test-test-coverage-validator.js` 复核。

### 屏幕编辑器与观察脚本回归

`npm run test:screen-design` 在本地验证屏幕上下文分页、修订隔离、编辑器序列化与双实例生命周期。使用 `test/browser` 的 Chromium 和本地拦截路由，已纳入 `test:contracts`。`test:unit` 另运行跨分节候选依赖的 C++ 主机测试，需要 C++17 和 ArduinoJson。手动运行时同样遵守固件仓库锁约定。

`npm run test:screen-lvgl` 持仓库锁在主机上构建真实 LVGL 9.2.2。准备 CMake、Ninja、g++、Native 依赖和 U8g2 2.36.18。U8g2 从 S3 F16R8 或 native 环境查找，也可指定 `FASTBEE_U8G2_CLIB`。将[固定版本的组件包](https://components-file.espressif.com/components/lvgl/lvgl/9.2.2/lvgl__lvgl-v9.2.2.zip) 放在 `tmp/fastbee-gui/lvgl.zip` 或通过 `FASTBEE_LVGL_ARCHIVE` 指定路径。脚本校验 SHA-256 后在独立临时目录重新构建，缺少依赖或摘要不符直接失败。CI 在主机与 Native 回归之后单独运行该命令。

覆盖情形包括同名入口重排、移动触区、旧版修订冲突、无效目标和壁纸拒绝、两处可正常保存但违背原始选择的错误注入、中文渲染和条带对照。另对 480×480、1024×600 各做 1000 次渲染器启停，检查重复释放、双实例争用、内存池完整性和剩余空间。主机数据不证明板级触控、刷新带宽或长期稳定性。

**完整镜像的离线复核**

持仓库锁，用安装了 `pyelftools` 和 `littlefs-python` 的 IDF Python 执行。S3 目录须同时包含本次的 `firmware.elf`、`firmware.map` 和由 PlatformIO 归档的清单、引导、分区、应用、文件系统及 `factory-with-fs.bin`。JC V3 使用同次生成的槽收据目录和 Ninja 构建目录。先将下列变量设为各自的归档或构建目录。

```powershell
python scripts/idf/resource_snapshot.py $s3F8Archive esp32s3-F8R8 --require-lvgl
python scripts/idf/resource_snapshot.py $s3F16Archive esp32s3-F16R8 --require-lvgl
python scripts/idf/resource_snapshot.py $jcArchive esp32p4-F16R32 --jc-build $jcBuild --require-lvgl
```

输出 JSON 中 `app` 和 `free` 按单个应用槽核算，`filesystem.free` 按 LittleFS 已分配块核算。`staticDRAM` 统计 data 和 bss，`dramOrSharedFree` 是链接区余量。它们无法代表运行时可用堆。符号分组受内联与合并影响，仅供定位。严格模式 `--require-lvgl` 校验绘图函数、编译能力、屏幕资源清单和挂载内容，并检查 S3 F8R8 单槽及 JC V3 文件系统各自的 128 KiB 余量。屏幕资源按 `filesystem.panelInitial`（首开五项）、`panelDeferred`（展开「配色与图片」时加载的 `screen-panel-style.js`）和 `panel`（合计）分别统计 gzip 字节。拆分包首开上限 53 KiB，合计上限 55 KiB。旧版五项包按原 55 KiB 上限校验。普通 S3 构建省略此开关。P4 仅支持 JC V3 专板单槽，此工具不会写设备。

`npm run test:screen-panel-soak` 使用 Node 内置测试框架、虚拟时钟和注入的 HTTP 响应，直接测试 `test-screen-panel-soak.mjs`。不访问设备、不读取串口，也不使用真实登录凭据；已经纳入 `test:contracts`，因此 `npm test` 会自动执行。覆盖身份不符/过期邻居、认证及续期、初始化失败、HTTP 429、触摸未就绪、内存/运行异常、重启、版本与配置变化、天气/历史过期、中断和不足时长等边界。

屏幕浏览器回归在离线 mock 上验证布局、拖拽、即时尺寸、可选数据源、折线、草稿、保存冲突和移动端属性抽屉。`31-screen-panel.spec.ts` 在认证 fixture 前检查 loopback 地址，拒绝把重置/写入测试用于实机；截图使用每个测试独立的 `testInfo.outputPath()`，不再覆盖发布目录的验收图片。

```powershell
# 按仓库约定持有 firmware-build-lock；不要与其他 Host/Native/Web 构建并行。
npm run test:screen-panel-soak

# 已发布资源的离线回归；Web 根目录必须是本地已有资源，端口必须空闲。
$env:OFFLINE_UI_SKIP_BUILD = '1'
$env:OFFLINE_UI_HOST = '127.0.0.2'
$env:OFFLINE_UI_PORT = '41763'
$env:OFFLINE_UI_WEB_ROOT = (Resolve-Path 'artifacts/touch-editor-layout-r4/deployment-web').Path
node test/browser/node_modules/@playwright/test/cli.js test -c test/browser/playwright.offline-ui.config.ts --project=offline-ui --grep 'WEB-PANEL-'
```

实机有限观察仍使用 `node scripts/test-screen-panel-soak.mjs --url=http://<device-ip> --expected-mac=<mac> --seconds=60 --interval=15 --deployment=<deployment.json> --out=<new-directory>`。这是设备检查入口，不是离线测试命令。它要求 Windows 主机上的字面 IPv4 地址：先无凭据健康检查，再核对同 IP、预期 MAC、`Reachable` 状态的邻居，认证续期也重新核对；身份未知或不符时不发送登录凭据。只允许列出的 GET 和登录/退出所需 POST，无配置写入、重启、Modbus 探测或外设动作。每次输出必须使用不存在的新目录。

观察脚本自动读取部署报告旁的 `soak-observation-plan.json`，也可通过 `--plan=<path>` 指定。提供计划时严格核对目标、部署报告摘要、固件/Web 摘要和配置 revision/hash；没有计划则锁定本轮初始配置。运行中部署报告或配置变化会终止该窗口。实际部署的 Web 文件仍需由 `device-web-smoke.ps1` 在窗口前后核对发布清单一致性，不能仅凭本地报告哈希证明设备资产一致。

`preflightFailures`、`initializationFailures`、`identityFailures`、`touchFailures`、`transportErrors`、`http429Count` 分别保留；无样本或中断不能算通过。初始化耗时不计入采样窗口，首末实际样本跨度及样本数必须达到覆盖门槛。60 秒内天气没有更新不算失败，长窗口才要求天气和历史序号推进。`continuous24hStatus`、`continuous72hStatus`、`continuous7dStatus` 分别检查同一次采样是否覆盖 24 小时、72 小时、7 天。计划时长不够时对应项为 `NOT_RUN`，中断的长窗口不能截取其中一段充当短窗口通过。报告保留 `acceptanceStatus=INCOMPLETE` 和实物待验项，面板观察不能代替业务长测或实物验收。

屏幕观察从现有请求读取 `/api/system/status` 的内部 DRAM 和最大连续块，以及 `/api/system/info` 的 PSRAM。按部署报告 `environment` 末尾的容量档校验 PSRAM 是否存在，缺少容量标识的旧报告按首次内存采样锁定。报告的 `thresholdsSha256` 标识本次使用的[稳定性阈值](device-stability-thresholds.json)。`resources` 逐项记录最低值、首末差以及前后各 20% 样本的中位数差，至少各取一个样本。低于最低值、下降超限、指标无效、任一功能出现 `no-memory` 或运行中的面板仍有错误，均不能判为通过。PSRAM 不适用时 `resources.psramFree` 为 `null`。

日常代码修改先运行 `npm test`。准备合并或发布时运行 `./scripts/test-all.ps1 -Checks static,native,build,artifacts`，再运行 `npm run test:e2e:offline`。CI 在独立检出中逐环境准备工具链、构建和比较镜像，通过 `build-all-artifacts.ps1 -Environments <环境名> -SkipBuild` 复核并归档该轮产物。CI 下载包按环境提供镜像和清单。保配置升级使用 `-UseExistingBuild` 时还需要与当前源码匹配的本地 `artifacts/idf/<环境名>/` 构建和比较收据。`device-smoke`、`device-soak` 和浏览器真机检查必须通过 `-BaseUrl http://<device-sta-ip>` 显式指定 STA 地址，并拒绝 `192.168.4.1`。

`device-api-test-matrix.json` 是设备 API 冒烟和稳定性测试共用的检查清单。新增 API 或改变版本裁剪策略时，应同步维护这个文件。

矩阵字段说明：

| 字段 | 说明 |
|------|------|
| `name` | 检查项名称，出现在测试报告中 |
| `method` | HTTP 方法 |
| `path` | API 路径 |
| `profiles` | 检查适用的 API 矩阵；10 个正式发布环境使用 `unified`，旧 profile 值只保留给有针对性的兼容测试 |
| `auth` | 是否需要登录态；设备默认使用 HttpOnly `sessionId` Cookie，同时兼容 `session` 和 Authorization Bearer |
| `type` | 特殊检查类型：`multi-session`、`bearer-over-cookie`、`expect-unavailable`、`expect-error`、`capability-optional` 等 |
| `jsonBody` | POST/PUT 请求体 |
| `allowedStatuses` | `expect-*` 或 `capability-optional` 允许的 HTTP 状态码 |
| `allowedMessages` | 可选功能接口 `message`/`error` 字段允许的精确错误文案；与 `allowedStatuses` 同时匹配才视为预期禁用 |

当前矩阵覆盖三类检查：

- **基础可用性**: 登录、系统健康、系统指标、设备配置、网络状态、MQTT 状态、协议配置、外设、外设执行、批量请求。
- **运行时开关功能**: Modbus、RuleScript、用户权限等功能在功能配置页按需启用。
- **API 行为一致性**: 功能未启用时接口返回 404/405/501，缺少必要参数时返回 400。

<a id="08f可选-esp-idf-混合构建与同源对照"></a>

## 08g ESP-IDF 混合构建与同源对照

默认由 ESP-IDF 编译 SDK，Arduino 作为组件提供 `setup()/loop()` 和外设库。两个入口共用十个环境和业务源码，按[库版本锁](idf/libraries.json)与配置逐项核对。单目标运行 `npm run test:firmware -- <环境名>`，自动构建同源 PIO 基线、IDF 应用并比较完整镜像。省略环境名默认抽测 `esp32-F4R0` 与 `esp32s3-F16R8`。日常优先指定受影响的代表环境。以下构建命令均不写设备。

环境目录由 `lib/firmware-identity.js` 的 `targets` 提供，覆盖 5 系列 12 项。常规构建和下载只使用 `official` 的十项。另两项是幻尔 P4+C5 的 `esp32p4-F16R32` 和微雪 7B、7B-C 的 `esp32p4-F32R32`，均需板级验收。其他 P4+C6 用实测容量匹配。OSPTek 4 Pro 使用 `esp32s3-F16R8`、档案 `osptek-touch-lcd-4-pro` 和镜像标识 `esp32s3-F16R8/osptek4pro`。旧名称仍可识别。受硬件限制的镜像不能作为通用包归档。

发布前用 `npm run test:firmware -- --all` 或 `./scripts/test-all.ps1 -Checks build -AllEnvironments` 覆盖全部准入项。无显式环境的归档操作仍针对全量。手动 CI 的 `full_matrix` 选项控制是否执行所有准入项，发布前必须启用。抽测不能替代完整验收。

需要单独复建旧框架时，使用 `npm run test:firmware:pio -- <环境名>`。PowerShell 的测试、归档和部署入口显式指定 `-Framework pio`。构建失败时保留原错误，不自动切换框架。构建回退只生成产物，现场回退必须另行核对备份和当前设备状态。

比较报告的 `images.{pio,idf}.revisionAdmission` 给出镜像头和 SDK 共同接受的芯片、eFuse 块修订范围。现场写入前须核对实际修订、保留引导及当前启动槽。C3 混合候选最低为 v0.3。经典 ESP32 和 S3 的双核混合构建只对锁定的 IDF 5.5.4 `esp_ipc.c` 透传任务创建调用，用同次启动的两个永久句柄与本次快照匹配。缺失或冲突时归属未知。比较阶段核对编译命令、源码摘要、ELF 和 map。SDK 或配置变化须重新审核。

经典 ESP32 按板卡以 40 MHz 构建，C3、C6、S3 为 80 MHz。C6 的镜像编码按芯片解释。ESP32-F8R8 和 S3-F8R8 使用现有 QSPI 配置，S3-F16R8 使用 OPI，并校验同版本 SDK 的 TinyUSB 驱动。核实板卡总线、PSRAM 实际初始化和可用连续块后才能判断运行能力。双核 Idle 和 IPC 各配置为每核 1536 B。相对原 1024 B 配置，两类栈合计多预留 2048 B。实机还需测量启动低点和最大连续块。单核保留 SDK 默认值。

### 安装普通 PlatformIO 平台与 SDK

在仓库根目录用 PowerShell 执行。准备 Git、Node.js 20+、Python 3.11 和足够的磁盘空间，首次检出用 `npm ci` 恢复 Node 依赖。建议使用较短的检出路径。先用 `Get-PSDrive -PSProvider FileSystem` 查看可用空间，每个目标均需保留独立的两份构建及归档。依赖安装阶段需要访问 PyPI、GitHub、PlatformIO 和乐鑫组件仓库。

已有匹配安装可跳过 SDK 安装。入口默认从当前用户的 `.platformio` 查找 `penv` 和 `packages`，也可用 `PLATFORMIO_CORE_DIR` 指向独立的普通 PlatformIO 安装。不要指向专用板卡的冻结目录。版本以 [PlatformIO Core 锁](platformio-core-pin.json)、[项目平台声明](../platformio.ini) 和 [入口检查](idf/entry.py) 为准。

| 用途 | 包及版本 | 安装来源 |
| --- | --- | --- |
| 平台 | PlatformIO Core 6.1.19、pioarduino 55.03.38 | PyPI 的 `platformio` 和 [platform-espressif32 55.03.38](https://github.com/pioarduino/platform-espressif32/releases/tag/55.03.38) |
| Arduino 基线 | `framework-arduinoespressif32` 3.3.8、`framework-arduinoespressif32-libs` 5.5.4+sha.735507283d | [Espressif Arduino 3.3.8](https://github.com/espressif/arduino-esp32/releases/tag/3.3.8) 的 core 和 libs |
| IDF 源码 | `framework-espidf` 的 `version.txt` 为 5.5.4 | [pioarduino ESP-IDF v5.5.4](https://github.com/pioarduino/esp-idf/releases/tag/v5.5.4) |
| 编译器 | `toolchain-xtensa-esp-elf` 和 `toolchain-riscv32-esp` 均为 14.2.0+20260121 | 平台包的 `platform.json`，由 pioarduino 安装器按主机选择 |
| 构建工具 | `tool-cmake` 4.0.3、`tool-ninja` 1.13.1、`tool-esp-rom-elfs` 2024.10.11 | 同一平台的 ESP-IDF 工具清单 |

下面在新目录准备常规 SDK。仅执行 `pkg install`。临时配置分别触发 Arduino、ESP-IDF 和两种编译器的安装，不改仓库 `platformio.ini`。已有不同版本时保留原安装，选择新的空目录。后续命令在同一个终端执行，换终端时恢复 `PLATFORMIO_CORE_DIR`。

```powershell
$ErrorActionPreference = 'Stop'
$env:PLATFORMIO_CORE_DIR = Join-Path $PWD '.pio/idf-core'
$pioPython = Join-Path $env:PLATFORMIO_CORE_DIR 'penv/Scripts/python.exe'
$pin = (Get-Content -Raw -Encoding UTF8 scripts/platformio-core-pin.json | ConvertFrom-Json).platformioCore
$setup = Join-Path $PWD ('tmp/fastbee-idf-setup-' + [guid]::NewGuid().ToString('N'))
. ./scripts/firmware-build-lock.ps1
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $PWD.Path -Label 'idf-sdk-install'
try {
    if (!(Test-Path -LiteralPath $pioPython)) {
        py -3.11 -m venv (Join-Path $env:PLATFORMIO_CORE_DIR 'penv')
        if ($LASTEXITCODE) { throw 'PlatformIO venv' }
    }
    & $pioPython -m pip install "platformio==$pin"
    if ($LASTEXITCODE) { throw 'PlatformIO Core' }
    New-Item -ItemType Directory -Path $setup -Force | Out-Null
    @'
[env]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.38/platform-espressif32.zip
[env:arduino-tools]
board = esp32dev
framework = arduino
[env:idf-tools]
board = esp32-c3-devkitm-1
framework = espidf
'@ | Set-Content -Encoding ASCII -LiteralPath (Join-Path $setup 'platformio.ini')
    & $pioPython -m platformio pkg install --project-dir $setup --no-save
    if ($LASTEXITCODE) { throw 'PlatformIO SDK packages' }
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
```

### 独立的 IDF Python 与组件

IDF 使用单独的虚拟环境。以下命令在首次安装时执行。已有独立环境可将 `FASTBEE_IDF_PYTHON` 指向其 Python 3.11+ 解释器，保持 [Python 依赖版本](idf/requirements.txt) 一致，不使用 `-O`。不要把这些依赖装进 PlatformIO 的 `penv`。

```powershell
py -3.11 -m venv .pio/idf-venv
if ($LASTEXITCODE) { throw 'IDF venv' }
& ./.pio/idf-venv/Scripts/python.exe -m pip install -r scripts/idf/requirements.txt
if ($LASTEXITCODE) { throw 'IDF Python dependencies' }
npm run prepare:idf
if ($LASTEXITCODE) { throw 'IDF components' }
```

`prepare:idf` 按 [组件锁](idf/components.json) 从乐鑫组件仓库获取 `espressif/mdns` 1.11.0、`joltwallet/littlefs` 1.20.4，校验源码树后存入 `.pio/idf-components/`。已有目录会重新校验。编译时再次对照目标 Arduino 包的版本和组件摘要，关闭 IDF 联网解析，不依赖根目录的 `managed_components/`。可选的 `FASTBEE_IDF_LIBDEPS` 指向含各环境子目录的普通 `.pio/libdeps`，例如 `$env:FASTBEE_IDF_LIBDEPS = (Resolve-Path .pio/libdeps).Path`。不设置时由基线入口按 [库版本锁](idf/libraries.json) 从 PlatformIO 注册表安装。

### 构建、对照与复验

三个 npm 入口都使用主仓共享锁。锁忙时等待，不删锁。运行前确认出厂配置无现场凭据，构建和比较之间保持源文件、脚本、平台配置及依赖不变。单目标依次执行 `npm run build:idf -- esp32-F4R0` 和 `npm run compare:idf -- esp32-F4R0`。先复建四个芯片代表目标，再验证其他六个环境。

若主机的 `cc1plus` 报内存不足，可在本次 PowerShell 进程中设置 `$env:PLATFORMIO_RUN_JOBS='4'` 再重新冷建失败目标。隔离的 PlatformIO 对照接受该正整数，混合工程的 Ninja 编译和链接共享同一容量的任务池。未设置时沿用工具默认值。核对 `baseline.json` 和 `built.json` 中的 `jobLimit`，保留失败记录。该设置只限制主机构建并发，设备内存及任务栈另行测量。

```powershell
$targets = 'esp32-F4R0','esp32c3-F4R0','esp32s3-F16R0','esp32c6-F8R0',
    'esp32-F8R0','esp32-F8R8','esp32c6-F4R0','esp32s3-F8R0','esp32s3-F8R8','esp32s3-F16R8'
foreach ($target in $targets) {
    npm run build:idf -- $target
    if ($LASTEXITCODE) { throw "build:idf $target" }
    npm run compare:idf -- $target
    if ($LASTEXITCODE) { throw "compare:idf $target" }
}
```

- `build:idf` 冻结当前输入。`tmp/fastbee-idf/<chip>/<runhash>/p` 保存隔离 PIO 工程，`c` 保存 IDF 工程。C0 以同轮 PIO 实际编译对象、已打补丁的库、能力宏、分区和 SDK 模板生成 CMake 配置。首次构建后立即执行无改动增量构建，记录两次耗时，核对 ELF、应用、引导、分区、OTA 选择区和 SDK 配置。
- 每次调用使用新的 `artifacts/idf/<环境名>/<UTC 时间戳>/`。先查 `status.json` 的 `exit`。构建轮的 `inputs.json`、`baseline.json`、`built.json` 和 `receipt.json` 用于追踪输入和产物。`pio/`、`idf/` 分别存放两侧证据，IDF 的 `commands.json`、`build.log`、`incremental.log` 和 `outputs.json` 可复查命令、退出码与摘要。
- `compare:idf` 根据该环境 `latest.json` 定位成功的构建轮，复核摘要，在新轮输出 `compare.md`、`compare.json` 与 `idf-factory-with-fs.bin`。差值为混合候选减 Arduino。校验实际框架、静态 DRAM、IRAM、槽位、链接库、原子调用、启动头、OTA 以及复用的出厂 LittleFS 和 Web。冷建和增量摘要必须一致。静态差值不能推算运行期堆、任务栈或同机稳定性。
- 出厂选择区按分区表定位，16 MiB 为 `0xD000`。工厂初始槽位不能证明现场活动槽。严禁用出厂整包覆盖现场。回退前核对同机完整备份、布局、活动应用和非 Web 文件，离线演练正反向恢复，再按授权写入和核验。4 MiB 单槽必须保留独立恢复路径。

### 常见失败与恢复

| 提示或现象 | 处理 |
| --- | --- |
| `IDF Python unavailable`、`Python dependency mismatch` | 核实 `FASTBEE_IDF_PYTHON` 和独立虚拟环境，在该解释器下按锁文件补装依赖。 |
| `missing dependency`、版本不匹配 | 检查 `PLATFORMIO_CORE_DIR` 与 `packages` 下各包的 `package.json` 和 IDF 的 `version.txt`。仅安装 Arduino 可能缺少 IDF、CMake、Ninja 和 ROM ELF。按上面的两环境配置补装。 |
| 组件摘要不符 | 保留异常目录供排查，移到仓内独立临时目录后重新执行 `npm run prepare:idf`。不要手改组件或降低校验要求。 |
| 缺基线、`source mismatch`、`artifact mismatch` | 查构建轮的 `failure.txt`、`status.json` 和对应日志。保留失败轮次与原工作目录，修复后对相同目标重新执行构建和对照。不要手改 `latest.json` 或摘要。 |
| 编译、链接、分区或原子校验失败 | 核对 `idf/commands.json` 中的失败步骤、对应日志和有效配置。检查路径长度、空间、LTO 选项、单文件原子操作编译选项和目标分区。比较阶段独立出错时，若构建输入和产物均未变化，可仅重跑 `compare:idf`。 |
| Windows 上 IDF 阶段出现 `cc1plus.exe: out of memory` | 检查主机可用内存和提交余量。保留失败轮，在同一冻结输入下限制 Ninja 并发后重新冷建。该错误不能用来判定 ESP32 的运行时堆。 |

Windows 的 Ninja 1.13.1 可通过 GNU Make jobserver 限制并发。下面的独立 PowerShell 会话为本轮创建三个令牌，连同本地任务最多四个。确认未在其他 jobserver 中运行。检查 `idf/build.log` 的 `active`，成功后仍须执行同目标的 `compare:idf`。该设置不控制 PIO 基线的并发。

```powershell
if ($env:MAKEFLAGS) { throw '请在独立 PowerShell 会话中运行' }
$target = 'esp32-F8R0'
$name = 'fastbee_' + [Guid]::NewGuid().ToString('N')
$oldStatus = $env:NINJA_STATUS
$pool = [Threading.Semaphore]::new(3, 3, $name)
try {
    $env:MAKEFLAGS = "-j --jobserver-auth=$name"
    $env:NINJA_STATUS = '[%f/%t] active=%r '
    npm run build:idf -- $target
    if ($LASTEXITCODE) { throw "build:idf $target" }
} finally {
    $env:MAKEFLAGS = $null
    $env:NINJA_STATUS = $oldStatus
    $pool.Dispose()
}
npm run compare:idf -- $target
if ($LASTEXITCODE) { throw "compare:idf $target" }
```

## 构建与发布

| 脚本 | 说明 |
|------|------|
| `build-all-artifacts.ps1` | 默认归档 ESP-IDF 十环境的合并镜像和清单。用 `-SkipBuild` 复用已验证构建，或用 `-Framework pio` 显式选择 PlatformIO。 |
| `collect-artifacts.ps1` | 旧版复制入口，会覆盖 `all-latest` 的现存文件。正式清单和完整矩阵使用 `build-all-artifacts.ps1`。 |
| `verify-all-builds.ps1` | 旧版仅验证 PlatformIO。默认 ESP-IDF 矩阵使用 `test-all.ps1 -Checks build`。 |
| `deploy-all.ps1` | 旧版 PlatformIO 工厂烧录，可使用缺少 LittleFS 的旧式工厂镜像。已配置设备应走上文的 `deploy.ps1` 同机备份和读回流程。 |
| `fastbee-artifacts.py` | PlatformIO extra script，生成合并固件和发布文件 |
| `platformio_ar_wrapper.py`、`platformio-ar-rename-workaround.py` | Windows/PlatformIO ar 工具兼容处理，供构建流程调用 |
| `build-screen-variant.ps1` | `esp32s3-F16R8` 触控屏档案入口，旧名 `esp32s3-F16R8-screen` 只用于识别历史候选。OSPTek 调用 `scripts/build-osptek-candidate.py`，在隔离副本内更新同名环境，单独核验 SDK、驱动宏、依赖和 IRAM。旧 RGB 任务使用 `-Candidate <名称>-r<N>`，运行 `artifacts/build-<Candidate>.py` 派生构建器；内部固定仓内冻结核心目录 `fastbee-screen-core/` 与候选工程目录 `fastbee-screen-build/`（2026-10-16 由仓外迁入，`.gitignore` 的 `/fastbee-*/` 已覆盖）的 `PLATFORMIO_*` 路径、完全离线模式（`PLATFORMIO_OFFLINE=1`）与 penv 守卫。该目录是独立工具链+冻结 SDK 缓存（体积大、不入 git、须保留），不要用默认 `~/.platformio` 包目录跑该构建。变体要点：`custom_sdkconfig`（XIP from PSRAM、`LCD_RGB_ISR_IRAM_SAFE` 等）要求独立 SDK 编译，SDK 已重编一次并冻结，每轮候选只重编应用层；若冻结目录丢失，须按 pioarduino 55.03.38 / esp-idf v5.5.4 重新安装全部工具包并重走 SDK 重编与基线重验证（r14 基线哈希断言见 `artifacts/rgb-xip40-v12-revalidated-r14.json`）。历史 RGB 候选派生 `artifacts/platformio-<Candidate>.ini`（`extends = env:esp32s3-F16R8` 并追加 RGB 宏，须与 canonical 环境新增宏保持同步）与 `artifacts/build-<Candidate>.py`（冻结校验 + 源码镜像 + IRAM 符号证据 + 产物归档），构建报告为 `artifacts/<Candidate>-build.json`；重跑前把上一轮的 `build.json/.log` 移入本轮证据目录，不覆盖不删除。历史板卡说明与验收记录见 `docs/waveshare-esp32s3-touch-lcd4/` 删除前的 git 记录 |

## Web 资源处理

`data/www/assets/logo.png` 和 `data/www/assets/favicon.ico` 是受 Git 跟踪的源资产，属于 `data/www` 生成目录中的例外。隔离构建或复制源码时必须保留这两个文件；发布前还应校验页面图片引用与资源清单对应，避免登录页和侧边栏出现图片 404。

| 脚本 | 说明 |
|------|------|
| `build-app-bundle.js`、`build-admin-bundle.js`、`build-web-modules.js` | 从 `web-src` 生成 Web 模块；HTML/JS/CSS 源文件仍只在 `web-src` 维护 |
| `build-web-assets.js` | 生成完整的 gzip-only `data/www` 发布资源，不组装或上传 LittleFS staging |
| `gzip-www.js` | 压缩 Web 静态资源并组装 LittleFS staging；`data/www` 和 staging 中的 HTML/JS/CSS 仅保留 `.gz`，默认不访问设备，只有显式传入 `--upload --env=<环境>` 才烧录。`FASTBEE_DATA_SOURCE_DIR` 指定 LittleFS 输入数据源（替代仓库 `data/` 的非 Web 输入，如空规则、空密码等定制配置；`www/` 始终由 `web-src` 重新生成，不从该目录读取）；`--stage-dir`/`PLATFORMIO_DATA_DIR` 只控制 staging 输出目录，不改变输入源 |
| `generate-sw-manifest.js` | 生成 Service Worker 资源清单 |
| `minify-js.js` | 轻量 JS 压缩器 |
| `validate-i18n.js` | 校验中英文 i18n 键完整性 |
| `validate-config-defaults.js` | 校验默认外设模板、执行规则和环境编译裁剪后的引用安全性 |
| `web-smoke-test.js` | 校验生成后的 Web 资源引用和启动资源 |
| `test-gzip-www-contract.js` | 校验 `web-src` HTML 与发布 gzip 一一对应，并确保发布目录和 LittleFS staging 不含原始 HTML/JS/CSS |
| `web-profile.js` | 统一 Web 按目标实际编译能力生成资源；运行时可选菜单按功能的 `active` 状态显示 |
| `web-asset-report.js` | 统一 Web 资源体积报告；`--source` 查看源文件体积，`--json` 输出 JSON |

## 维护诊断

| 脚本 | 说明 |
|------|------|
| `check-utf8-text.js` | 检查文本文件 UTF-8、BOM 和替换字符 |
| `validate-mqtt-ntp-lifecycle.js` | 校验启动 NTP 同步事件和 MQTT 启用后的自动连接状态链路 |
| `kill-stale-processes.py` | 补齐工具链 PATH、应用 C6 OneWire 兼容补丁并诊断当前构建目录的锁定文件；不自动终止进程 |
| `serial-diagnostics.py` | 串口日志抓取和可选硬复位诊断，替代旧的串口嗅探脚本 |
| `test-http-device-latency.mjs` | 不登录、不改配置，串行读取健康状态、小页面、CSS 和能力接口，区分 TCP 连接、首字节和正文耗时；`--url=http://<device-ip> --rounds=3 --gap=1500 --output=artifacts/http-latency.json`。健康快照不能替代串口对瞬时内存压力的观测 |
| `read-device-flash-safe.py` | 仅读取完整 Flash；针对串口丢包使用单帧窗口，校验两次 MD5 后才保存，拒绝覆盖已有备份 |
| `extract-device-flash.py` | 从完整备份验证分区并提取 LittleFS，保留原配置用于部署；不会格式化备份或覆盖已有提取目录 |

面板实测脚本从 `FASTBEE_USERNAME` / `FASTBEE_PASSWORD` 读取凭据，默认沿用开发测试账号。显式传入 `--exercise-config` 才写入相同布局并检查持久化、无效配置拒绝及过期版本 `409`；该模式要求设备已开启开发者模式。报告不保存密码、登录令牌或配置内容。Flash 备份和提取文件可能含有真实网络/API 密钥，应仅保存在私有的 `artifacts` 目录。

### 历史构建归档与清理

用 PowerShell 7.2 或更高版本在仓库根目录运行 [maintain-build-storage.ps1](maintain-build-storage.ps1)。默认预览只读，输出候选路径、文件数和逻辑字节。压缩、硬链接和同时进行的构建都会影响磁盘实际可用量。

```powershell
pwsh -NoProfile -File scripts/maintain-build-storage.ps1
pwsh -NoProfile -File scripts/maintain-build-storage.ps1 -Apply
```

完整执行会等候仓库构建锁，默认最多 120 秒。锁忙时保持现场并改期重试。只处理已退役的独立历史目录可加 `-HistoryOnly`，该模式不访问打包暂存内容。两种执行模式共用独占维护锁，均保留 JSON 报告到 `artifacts/storage-maintenance/`。

| 范围 | 自动处理条件 |
| --- | --- |
| `.pio/fs-staging/` | 仅处理匹配构建编号、至少 14 天未动的独立打包目录。要求有压缩首页、配置与当前出厂文件相同，日志至多含空的 system.log。跳过链接、未知文件及自定义内容。 |
| 2026-10-01 的 R4 迁移缓存 | 原工作区入口已失效且原清单与文件 SHA-256 一致时，按环境归档至少 30 天的 .o、.d 和 SCons 索引。ZIP 写完后读回每个条目并再次核对原文件，确认后删除对应缓存。 |
| 同日 R6 及 2026-10-06 两项 C6 测试 | R6 仅清理已退役构建目录的 SCons 索引。C6 仅清理已核对配置的 build-cache 内匹配散列路径的缓存及索引。保留期均为 30 天。 |
| Windows 上的 `artifacts/*-release/` | 目录和文件均冷置 30 天后，仅对 firmware.elf、firmware.map 尝试 NTFS 原位无损压缩，复核 SHA-256，保留原始路径。 |

R4 的 ZIP 与报告按同一次 UTC 时间戳关联。恢复时先解压到仓库内独立的 `tmp/` 子目录，按原目录的 `<环境>-manifest.json` 逐项核对相对路径和 SHA-256，按需取回，勿覆盖当前构建。中断留下的 `.partial` 文件不可作为已验证归档。索引和散列缓存由后续构建重新生成。脚本不会按年龄删除整个 `artifacts/`、`fastbee-*` 工作区、固件、测试报告或设备备份。

## 已合并的旧脚本

以下历史脚本已经合并到统一入口，不再单独保留：

| 旧脚本 | 替代命令 |
|------|----------|
| `sniff_serial.py` | `python scripts\serial-diagnostics.py <serial-port> --duration 30` |
| `reset_and_sniff.py`、`monitor_s3_reset.py` | `python scripts\serial-diagnostics.py <serial-port> --reset --chip esp32s3 --duration 45` |
| `list_sizes.ps1`、`size_chunks_gz.js`、`size_each_minified.js` | `node scripts\web-asset-report.js` 或 `node scripts\web-asset-report.js --source` |

`*.pyc` 属于 Python 运行时缓存，不应提交；如本地出现可直接删除。
