# 外设实物验证操作手册

## 先离线准备

[57 张验收卡](acceptance.md)按台架分组，每项列出候选环境、主件编号、台架准备、激励、实测、故障、隔离、恢复、业务、长稳及停止判据。先按[采购清单](purchase.md)核对主要物料与配套编号。用户手里的板卡、可借仪表及实际库存都要现场核对。卡上的环境只证明有对应的构建记录，不决定接线和刷写。缺少应用证据的 P4 板只做准备。

仓库根目录用 Node.js 20+ 和 Python 3.11。在独立工作区或按仓库约定持锁执行。当前批次公共回归由主协调安排。下列命令全部走本地文件，不会发起设备请求。运行编号每次更换。PowerShell 7 下重定向 JSON 使用 UTF-8，Windows PowerShell 5.1 请用 `Set-Content -Encoding UTF8`，不要让 JSON 保存成 UTF-16。

```powershell
npm run --silent test:hardware:inventory
npm run --silent test:hardware:plan -- SERVO
npm run --silent test:hardware:kit -- bench-prep-001
node scripts/driver-hil-plan.js --form ADC 3 > tmp/adc-l3.json
node scripts/driver-hil-soak.js --template > tmp/soak-blank.json
python -B scripts/driver-purchase.py
```

`kit` 在 `artifacts/driver-reliability/bench-prep-001/` 新建 `plan.json`、`soak-template.json` 与 57 项驱动的 171 张 v2 空表。`L3/` 和 `L4/` 分别放对应等级，顶层保留 `<驱动 ID>.json` 作为 L5 表。旧版表单与旧模拟结果单独存档，不能补填为 v2 证据。运行编号后加一个驱动 ID 可只导出该项。已有目录直接拒绝，禁止复用旧材料冒充本轮结果。`--form` 可选 3、4、5。所有表默认 `NOT_RUN`，不预填实测固件、授权或结果。计划中的 `applications` 提供可比对的目标、板级范围和应用 SHA-256。换用另一组已验应用时，须同步核对芯片、板级档案、容量、固件及 Web，禁止只改环境字符串。

### 不接设备复现一次

```powershell
npm run --silent test:hardware:demo -- adc-demo-001
$demo = 'artifacts/driver-reliability/adc-demo-001'
npm run --silent test:hardware:report -- "$demo/simulation-ADC.json" "$demo/simulation-soak.json"
```

示例只在[测试夹具](../../test/unit/driver_hil_fixture.cjs)构造 ADC 的虚拟测量点、三段时钟和恢复记录，秒级执行。报告必须含 `origin=SIMULATION`、`preflight=PASS`，实物、业务及长稳为 `NOT_RUN`。不能把示例改名后交给现场验收。复核脚本使用 `npm run test:hardware:offline`，另有 `python -B -m unittest discover -s test/unit -p "test_driver_hil*.py" -v`，含采购及通道轨迹回归。

## 开台前

按[采购表](purchase.md)的编号核物料，按[驱动清单](inventory.md)核对型号、接口和运行时开关。先给每个样品贴标签，记录板卡修订、芯片、Flash/PSRAM、驱动丝印、原理图版本、总线电平、上拉、外部电源限流值和测点。未查清的项保留待确认。不要用历史串口号、IP、扫描应答或购买链接代替这些事实。

对照板级档案和实测引脚，排除启动绑带、Flash、PSRAM、USB、屏幕专用线和控制台。C3 保留 GPIO18/19。断电布线，先断开输出负载，测电源、地、接口空载电平，再接信号。不同隔离域按模块资料接线。发现过流、发热、复位、身份变化、错误方向或未知输出，立即按台架预案切断负载供电，冻结本轮，留存故障前后记录。未获授权不要对设备试探、复位或自动恢复输出。

## 安全模式

|模式|入口和许可|停止与恢复|
|---|---|---|
|A 离线|仓库根目录运行 `npm run test:drivers` 与 `npm run test:drivers:mock`。前者验清单、收据、验收卡、证据、长稳和只读防护，后者按目录运行 C++/Python 主机夹具，自带锁。离线浏览器另按仓库约定加锁。|缺依赖先补齐，失败或跳过保留日志，修复后新开目录复验。|
|B 只读|经设备负责人确认当前 STA、MAC、芯片、时间窗口与单次读取权限后运行下方命令。只取系统身份和状态。|拒绝重定向、身份错配、超时、非成功状态、截断正文及超过 64 KiB 的响应。五秒或授权到期即终止，取较早者，不重试。重新核身后再申请下一次读取。|
|C 配置|独立书面授权目标、配置差异与恢复范围。使用既有设备管理页导出同机完整备份，在离线环境校验备份可读、revision 和差异后，只提交测试项。|读回实际参数，检查旧规则引用与有效态。回滚也按同机授权和差异执行。不得刷机替代回滚。|
|D 动作|逐项授权动作、幅度、时长、次数、观察人和急停。先空载，后低压替代负载，最后再考虑真负载。|失联或结果 UNKNOWN 时只读核对，不重发。记录命令、输出实测、机械位置三份证据。|
|E 故障|单独授权故障、隔离范围、上限和恢复预案。先做 A 的 NACK、短帧、CRC、OOM、过期和冲突模拟。|正常负载证据到此结束。故障窗口独立计时，恢复后重新核验设备、配置、采样和非故障外设。|

程序不提供 C/D/E 写入通道。诊断命令默认仅打印说明。B 的输入放在忽略的 tmp/ 下，按下列结构建立私有文件，示例不能直接执行。字段 chip 必须与设备上报的 chipModel 完全一致，authorized 只记录已有授权。请勿填写认证信息。只支持可信隔离局域网的私有 IPv4，设备要求登录时停止，使用现有受控浏览器核验。

```json
{"mode":"B","authorized":false,"operation":"identity","ip":"","mac":"","chip":"","fromMs":null,"untilMs":null}
```

```powershell
npm run test:hardware:plan
# 仅在获得对应读取权限后使用；命令内置共享锁
node scripts/driver-hil.js --readonly tmp/hil-private.json
```

`fromMs`、`untilMs` 是本次单读授权的 UTC Unix 整数毫秒，含起点、不含终点。可另填 `firmwareVersion` 限定固件版本。脚本取得共享锁后再次核对许可窗口，只请求 GET /api/system/info，收到完整响应时复核窗口和身份。重复键、无效 UTF-8、重定向、长度不符、版本不符均拒绝。保存脱敏 JSON 与退出码，成功项仅含芯片、固件版本、空闲堆、运行时长和核验时间。版本号不替代镜像摘要。配置摘要、功能、采样和业务另用[现有巡检及监测入口](../../scripts/README.md)按授权采集。设备清单和原始日志不提交。每次创建新的 artifacts/driver-reliability/运行编号/，记录输入哈希、目标匿名编号、配置版本、预期负载、开始结束时间、操作人、各步退出码、失败码和回读。日志只留允许字段，禁止原始配置、会话和配对资料。

## 分台接线与验收

|顺序|目标与准备|验证方法和独立判据|
|---|---|---|
|1 基础台|现有经典 ESP32，H01–05。按板图选空闲 GPIO、ADC 和芯片实际提供的 DAC。先用万用表验证分压，LED 串限流电阻。|按键低高各采样，核对边沿计数和去抖。分压低中高三点与表读数比对，容差按仪表和前端规格预先登记。断读不得记为零。输出须 D，PWM 用逻辑分析仪测频率及占空比。|
|2 温湿度与显示|核实 S3 触屏档案后用现有探头，或用 C6 空闲总线。H06 单独数据线上拉，H07/H08 SDA 对 SDA、SCL 对 SCL，核对并联上拉及地址。|单件先行，再让两个地址共享总线。对照温度计、实物屏和样本时间。LCD1602 按背包跳线显式指定地址，0 不初始化。禁止把 OLED 的 0x3C 当成已知字符屏。|
|3 存储和串口|S3 通用板 H09–12，SPI 同名信号和独立 CS。UART TX/RX 交叉接收发器逻辑端，RS485 差分端按两端原厂定义匹配。|空白卡写入需 C，回读摘要、卸载重挂。隔离 PC 从站提供已知寄存器，核站号、功能码、字序、缩放、有符号边界和 CRC。再比较规则结果、MQTT 消息和 Web。真实仪表必须换用该型号寄存器表。|
|4 联动与运动|B 批次，空载固定舵机，独立限流电源、机械限位、急停。确认驱动使能极性、行程、方向与参考位置。|先测无负载引脚波形。D 下单次角度、停止、释放，对照指令和实测位置。raw duty 为 0 时停止脉冲，非零不得超配置脉宽。TRAVEL_REFERENCE_REQUIRED 必须停止。|
|5 多媒体|OSPTek 档案单独验证触摸和音频。P4+C5 核对排线、传感器及板修订，7B 与 7B-C 分开。|核四角与中心、旋转和唤醒，独立验证录放许可。摄像头核帧尺寸、颜色、时序、归还和停止后内存。检测结果仅形成草案，不联动真实输出。|

L3 要求目标链接与离线验证基础上，有独立实物观测。L4 在同一配置继续完成 Web 保存重开、API 回读、采样、规则、协议对端和恢复。明确记录 accepted、persisted、readback、observed、physicalConfirmed。若某步不适用，须附原因并人工审核，不能以空步骤自动晋级。L5 需要同一硬件和负载的连续长测。将收据连同可复核日志和输入摘要交给清单校验器，禁止直接改等级。

## 如何填写和预检现场记录

### 先登记，再开始采集

1. **核身份。** 另存一张 `version=2` 新表，保留 `level` 和 `caseSha256`。已核身、已获授权的现场采集用 `origin=FIELD`，模拟用 `SIMULATION`。登记匿名场次 `session`、板级档案 `board`、修订 `boardRevision`、原配置 `baselineSha256` 和本次测试有效配置 `configSha256`。原配置与恢复后的配置必须按同一规则导出和摘要。记录并核对原规则引用、功能开关及非测试项。
2. **定对象。** `identity` 包含匿名台架 `target`、芯片 `chip`、环境 `environment`、应用及 Web 的 `firmwareSha256` 和 `webSha256`、配置版本 `revision`、驱动 ID、样品 `instance`、通道 `channel` 和负载清单 `loadSha256`。摘要用 64 位小写十六进制 SHA-256，拒绝全零。代号限字母、数字、点、短横线或下划线，最长 96 字符。真实身份仅在本机保管。
3. **核权限。** 在 `permissions` 逐项填 `fromMs`、`untilMs` 和不同授权单的 `authorizationSha256`。时间统一为 UTC Unix 整数毫秒，含起点、不含终点。审批单列明对象、动作、幅度、次数、看护、急停和恢复范围。摘要不能代替授权。D 另填 `action.maxCommands`。L4、L5 另填 `fault.maxRecoveryMs` 与预期结果 `fault.expected`，按卡片判据在 `REJECTED`、`UNAVAILABLE`、`TIMEOUT`、`SUPPRESSED`、`SAFE_STOP`、`DEGRADED` 中选一项。
4. **定测量条件。** 在 `measurement` 填量纲 `unit`、判据与校准记录摘要 `criteriaSha256`、绝对误差 `tolerance`，`points` 先登记 2～128 个 `[参考值,null]`。参考极差须大于两倍容差。二态可用 0、1，容差为 0。按卡片选电压、像素、时序或次数等可复核指标。每个通道单独留证，失败项也须保留。
5. **定长稳条件。** 仅 L5 填 `soakPlan`。从同一负载清单录入 `protocol`、`maxIdleMs`、`maxAgeMs`、`queueTimeoutMs` 和 `queueLimit`。`intervalSeconds` 依次填 8、24、72 小时的计划间隔，`cycleTimeoutMs` 与 `expectedMenus` 来自 8 小时 Web 方案。独立 E 窗口的 `maxRecoveryMs` 与前一轮 L4 故障时限分开登记。字段和单位见[长稳手册](soak.md)。
6. **绑定范围。** 用 `node scripts/driver-hil-plan.js --scope tmp/adc-l3.json` 取得 `scopeSha256`，在采集时绑定每个记录源。上述条件或卡片改变后必须重开场次。不要事后统一补戳。

### 分级记录和停止条件

|阶段|记录、核对与阻断条件|
|---|---|
|逐步凭证|按 `steps` 顺序记录 `atMs`、`scopeSha256`、`artifactSha256` 与实际结果。时间须严格递增且处于该步许可内。只接受有独立凭证的 `PASS`。同一日志内不同事件分别取证。缺项、换机、重启、权限失效或结果不明时停止，留存现场。|
|L3 实测|先留存同机备份和差异，核对编译、使能、在场、初始化与观测。实测后只填 `points` 的第二列，每一对都要在预先约定的容差内。独立保留原图、波形、仪表或对端记录。命令受理和物理确认分开取证。|
|D 动作|应用差异前先确认负载隔离、保护和急停。`commandCount` 为正且不超过上限。`unknownCount`、`unauthorizedCount`、`replayCount` 均须为零。结果不明时只读核对，不自动重发。|
|L4 业务|核 Web 保存重开、受理、持久化、回读、API、规则和协议对端。通过 `fault → isolation → cleared → recovery → postRecovery` 分别记录故障、隔离、解除、恢复和新的业务反馈。`fault.observed` 必须符合预期，`peerFailures`、`unexpectedOutputs`、`staleReplays` 均须为零。|
|L4 对照|`beforeEventMs` 从本次物理确认起至故障前。`afterEventMs` 必须晚于解除，且不晚于 `postRecovery`。`beforeEventSha256`、`afterEventSha256` 分别取两个独立事件。解除到恢复步骤和新业务事件两者中较晚者的时间不能超过 `fault.maxRecoveryMs`。|
|L5 连续窗口|在 `postRecovery` 后、`safeStop` 前安排三段正常窗口和单独 E 窗口，核对同一 `scopeSha256`、`identity` 和全部预登记条件。8 小时 Web 登录与退出另需 C 许可。`soakSha256` 取长稳 JSON 原始字节摘要。四段来源清单和三条恢复记录均不得复用先前凭证。|
|结束|安全停止，按同机授权恢复，核对 `restoredSha256` 与 `baselineSha256` 相同。变更无法回退时保留差异和失败证据，禁止把旧配置摘要抄成恢复结果。|

预检仅核对所交记录，仍须人工核实原始凭证、授权和物理因果。不能满足的项目保留未验。

```powershell
node scripts/driver-hil-plan.js --report tmp/adc-l3.json
node scripts/driver-hil-plan.js --report tmp/adc-l5.json tmp/adc-soak.json
```

退出码 0 表示所交材料通过离线预检，1 表示拒绝。报告只输出固定字段与摘要。`APPLICATION_REQUIRED` 先核匹配的应用及板级范围，`CASE_DRIFT` 重核测试方案，`STEP_*` 和 `TIMELINE_*` 核独立记录、时序和权限，`ISOLATION` 与 `RECOVERY_BUDGET` 核对连带故障和恢复耗时，`SOAK_IDENTITY`、`SOAK_SESSION`、`SOAK_PLAN_DRIFT` 分别核对身份、场次及计划。不得通过放宽上限、修改证据时间或覆盖旧日志求通过。

### 人工复核后的登记边界

工具不会把预检直接写入矩阵。审核人在本机核实实物、权限、原始凭证和全部适用步骤后，才可制作脱敏材料包。每项驱动取同一场次的完整等级链，不能跨设备、配置或场次拼接。材料包 `docs/driver-reliability/field/<匿名编号>.json` 仅含 `packet`、`preflight` 和单独的人工复核记录摘要 `reviewSha256`。前两项为已审表和工具原样输出。复核摘要必须独立，不能复用授权、步骤、原始来源、包或报告摘要。L5 另需同名 `.soak.json` 脱敏数值文件供重复计算，严禁在此存放凭据、实际身份或原始私有日志。清除敏感内容后仍不适宜提供的证据保持本地待审。

在[登记表](inventory-evidence.json)按顺序加入 `physical`、`business`、`longTerm`，止于已审等级。每条限定一个驱动，复用匹配应用的 `target`、`board`、`configuration`、`inputs`、`inputSha256`。同一组使用相同的 `scopeSha256`、材料包 `log` 和按 LF 正规化的 `logSha256`，另录实际日期、命令、退出码及[各阶段检查项](../../scripts/driver-inventory.js)。旧场次归档，不把重复阶段同时列为有效。先复核再生成矩阵，另执行门禁。模拟包、缺失材料、仅有布尔检查项或 P4 临时 ELF 均不满足条件。

## 后续长期验证

本轮不启动。先按 [scripts/README](../../scripts/README.md) 生成当次 live fleet，确认串口、MAC、芯片、预期菜单和业务负载。复用同一把锁，按现有流程先 8 小时 Web，再分开执行 24 和 72 小时。示例仅适用于已获串口、HTTP 和监测授权的时段。

```powershell
. ./scripts/firmware-build-lock.ps1
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $PWD.Path -Label driver-soak
try {
    $out = 'artifacts/driver-reliability/soak-' + (Get-Date -Format yyyyMMdd-HHmmss)
    powershell -NoProfile -ExecutionPolicy Bypass -File scripts/long-term-device-monitor.ps1 -PinIdentity -FleetFile tmp/live-fleet.json -DurationHours 24 -IntervalSeconds 60 -HttpTimeoutSec 10 -SerialSeconds 8 -OutputDir $out
    if ($LASTEXITCODE -ne 0) { throw 'Monitor failed' }
} finally { Exit-FastBeeFirmwareBuildLock -Handle $handle }
```

监测器之外同步留存 MQTT/Modbus 对端样本、规则执行与现场反馈，复查任务栈、内部 DRAM、最大连续块、PSRAM、积压、看门狗和重启趋势。按[既有门槛](../../scripts/device-stability-thresholds.json)和[稳定性契约](../generic-resource-stability-contract.md)判定。任一非预期失败、无内存降级、WebGuard 503、截断、中断、拼接或样本不足均不得通过。

## 连续采样报告

在现有受控采集器导出时只保留下列字段，按时间排序。不得把原始配置或凭据交给报告工具。使用 `python scripts/driver-hil-report.py tmp/trace.json`（Python 3.11）离线读取单一 JSON，输出一行报告和退出码。输入最多 4 MiB、4096 点。该入口只分析证据，不请求网络、不认定实物或长期通过。

- 根对象只含 `plan`、`records`。`mode` 为 A 模拟、B 授权只读、E 单独授权的故障窗口。计划与每条记录重复 `target`、`chip`、`firmwareSha256`、`webSha256`、`revision`、`driver`、`instance`、`channel`。B、E 再绑定同一 `bootId`、`scopeSha256`，核对该驱动的应用收据和芯片。
- 计划填整数 `count`、`minIntervalMs`、`maxGapMs`、`maxAgeMs`、`minHeap`、`minBlock`，数值 `min`、`max`、`minChange`。B、E 不能低于对应板型的发布内存门槛。`maxAgeMs` 在整个窗口内固定，旧 A 样例缺该项时采用首条上限。静态输入可设 `minChange=0`，变化试验预设正阈值。
- 记录填写布尔 `compiled`、`enabled`、`present`、`initialized`、`valueValid`，数字 `uptimeMs`、`sampledAtMs`、`maxAgeMs`、`heapFree`、`largestBlock`、`value`。时间为同一次开机的单调毫秒，不能混入表单 UTC 时间。有效样本时间必须推进且年龄严格小于上限，合法零值可以通过。
- E 计划另填 `maxRecoveryMs` 和 `recoverySamples`。故障前先有有效样本。故障记录须 `expectedFault=true`、`valueValid=false`、`value=null`，无采样时 `sampledAtMs=null`。保留真实在场和初始化状态。故障解除后首条成功记录另填 `clearedAtMs`，须晚于末次无效观测且早于新采样。该条 `uptimeMs` 减去解除时刻不得超过预算，随后含该条须连续取得约定数量的新有效样本。缺恢复、再次中断、换启动编号或拼接窗口都拒绝。
- 可运行示例及负例见[轨迹夹具](../../test/unit/test_driver_hil_report.py)。复核报告中的有效样本数、恢复次数、最低空闲堆和最低连续块。报告 PASS 只覆盖该通道窗口，不能由变化幅度推定校准准确或物理因果。
