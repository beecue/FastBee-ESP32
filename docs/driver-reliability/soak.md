# L5 长稳材料离线预检

[校验脚本](../../scripts/driver-hil-soak.js) 在模式 A 中读取已脱敏的本地文件，不连接设备，不启动采集，不修改[验证矩阵](inventory.md)。`preflight=PASS` 只表示输入的完整性与数值检查通过。实物、业务及长稳仍为 `NOT_RUN`。设备核身、授权、原始记录复核和独立验收见[操作手册](hil.md)。

## 复验入口

从仓库根执行。第一行向标准输出打印空白模板，可另存到新的忽略目录。第二行只核对长稳材料，末尾可附来源独立留存的文件 SHA-256。第三行同时核对已填的单驱动 L5 表、操作窗口与长稳材料。

```powershell
node scripts/driver-hil-soak.js --template
node scripts/driver-hil-soak.js tmp/bench01/soak.json
node scripts/driver-hil-plan.js --report tmp/bench01/ADC.json tmp/bench01/soak.json
```

模板每个窗口给出一行采样字段和一行 D6 字段。按时间顺序用每个原始观测填一行，不能把模板行当作计数或成功结果。选择单协议后，同时删除每个样本及恢复段里不适用的协议计数与对应时间键。模板中 `null` 表示未观测，完成时仅允许本文列明的空值。旧版缺少会话和恢复分段的材料不得靠补写成功标志升级。

成功退出码为 0。失败退出码为 1，输出固定原因码，原始值、设备标识和本机路径不回显。`TARGET` 表示没有该型号与应用摘要的匹配证据，`GAP`、`SHORT_WINDOW`、`ORDER` 分别检查间隔、实测跨度、窗口先后，`NO_BUSINESS` 表示业务停滞。保留失败输入与日志，查清原因后从新的窗口重测。不要补点、插值、拼接或把未知值置零。

无设备时可以查看[纯模拟夹具和反例](../../test/unit/test_driver_hil_soak.cjs)。持有仓库锁后，可在专项回归中执行 `node --test test/unit/test_driver_hil_soak.cjs`。样本只在测试内构造，模拟使用的时间、计数和摘要不能写入现场材料。R0 用例仅验证资源判据，不授予任何构建证据。

## 先固定验收条件

1. 按[验收卡](acceptance.md)选驱动、实例、通道和独立反馈手段。记录板级修订、镜像、配置、功能意图、期望菜单、任务、队列、规则、对端及负载周期。协议按实际业务选 MQTT、Modbus 或两者。将采样间隔、证据有效期、最大业务静默时间、队列上限和超时一起纳入预先冻结的负载清单，保存其摘要。完成台架表的范围字段后，用 `node scripts/driver-hil-plan.js --scope tmp/bench01/ADC.json` 取得本次会话的 `scopeSha256`。
2. 已获相应授权的现场流程沿用[8 小时 Web 与 24/72 小时监测](../../scripts/README.md#8-小时-web-功能验收)。每阶段使用独立运行目录和连续观察窗口，先 8 小时，再 24 小时，最后 72 小时。Web 监测包含登录与注销，须按实际操作范围取得许可。正常负载、故障注入分开。不可为补足采样而并发占用串口或重复触发输出。
3. 每一阶段保留原始报告、实际进程退出码、采样日志及独立的规则、通信、测量记录。分别生成来源清单，列出文件摘要、采集方式与范围。每份清单单独取 SHA-256。独立复核人要按清单回查原始日志。脚本不跟随输入中的路径，无法证明自报的数字、筛选后的样本和摘要真实。

## 数据约定

每个长稳文件对应一个匿名实例。用 UTF-8 JSON，最多 32 MiB，拒绝重复键、未知字段和超 16 层嵌套。摘要为非全零的 64 位小写十六进制串。时间戳均为 Unix 整数毫秒，单调时间按采集进程原点另记。不得包含实际 MAC、地址、用户凭据、认证记录或原始配置。

顶层固定为 `identity`、`scopeSha256`、`protocol`、`maxIdleMs`、`maxAgeMs`、`queueTimeoutMs`、`windows` 和 `recovery`。

|字段|取值与来源|
|---|---|
|`identity`|从同一张 L5 表复制完整十键对象。包括匿名 `target`、`chip`、`environment`、`firmwareSha256`、`webSha256`、配置版本字符串 `revision`、`driver`、`instance`、`channel` 和 `loadSha256`。非摘要字段为 1～96 个字母、数字、点、下划线或短横线。|
|`firmwareSha256`|取[已核对的应用收据](inventory-evidence.json)中同环境、同驱动的 `appSha256`。仅有 P4 临时 ELF 时无法进入现场验收。|
|`scopeSha256`|每个正常窗口、每条样本、D6 组、恢复段及三条恢复记录均须与本次 L5 会话一致。单独预检只核对文件内的一致性。必须再用 `--report` 与 L5 台架表、许可及实际范围比对。|
|`protocol`|取 `mqtt`、`modbus` 或 `both`。仅保留所选协议的同名计数。MODBUS_RTU 必须包含 `modbus`。|
|`maxIdleMs`|预先声明的最大可观察业务推进间隔，正整数，不超过最短验收窗 8 小时。应覆盖正常采样开销，不能按故障结果放宽。|
|`maxAgeMs` 和 `queueTimeoutMs`|分别为驱动有效样本的最大年龄、最老待处理项的超时。取该配置的实际正整数毫秒，达到上限即过期。|
|`windows`|依序三项。每项固定 `hours`、`scopeSha256`、`sourceSha256`、匿名 `runId`、`mode`、`report`、`incidents`、正整数 `queueLimit`、`samples` 和 `stack`。时长取 8、24、72，模式统一为 `normal`。同一负载的队列上限不得在中途调整。|
|`recovery`|仅存独立授权的 E 窗口。四个窗口的运行编号不能重复。`sourceSha256` 分别取四份来源清单及三条恢复记录的文件摘要，七项不得复用。|

### 对接现有报告

只提取下列字段。原报告中未提供的信息应由独立日志补证，不得仅把 `summary.json` 或 `fleet-stability-verdict.json` 改名导入。

|节点|字段与准入条件|
|---|---|
|三份 `report`|使用窗口的 `runId`。起止时间 `startedAtMs`、`finishedAtMs` 取监测进程记录，`durationHoursActual` 为单调钟实测小时，`durationHoursWallClock` 为墙钟小时。两者保留毫秒精度。调度间隔 `intervalSeconds` 和尝试次数 `cycles` 必须来自实际运行，不能用计划时长和成功样本数反推。|
|8 小时 `report`|从浏览器最终 verdict 取 `ok=true`、`finalReport=true`、`snapshot=false`、`minDurationHours=8`。从运行元数据取 `cycleTimeoutMs`，从执行记录取 `exitCode=0`。从预先确认的菜单契约取 `expectedMenus`，须包含 dashboard、device 且无重复。|
|24 和 72 小时 `report`|从只读监测 summary 取 `status=completed`、`readOnly=true`、`durationHoursRequested`、`durationComplete=true`、`coverageComplete=true`、`resumeCount=0`、`cycles` 与 `exitCode=0`。周期数必须与样本数相等。|
|`incidents`|每阶段逐项汇总 `errors`、`retries`、`skipped`、`resets`、`watchdog`、`oom`、`leak`、`noMemory`、`webGuard503`、`truncated`、`queueDrops` 和 `missingFeedback`。任一非零或缺项均阻断。必须复核原始明细中的失败及重试。|
|`samples[]` 和 `stack[]` 的公共字段|每条保留 `runId`、`scopeSha256`、从 1 连续递增的 `cycle`、同一进程固定的毫秒纪元 `clockOrigin`、进程内单调毫秒 `sampleMs`、墙钟 `sampleWallMs`、本次启动的匿名 `bootId` 和 `identitySha256`。摘要取 identity 按键名字典序排列后无空白的 JSON UTF-8 字节，可调用 `identityDigest(identity)`。应在原始采样时绑定身份，导入时不得用最终版本替换历史身份。|
|`samples[]` 的其余字段|递增的 `uptimeMs`、内部 8 位 DRAM 空闲量 `dram8Free` 与最大连续块 `dram8Largest`、`psramFree`、`queueDepth`、完整正文耗时 `latencyMs`、`failures=0`、`faultInjected=false`，以及下述业务计数。多端点取该周期最慢的完整成功请求，原监测器的单端点结果仍须全部合格。|
|仅 8 小时样本追加|状态探针三阶段齐全，`beforeComplete=true`。活动末取 `activeFree`、`activeLargest`，冷却后取 `dram8Free`、`dram8Largest`。逐项比对期望菜单后记录 `menusPassed` 和最慢的 `menuLatencyMs`。|
|业务计数|累计成功的 `driverUpdates`、`rulesExecuted`、`physicalFeedback` 及所选 `mqtt`、`modbus`。分别核对有效采样或执行、实际规则、独立仪表或现场记录、平台已收到的业务消息、Modbus 有效数据。单次请求受理、心跳、读回均不能替代实测。每项计数不得回退，首尾必须增加，期间不得超过 `maxIdleMs` 无进展。|
|`observedAt`|对象的键与业务计数相同，值为每类成功事件最近一次实际发生的墙钟毫秒，计数尚为零时取 `null`。计数不变时不能更新时间，增加时必须观察到上次采样之后的新事件。所有计数均核对静默时间，驱动另查 `maxAgeMs`。|
|队列|聚焦预先指定的同一队列。累计 `queueIn` 减累计 `queueOut` 必须等于 `queueDepth`，两计数不得回退。`oldestQueuedAtMs` 为当前最老待处理项的入队时刻，队列为空时取 `null`。无出队时不可刷新最老时间，超时、掉队、溢出或收尾积压均须复核。|
|`stack[]` 的其余字段|逐组记录完整 D6 的 `minimumBytes`、`d6Flags` 与 `complete`。门槛为最低水位至少 512 B、标志零、完整组。保留逐任务原始明细，参照 [D6 离线复核](../../scripts/review-d6-window.py)。短串口片段不能填补连续组。|

空表预登记时先核算能否容纳最少样本。每段按计划间隔计算的最低 90% 覆盖量，以及按最大业务静默时间计算的最少首尾观测数，均不得超过 25,000。举例来说，72 小时每 5 秒一次，即使只计 90% 也需要 46,656 条。此时 `--scope` 以 `SOAK_PLAN` 拒绝。须在试验前解决采集能力与业务要求的冲突，不能事后删点、放宽要求或拆成多段。

队列部分出队后，如果累计出队数仍小于上个周期的累计入队数，至少还有一条旧任务。此时最老入队时间不能晚于上次观测。只检查队列长度和出队计数会漏掉长期滞留的旧任务。

### 恢复证据

使用独立 E 窗口，可以在 Web 前、两阶段间或全部结束后。与任何正常监测、任务栈窗口都不能重叠。窗口间停顿不计入时长，不跨窗口补样。记录 `mode=E`、`runId`、`scopeSha256`、`sourceSha256`、`identitySha256`、`lossObserved=true`、`replayed=false`，以及恢复后各项业务计数的实际增量。

预先在 L5 台架表的 `soakPlan.maxRecoveryMs` 固定恢复时限，长稳文件的 `recovery.maxRecoveryMs` 须与之相等。用独立记录确认故障条件实际解除的时刻 `recovery.clearedWallMs`，两个字段均为正整数毫秒。这是 L5 单独的故障窗口，不复用 L4 时间或时限。必须满足 `beforeWallMs < faultWallMs < clearedWallMs < recoveredWallMs`，并且 `recoveredWallMs - clearedWallMs <= maxRecoveryMs`。时限从实际解除起算，刚好到期可以接受，超时按 `RECOVERY_TIMEOUT` 阻断。

三条对照记录均保留该窗口的运行编号、身份及范围摘要，另附各自的 `sourceSha256`、`sampleWallMs`、`valueValid`、业务计数与 `observedAt`。用独立观察端累计相同实例的成功事件，设备重启也不能重置观察端计数。

1. `before` 对应 `beforeWallMs`。先确认正常链路已有新鲜的有效样本、规则、通信与实测反馈，所有成功计数为正。到故障点时基线样本仍须在有效期内，业务反馈也不能已经静默超时。
2. `fault` 对应 `faultWallMs`。在隔离的故障点确认该路径丢失，`valueValid=false`，`observedAt=null`，成功计数与紧邻故障前相同。保留其他链路的独立采样，不能混入当前实例。
3. `after` 对应 `recoveredWallMs`。与 `before` 同样要求 `valueValid=true`，各项 `observedAt` 必须严格晚于 `clearedWallMs` 且不晚于 `recoveredWallMs`。解除时刻及之前的缓存或迟到消息不能作为新事件。逐项以恢复后累计数减去故障点累计数，须为正且与记录的增量一致。未知输出不得重发。

### 核对资源与连续性

- 每组数组最多 25,000 条。两种时钟首末跨度各自达到目标，报告实际时长须覆盖采样，不能用首尾休眠凑时长。墙钟与单调钟原点换算、运行时长与设备 uptime 增量若相差一个完整采样周期或更多，则该段无法证明连续。拒绝倒退、编号跳变、进程更换、重启及未来样本。
- 按[已有采样覆盖算法](../../scripts/lib/soak-evidence.mjs)，采样条数须等于尝试次数，并至少达到两种实测时长中较长者除以计划间隔的 90%，向上取整。首尾及中间间隙不得超过 90 秒与三倍计划间隔中的较大值，同时受原监测器的间隙上限约束。以 Web 间隔 180 秒、周期超时 420 秒和只读间隔 60 秒为例，综合间隙上限分别为 540 秒和 180 秒。间隔变化按实际来源重算。
- D6 两种时钟的相邻组间隔均为 300～600 秒，首尾与业务窗口各相差不超过 600 秒。使用报告与 D6 的最早起点和最晚终点检查窗口重叠。
- 内存单位为字节。R0 的 `psramFree` 必须为 `null`，有 PSRAM 的档案必须提供实际值。应用[发布阈值](../../scripts/device-stability-thresholds.json)，分别核对最低值、首末下降量、首尾各 20% 样本的中位数下降量和 P95。队列不能超限，收尾不得积压多于开始时。显式泄漏记录无论是否触碰下限均阻断。
- 另按[浏览器门禁](../../test/browser/fleet-stability-monitor.mjs)复核活动期内部空闲量至少 20,480 B、最大块至少 4,096 B，冷却后两项趋势下降不超过 20,000 B 和 12,000 B，探针与菜单 P95 上限分别为 5,000 和 7,000 ms。独立预检只覆盖已汇总的证据，原始浏览器门禁、身份及部署回读仍须保留。
