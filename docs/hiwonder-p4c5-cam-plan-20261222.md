# 方案③ · FastBee 通用 ESP32-P4 监控摄像头执行计划

**第 6 版 · 2026-12-22 · 方案③已审核，M0a 实施中**

采用同一套固件源码，按已验证的板卡组合构建。换板时须核对镜像兼容清单。幻尔 ESP32P4C5-Cam mini 是首块验证板。用户在系统的「外设配置」绑定摄像头，在「摄像头」配置国标通道，在「外设执行」配置事件联动，从 FastBee 视频中心远程查看。

## 1. 评估结论与支持范围

**建议投入原型验证，先验证通用性再决定量产。** P4 有硬件 H.264 编码能力，单路按需直播有实现基础。复用现有配置、规则和 MQTT 的价值在于换板后用户仍能按原来的方式管理传感器和联动。主要风险是不同板子的传感器和协处理器驱动、内部连续内存、无线恢复，以及视频高峰对控制任务的影响。当前仓库尚无 P4 正式目标，不能承诺任意 P4 插上即用。

| 审核项 | 建议决定 |
| --- | --- |
| 首期功能 | 单摄像头、单 IPC 通道、GB28181 按需直播、H.264 纯视频。按需裁剪一个人形检测模型，支持出现、离开、持续有人、持续无人、出现次数达标。初始化失败、采集异常和恢复正常独立于模型。事件可只做本地联动或按项选用 MQTT，均无需配置 SIP |
| 稳定性 | 系统网络及原有控制优先，其次是已布防的检测，再是直播。无观众且未布防时不采集。设备最多一路上行，平台建议每通道最多 3 个播放会话 |
| 通用性 | 业务、外设数据格式、执行规则、国标协议和 Web 共用。板卡差异放在档案、驱动、网络适配和构建配置。换同类板只增加相应差异，新芯片组合须先验证驱动与版本兼容性 |
| 存量影响 | 原十个正式环境默认不编入相机、模型、国标和专属页面。公共代码仍需回归。现场若有 10 台各以 1.5 Mbit/s 同时出流，约需 15 Mbit/s 上行，另计突发和封装，须验证同网旧设备延迟 |
| 投入边界 | 若只能取得封闭演示固件、不能可靠恢复，或必须削弱现有设备的能力才能加入 P4，暂停对应板型。若检测不达标，单独评审纯视频版，不用未验证的识别功能占用通用固件 |

### 必测板卡和声明边界

| 对象 | 主要验证内容 | 当前状态 |
| --- | --- | --- |
| A · 幻尔 P4+C5 | 用户资料 `31148.jpg`、`31150.jpg` 标称 16 MB Flash、32 MB PSRAM、200 万像素、双频 Wi-Fi。核对核心板与底板修订、传感器、排线、C5 链路和实际分区。商品图上的底板 IO13/14 与模块侧 IO47/48 不直接等同 | 首样待验证 |
| B · 另一款 P4+C5 | 选不同厂家且引脚或传感器不同的板，验证替换板卡档案或驱动后可沿用同一套规则、界面和国标行为 | 型号待定 |
| C · P4+其他联网芯片 | 优先选有公开资料的 [ESP32-P4-Function-EV-Board（P4+C6）](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32p4/esp32-p4-function-ev-board/user_guide.html)，核对实物修订和配套摄像头。验证换网络适配后的视频及业务恢复 | 候选待验证 |
| D · 未识别板或不匹配组合 | 使用不符的修订、传感器、协处理器固件、无可用 PSRAM 等输入，验证拒绝错误绑定、保留配置、可诊断 | 负向用例待验证 |

A 可先做样板。**宣称跨板通用前，A、B、C 均须独立通过相同业务用例和各自的稳定性验收。** 仅按实测的板卡修订、传感器、联网芯片及固件版本、内存和功能档位列出支持清单。后续 P4 搭配其他芯片逐项增加清单，P4+C6 的结果不能代替独立 ESP32-C6 的回归。

## 2. 分阶段执行清单

已批准按方案③分阶段实施。M0b 起涉及实物操作的步骤另按授权范围执行。M2 后复审资源和可交付功能，M6 后单独审批发布。各阶段保留输入、命令、退出码、观测结果及未通过原因。

| 阶段 | 实施动作与交付物 | 通过条件 |
| --- | --- | --- |
| M0a 离线核查 | 收集[幻尔资料](https://www.hiwonder.com/products/esp32-p4c5-cam)、B/C 资料、原理图、BSP、传感器及双芯源码/许可、恢复包。核对目标 FastBee 版本、国标版本、传输方式、ZLM 与鉴权能力。列板型差异表、依赖锁定表和缺项 | 至少 A 有可重建的 P4 自定义程序、联网、采集和恢复路径。外接控制器仅通过串口或 I²C 调用的例程不足以证明可移植 |
| M0b 板级验证 | 分板核身、备份、确认原厂功能。重建最小程序并核对主从版本、Flash、PSRAM、分区、传感器 ID、供电、取帧及断线恢复 | 各板先取得原厂基线、最小运行和恢复证据，再进入该板的固件适配。缺板保留待验证 |
| M1 基础固件 | 为每个组合建立独立候选构建，先关相机。验证启动、AP 配网、STA、Web、认证、配置、MQTT/MQTTS、适用的 GPIO、总线、Modbus 和外设执行 | 输出固定构建命令、摘要、分区余量、业务与内存基线。原十环境可按原命令独立构建 |
| M2 资源原型 | 测采集 → 格式转换 → 硬件编码 → 独立解码。再测单独检测、组合、停用和网络恢复，填第 3 节成本表 | 分板确定可用画质及组合能力。仅单项通过就屏蔽并发。基础业务受损时停止扩大范围 |
| M3 通用配置 | 接入板级能力、统一外设类型、资源仲裁、生命周期、配置迁移及回滚。先测关停、冲突、异常恢复，再接视频 | A/B/C 使用相同外设增删改查和逻辑 ID，换板时重绑硬件。关闭后相机资源可回收，原网络和控制正常 |
| M4 国标直播 | 通过 M3 配置接口录入测试参数，在获准租户按第 4 节验证注册、目录、收流、远程播放和停流，分开测试设备上行与观看配额 | 平台可按正确通道点播和回收。缺少平台人数限制时单列差距，不能以设备单流代替人数验收 |
| M5 界面与事件 | 按第 5 节完成通用页面、人员状态判断、周期计数、故障与恢复事件、规则模板和诊断。逐项验证换板联动与 MQTT | 同一份逻辑规则在各支持组合上结果一致。纯视频构建保留设备故障与恢复事件，不带模型或人员事件。保存或刷新不重复生成规则 |
| M6 回归与试运行 | 执行第 6 节矩阵、跨板迁移、同站点和长稳测试，按组合归档 | 逐行给出通过、失败或待验证。未解决的公共回归阻止合入，缺证据的组合不列为支持 |
| M7 发布与回退 | 另行批准后更新构建清单、AGENTS、CI、能力矩阵、测试、合并镜像、烧录选择器及说明。与现有发布链核对版本和摘要 | 可识别板型和主从版本，错板拒绝写入，升级保留配置，恢复经同机实测 |

写板前核对 USB、串口、STA、MAC、芯片身份、实际分区与活动 OTA 槽。先校验同机原程序、联网芯片固件、NVS、身份、网络、规则及非 Web 文件备份。主控和协处理器分别确认写入范围，未授权不覆盖。无可靠恢复手段不写板。

## 3. 通用架构、外设配置和资源控制

### 3.1 哪些代码共用，哪些随板变化

| 层次 | 改动范围与约束 |
| --- | --- |
| 构建与芯片 | 复用[现有混合构建](esp-idf-migration-plan-20261212.md)业务源码。[IDF 入口](../scripts/idf/entry.py)当前检查十个正式目标，[板型解析](../scripts/idf/build.py)需补 P4 候选路径。独立锁定 SDK、组件、分区和 Web 输出。显式核对 [ChipConfig](../include/core/ChipConfig.h)、[内部原子操作](../include/core/InternalAtomicWord.h)、[资源档案](../include/core/ResourceProfile.h)，不落入经典 ESP32 默认分支，不删除编译保护 |
| 板卡与电路 | 沿用[硬件档案契约](hardware-profile-contract.md)的 `profileId + revision`、`runtimeProfileKey`、插槽和驱动版本。由 [BoardProfile](../src/core/BoardProfile.cpp) 与[板卡目录](../src/network/BoardProfileCatalog.cpp)给出相机接口、时钟、供电、复位、总线、联网芯片、USB、启动脚和保留资源。板级常量只放在相应档案或驱动。现有档案的槽位类型和 GPIO 范围须先检查，P4 专用资源另由板级策略描述，不强行套用旧传感器类型 |
| 联网 | 通过 [INetworkAdapter](../include/core/interfaces/INetworkAdapter.h) 与 [NetworkManager](../src/network/NetworkManager.cpp)复用配网和连通状态。核对 [ESP-Hosted](https://docs.espressif.com/projects/esp-techpedia/en/latest/esp-friends/solution-introduction/multimedia/application-solution/esp-hosted-mcu.html) 主从版本、物理总线、复位、带宽和重连。相兼容的 C5/C6 共用适配器，不同链路增加对应实现。视频层只接收网络状态变化 |
| 采集与媒体 | 优先评估 [esp_video](https://components.espressif.com/components/espressif/esp_video) 与 [esp_h264](https://components.espressif.com/components/espressif/esp_h264/)。传感器驱动负责探测、模式协商、取还帧、时间戳和停机。MIPI-CSI、DVP 等仅开放已测组合。共用摄像头服务管理帧所有权、编码和单流，国标模块只接收编码帧，检测按需取低频样本 |
| 业务与界面 | 功能、外设、执行、国标和 Web 根据能力表工作，读取可用插槽、档位、检测能力、可否并发及不可用原因。禁止在规则、页面或协议中按厂家、C5/C6 或 GPIO 分支。缺驱动的型号保持未验证，不按地址猜型号，不新增 AI 助手写入入口 |

**新增板验收办法**　先填写档案和主从兼容表，再复用或补驱动，随后跑 M0b～M6。兼容驱动已存在时，换板不应改相机业务源码、规则格式或页面。引入新驱动时用相同的取还帧、超时、断连及释放测试验证接口。未确认的电路不主动上电探测。

### 3.2 外设配置只保留一份

1. **功能注册**　拟用 `FASTBEE_ENABLE_CAMERA` 编译开关，默认 0。人形检测独立裁剪且依赖相机。[运行时管理器](../src/core/RuntimeFeatureManager.cpp)目前注册 30 项，上限 32。仅支持构建末尾追加 `camera`，不挪用旧位号。`/config/features.json` 中 `features.camera.enabled` 是唯一功能总开关，出厂及旧配置缺项均为关。分别返回编译能力、用户选择、运行状态和原因。
2. **创建实例**　[外设类型](../include/core/PeripheralTypes.h)已预留 `CAMERA=39`，[类型目录](../src/network/handlers/PeripheralCatalogRoutes.cpp)目前未开放。按能力同步普通和精简目录、`/api/peripherals/types` 及服务端校验。支持板沿用[外设结构](../include/core/PeripheralConfig.h)的 `id/name/type/enabled`，从已验证插槽选择绑定。板载固定脚只读，扩展口只给可用组合。物理资源从档案展开，避免把完整接口挤进 8 个通用引脚字段或扩大所有外设的常驻结构。
3. **预检和保存**　复用[外设管理器](../src/core/PeripheralManager.cpp)、[资源规划器](../src/core/PeripheralResourcePlanner.cpp)及 `/api/peripherals/preflight`。创建、编辑、导入、重启加载共用校验，检查唯一实例、槽位、总线共享条件、GPIO、DMA、供电、容量和规则引用。固定接线始终保留，动态资源按需申请。冲突时标出占用者，不抢占旧外设。
4. **引用和生效**　摄像头页面只引用 `peripheralId`，保存通道、国标参数及检测参数。系统外设 ID、平台设备 ID、通道 ID 和物模型事件标识彼此独立。允许关闭时预填，无采集副作用。总开关、实例启用、绑定有效、驱动就绪、资源通过、任务有需求全部满足时才采集。保留实例本身的停用语义，不增加第三个启用开关。
5. **换板及删除**　导入先预览引用和差异。保留逻辑 ID、名称和规则，按目标板重绑槽位、普通外设及输出，重新校验能力和平台身份，凭据单独设置。未知板、缺失插槽、冲突 ID 或画质不支持时拒绝有风险的变更并列出修复项，保留原配置及运行态。删除被引用实例前列出通道和规则，先解除引用。改名不丢联动，删除重建不继承旧队列。所有写入带版本校验、原子替换和回读，断电后恢复到一致版本。

### 3.3 生命周期与资源预算

| 用户状态 | 按需保留 | 必须停用或限制 |
| --- | --- | --- |
| 总开关关闭或实例停用 | 配置、原因和最小诊断 | 无采集、推理、编码、媒体或 SIP 任务，无相机帧池、DMA、专用端口和定时器 |
| 仅国标待机 | 注册、心跳、必要信令 | 无观众不采集、不编码 |
| 布防且无人观看 | 低频采集、检测和规则状态，配置国标时保留待机信令 | 不编码、不传画面。仅事件模式不启动 SIP |
| 直播 | 一个采集源、一个编码器、一条媒体会话 | 检测与直播共享帧源。组合预算未通过时明确拒绝后一项请求，不静默取消布防 |

停播仅释放直播占用。关闭功能先禁止新请求、停采集和发送、使旧回调失效，再限时等待帧和 DMA 归还，逆序释放。未收回时拒绝重开，显示“清理中”或“需重启”。关停时写盘失败仍先停发并告知重启风险。不可重置共用联网芯片。断网后释放流与会话，离线可维持本地布防，重连后重新注册，等新点播再出流。

**准入方法**　启动接入[现有功能预算](../include/core/FeatureBudget.h)，任务和驱动回收接入[实例状态](../include/core/FeatureInstanceRegistry.h)。每次从待机切到采集、检测或直播时重新核算。内部空闲量须覆盖该次实测增量峰值与原业务保留量，另查最大连续块、DMA、PSRAM 和任务栈。预分配后复测，不满足就撤销本次申请。例如有 PSRAM 且运行 MQTTS 时，当前握手最低门槛为内部空闲 36,000 B、最大连续块 16,384 B。这只是握手下限，视频准入还需通过实际重连峰值测试。

**M2 按板填表**　每种状态增加一行实测记录，列出应用和 Web 大小、槽位余量、内部 DRAM 当前值与低水位、最大连续块、可用 DMA 块、PSRAM 峰值、栈余量、CPU、队列峰值、帧率、上行、MQTT/控制延迟及停用后残留。覆盖冷启动、首个关键帧、Web 并发、MQTTS 重连及反复启停。

- **画质与内存**　先试 640×480、15 fps、目标 1 Mbit/s，按传感器和编码器实际支持档位调整。三帧 YUV420 约 1.32 MiB，若另留三帧 RGB565 输入合计约 3.08 MiB。还须计入对齐、参考帧、DMA、网络和检测。按[原业务内存保护](../include/core/MemoryBudget.h)保留余量，32 MB PSRAM 不能替代内部连续块。
- **Flash**　按实际单个 OTA 槽和 LittleFS 余量核算。[现有 16 MB 分区示例](../partitions/16MB.csv)每个应用槽仅 7 MiB。建议检测相对纯视频版的模型和依赖增量上限为 2 MiB，仍须满足升级余量。关闭开关只回收运行资源，缩小镜像靠编译裁剪。
- **过载**　预检失败拒绝新负载，分配中失败回滚。限定帧池和单帧字节数，发送只保留在发和待发各一个访问单元，检测只取最新帧。发送超时丢弃积压，丢失参考链时等待新关键帧。持续过载先降档或停流，必要时暂停检测并保留启用意图。禁止无限重试、逐帧写盘或放松原有保护。

## 4. 对接 FastBee 视频中心

### 4.1 平台准备和字段对应

按 [FastBee 专业版 v2 设备接入](https://www.fastbee.cn/doc/business/v2/link/video.html#视频监控设备接入)操作。先在测试环境创建并发布监控产品，确认 SIP 服务、域、端口、认证和国标版本。在「视频中心 → 视频配置」配置 ZLMediaKit（ZLM），核实设备到 SIP 和 RTP 的路径、ZLM 到 Java Hook 的可达性，以及浏览器访问的域名、证书和播放端口。ZLM API 密钥仅在服务端匹配。先用已知可用的 IPC 建立平台基线。

| 平台来源 | 固件「摄像头 → 通道与平台」 | 校验 |
| --- | --- | --- |
| 新建设备 | 设备类型 IPC，通道类型 IPC，单通道名称 | 设备与通道均在正确租户和产品下，检查设备、通道和场景绑定 |
| 产品 SIP 配置 | SIP 服务器编号、域、地址、端口、认证密码 | 按部署值填写，区分域和地址。密码仅可替换或显式清除 |
| 平台生成的设备 ID | 本机国标设备编号，用作 SIP 用户名和认证 ID | 保留前导零，不取 MQTT 客户端 ID 或 MAC |
| 平台生成的通道 ID | IPC 视频通道编号，供目录应答和点播匹配 | 编号用字符串全程传递。通道按 20 位数字校验，平台复核唯一性，不自动推算 |
| 目标部署的兼容参数 | 传输方式、注册有效期、心跳、码率和关键帧间隔 | 仅开放实测组合。首选验证 SIP/UDP 和 PS-RTP/UDP，先验静音 H.264 播放。平台要求不同时先评审差异 |

### 4.2 逐段联调与定位

按[官方直播流程](https://www.fastbee.cn/doc/business/v2/dev/video.html)及[已注册却无通道的排查说明](https://www.fastbee.cn/doc/help/video.html#_1-3-设备已注册但没有通道或通道-id-未使用怎么办)分别保留证据。板端可观测的结果和平台验收记录分开显示。

| 步骤 | 设备和平台预期行为 | 通过证据或排查重点 |
| --- | --- | --- |
| ① 注册 | 设备主动 REGISTER、鉴权、心跳、续期，响应 DeviceInfo、DeviceStatus。失败有限退避，停用时尽力注销 | 平台设备在线且可查询。失败先核 SIP 配置、防火墙、NAT 信令回程与鉴权结果 |
| ② 目录 | 收到 Catalog 后回传同一查询序号 SN、设备编号、总数 1 及唯一 IPC 通道的编号、名称、状态 | 平台出现正确在线通道。若为空，依次核对是否发起查询、收到应答、通道 ID 是否被使用及绑定是否正确。手工绑定另记，不能掩盖目录同步失败 |
| ③ 收流 | 平台申请媒体端口后下发 INVITE。板端核对来源与通道，回 100 Trying，检查 SDP 的 Play、媒体目的地址、端口、SSRC 和格式，预占唯一名额。返回带 SDP 的 200 OK，收到 ACK 后按 H.264 → PS → RTP 发送 | ZLM 收到对应 SSRC 且能解码，核实参数集、关键帧、时间戳、分片以及发布和流状态 Hook。无流先查收流地址、端口、传输与路由 |
| ④ 远程播放 | 平台鉴权后分发该流，用户从外网登录视频中心选择通道播放 | 核对播放 Hook、浏览器首帧和连续动态画面。ZLM 有流但黑屏时查播放地址、HTTPS 证书、跨域、代理和浏览器解码 |
| ⑤ 结束 | 正常 BYE、应答前 CANCEL、ACK 超时、网络切换、异常退出和平台重启均可结束并回收 | 设备会话归零，ZLM 释放端口，下一次点播成功。布防状态和普通外设不中断 |

**平台侧核查位置**　[官方二次开发入口](https://www.fastbee.cn/doc/business/v2/manual/video.html#_9-二次开发入口)列出 `vue3/src/views/iot/sip`、`vue3/src/views/iot/device`、`/common/player`、`/iot/channel`。信令查 `springboot/fastbee-server/sip-server`，媒体和 Hook 查 `springboot/fastbee-common-media`、`springboot/fastbee-record`。这些位置用于目标版本联调。设备只实现国标终端，不调用平台后台管理接口。本计划不含修改平台仓库。

### 4.3 控制观看负载

- **设备上限为 1**　同一事务重传幂等处理，第二个独立会话返回忙且不申请帧池。拒绝未授权的媒体目标，限制信令长度、并发事务、重试和超时。设备只显示“上行 0/1”或“上行 1/1”。
- **平台建议上限为 3**　同一通道复用一路源流。平台对有效播放会话统一鉴权、原子计数、续期及回收，覆盖网页、手机、大屏、重复刷新和直链。第 4 路拒绝新增，不中断已有观看。平台需能阻止绕开计数的直连。若当前版本不具备，单列平台工作，人数验收保持待验证。
- **无人和失联保护**　建议最后一个会话离开 15 秒后由平台发 BYE，期间重新观看则取消停播。结合 [ZLM 回调配置](https://github.com/zlmediakit/ZLMediaKit/blob/master/conf/config.ini)核对无人观看和异常离开。仅关闭网页无法证明已停流。BYE 丢失且无可靠续期时建议单次最多 30 分钟，到期重新授权点播。禁止平台过载后立即循环重拉。以上数值是拟定策略，须经联调确认。

## 5. Web 交互与通用外设执行

### 5.1 用户操作和界面复用

**首次配置**　「外设配置 → 新增摄像头」选板载插槽并命名 → 「摄像头」填通道或选仅事件 → 按需预览联动 → 「功能配置」启用 → 回到诊断查看。入口相互跳转且保留已选实例。已有实例直接进入编辑，未绑定时显示一个“去配置外设”按钮。

| 入口 | 交互和复用要求 |
| --- | --- |
| 功能配置 | 沿用[功能页](../web-src/modules/runtime/feature-config.js)的开关、资源预估和确认框。现有[路由](../src/network/handlers/FeatureRouteHandler.cpp)的 `/api/features/apply` 保存后重启。相机单项热停用应复用管理器和 `/api/features/config` 持久化路径，补实际关停与回读，不改变其他功能的应用行为。确需重启时提前说明 |
| 外设配置 | 沿用[列表和编辑](../web-src/modules/runtime/peripherals.js)、[预检和保存](../web-src/modules/runtime/peripheral-save.js)。显示名称、类型、板载插槽、驱动、占用冲突及启用状态。其他外设仍走原流程 |
| 摄像头 · 通道与平台 | 顶部一行显示外设名、注册状态、上行 0/1 和刷新。常用项仅显示模式、通道、画质预设和第 4 节必填字段。传输、心跳、码率等折叠。编号使用文本框和数字键盘，逐项提示错误。仅事件模式隐藏 SIP 必填项 |
| 摄像头 · 事件与联动 | 按能力分组显示人员事件、设备状态。逐项查看关联规则、勾选 MQTT 上报（默认关），提供“去外设执行”入口。仅展开所选事件的参数，次数达标只填“统计周期（小时）”和“达到次数”，显示本期次数及剩余时间。首次布防明确提示无人观看也会采集 |
| 摄像头 · 诊断 | 分开展示编译、已保存、运行中、注册、最近目录查询、发送首帧、丢帧、内存、停流原因、检测和发布结果。仅有板端证据时提示“平台待核实”。提供刷新和确认后停止当前会话，正常待机不被解除 |
| 外设执行 | 沿用[规则表单](../web-src/modules/runtime/periph-exec-form.js)和[目标选择器](../web-src/modules/runtime/periph-exec-modbus.js)。触发器显示“入口摄像头 · 人形出现”，用户仍可选既有条件及安全允许的动作。支持从规则回到对应实例 |

- **样式与体积**　拟新增 `web-src/pages/camera.html` 和 `web-src/modules/runtime/camera.js`。按[协议页](../web-src/pages/protocol.html)复用 `config-tabs/config-tab/config-content` 和键盘切换，按 [MQTT 表单](../web-src/pages/fragments/protocol-mqtt.html)复用 `fb-form`、`config-form-grid`、`fb-form-group`、`fb-checkbox`。沿用[公共样式](../web-src/css/main.css)、[公共组件](../web-src/js/ui-components.js)的卡片、按钮、提示条、骨架屏及 `FBConfirm`。桌面双栏，窄屏单栏，主操作统一为“保存”。不嵌播放器，不加 UI 框架，新增样式仅限本页。
- **加载和反馈**　通过[模块加载器](../web-src/js/module-loader.js)和[页面生命周期](../web-src/js/page-loader.js)按需加载。复用 `apiGet/apiPostJson`、安全文本渲染和离页确认。保存期间防连点，失败保留输入并定位首个错误，版本冲突先提示再重载。状态只在可见时低频单请求刷新，离页取消定时器和请求，过期回调丢弃。
- **接口边界**　拟限于支持构建提供 `GET /api/camera/capabilities`、`GET/POST /api/camera/config`、`GET /api/camera/status`、`POST /api/camera/stop`。复用认证、权限、正文上限、版本校验和错误结构。读操作不唤醒相机。配置只引用外设，不在路由直控硬件。口令留空保留原值，读回仅显示是否设置，禁止写入 URL、日志、导出包、浏览器持久存储、MCP、出厂配置或 Git。
- **构建与测试**　只编辑 `web-src/` 和构建入口。同步菜单、路由、[模块打包](../scripts/build-web-modules.js)、[能力裁剪](../scripts/web-profile.js)和[资产构建](../scripts/build-web-assets.js)。复核 gzip-only、清单和 Service Worker 缓存切换。建议 P4 相机相关 Web 总增量 ≤ 12 KiB gzip，按相同基础构建对照。未编译版本不带专属资源、菜单或路由。

### 5.2 首期事件与触发条件

人员事件共用一个[轻量行人检测器](https://github.com/espressif/esp-dl/blob/master/models/pedestrian_detect/README.md)，先测每秒 2～4 次。每次有效采样只判断画面中是否有人。设备状态事件复用采集服务的运行状态，纯视频版也可用。

| 事件 | 来源后缀（拟定） | 触发一次的条件 |
| --- | --- | --- |
| 人形出现 | `person_enter` | 已确认无人后，连续 2 个有效样本有人，转为有人。多人同时进入或有人持续停留均只算一次 |
| 人形离开 | `person_leave` | 已确认有人后，连续 5 秒有效无人，转为无人。此后可再次触发出现 |
| 持续有人 | `person_stay` | 从确认有人起达到设定时长，建议 60 秒。同一段有人状态不重复 |
| 持续无人 | `person_absent` | 从确认无人起达到设定时长，建议 60 秒。同一段无人状态不重复 |
| 人形出现次数达标 | `person_count_reached` | 同一统计周期内，第 N 次有效出现时触发，详见 5.3 |
| 摄像头初始化失败 | `init_failed` | 有实际采集需求时初始化失败，同一故障期间的重试不重复触发 |
| 视频采集异常 | `capture_error` | 采集正常后持续取帧超时或驱动报错，确认异常后触发。主动停播、待机或停用不报警 |
| 摄像头恢复正常 | `recovered` | 仅在已确认故障后，重新取得连续有效帧时触发。正常首次启动不触发 |

**状态有效性**　外设条件可读取“有人、无人、未知”、当前状态持续秒数、本期出现次数和相机状态。启动和恢复时先建立基线，不补发出现或离开。短暂遮挡不重复计次，缺帧不充当无人样本。结果过期、采集异常或停用时人员状态为未知，清除待确认状态和持续计时，禁止按无人执行动作。M2 按采样周期确定失效时限、采集故障及恢复所需的连续样本数。

**后续候选**　P1 评估画面移动、区域入侵、国标注册成功或失败、开始或停止推流。P2 评估镜头遮挡。首期不为这些事件增加模型、页面或常驻任务。

### 5.3 按周期统计人形出现次数

**配置示例**　用户设置“24 小时内达到 10 次”。第一次有效出现时开始计时并记为 1。前 9 次不触发达标事件，第 10 次触发一次，第 11 次及以后继续计数，本期不再触发达标事件。只勾选“次数达标”上报时，前 9 次不会向平台发消息。

- **计数口径**　每个摄像头在生成 `person_enter` 时计一次，与帧数、规则数、上报开关和发布结果无关。同一人确认离开再回来会再计一次。界面使用“出现次数”，不推算画面人数、独立访客数或进出方向。
- **周期边界**　首期每实例只设一组正整数周期和阈值。采用从首次出现起算的固定周期，到期清零并等下次出现重新起算。恰好到期时先结算，新的出现记入下一期。跨期仍在场不增加次数。无需逐条保存时间或计算滚动窗口。
- **资源与恢复**　复用采样调度和单调时钟，处理计时回绕。仅在内存保留周期起点、饱和计数和已触发标记，不逐次写 Flash。断网、校时和切换直播保留计数。重启、主动撤防或修改统计参数后重新起算，页面明确提示。刷新、重复保存相同配置或仅修改上报选择不清零。

### 5.4 通用规则与 MQTT 上报

1. **触发源**　沿用 `/api/periph-exec/events/dynamic`、`EVENT_TRIGGER=4` 和 `eventId`，按 `cam:<外设ID>:<来源后缀>` 精确匹配，保留 `cam:<外设ID>:person_enter`。核对长度、转义与旧 ID 冲突。扩展[配置校验](../include/core/PeriphExecConfigValidation.h)、[规则存储](../src/core/PeriphExecConfigStore.cpp)及[调度器](../src/core/PeriphExecScheduler.cpp)。只接受相机服务对当前有效实例和配置版本的事件，失效旧缓存，禁止动作 21 伪造来源或未知事件兜底发布。
2. **条件和动作**　例如“人形出现且光照不足 → 继电器打开照明”，“持续无人且雷达确认无人 → 关闭照明”，“出现次数达标 → 触发设备事件”。用户在外设执行中配置物理动作，复用原执行器、仲裁及保护。模板不自动创建物理输出。摄像头只分派本地事件，[动作 21](../src/core/PeriphExecExecutor.cpp)通过 `targetPeriphId` 指向类型 60 的设备事件，仅 `reportAfterExec` 为真且 `suppressReport` 为假时发布。
3. **快捷配置**　按实例和事件分别预览、复用或创建一个目标事件和一条可见规则。出现与次数达标分别可用 `cam_person`、`cam_count`，以平台物模型为准。检查容量、循环引用、同源重复上报和主题数量。关联写入失败回滚，断电后不留已激活的半条规则。页面从实际规则回读，取消勾选仅停用对应模板上报，不覆盖自定义规则。
4. **MQTT**　[现有客户端](../src/protocols/MQTTClient.cpp)可能向多个启用的事件主题发送。快捷模板须确认唯一目标，冲突时提示用户处理。按[平台 MQTT 契约](https://www.fastbee.cn/doc/open/v2/quickstart/mqtt.html)核对上线后的 `/info/post`、事件主题 `/{productId}/{deviceNum}/event/post`、物模型和设备绑定。确认目标版本的监控产品能否同时接收 MQTT 事件，若需独立物联网设备，先明确关联关系，分别验收。现有事件值优先取规则名。次数达标可命名为“出现次数达标”，当前次数在设备状态中查看。人形出现示例如下。

```json
[{"id":"cam_person","value":"有人出现","remark":"event"}]
```

只传事件，不传图像。每种事件在满足条件时本地分派一次。仅为已选中、条件满足且在线的事件发起一次发布。若同时勾选出现和次数达标，第 N 次会各发一条。离线仍可本地联动，默认不补发，禁用、超时或换配置后不重放。QoS 0 可能丢失，分别记录检测、规则执行、发布结果与平台入库，不能承诺网络端恰好一次。

## 6. 回归、验收和回退

实施前固定每块板的身份、主从版本、固件与 Web 摘要、配置、样本、网络、负载和阈值。以下数字为拟定验收目标，仓库已有更严格要求时沿用原值。故障注入和正常长测独立记录。

| 验收项 | 操作与通过条件 |
| --- | --- |
| 跨板复用 | 在 A 配置“入口摄像头 + 已有普通输入条件 + 人形事件上报”，另保留一条与相机无关的原有规则。导出无凭据逻辑配置，分别导入 B/C，重绑插槽和普通输入，单独配置平台身份。对照逻辑 ID、事件源、条件、目标和回读结果。条件不满足零上报，满足一次，普通规则全程不变。重启复测 |
| 异常配置 | 测错板、同名不同修订、无驱动、旧版缺字段、重复 ID、在用资源、容量上限及超限一项、断电、删除被引用外设。无误配置、无静默清空、无未确认动作。未支持构建拒绝相机写入，原有有效配置仍可用 |
| 释放与隐私 | 每板至少 100 次启用、点播、停播、关闭，含开启中取消。目标收到关闭后 1 秒内停发、5 秒内回收。独占资源归零，无回调复活、持续内存下降或基础网络掉线。关闭写盘失败仍先停止采集并提示风险 |
| 视频和限额 | 每板外网浏览器点播 ≥ 30 次，另测单次 30 分钟动态画面及到期处理。首帧 p95 ≤ 5 秒，稳定段每分钟解码帧率 ≥ 目标的 90%。第 4 个播放会话被拒，原三路正常。另发第二个独立点播验证板端拒绝。复测异常退出、无人停流及恢复 |
| 人员状态 | 模拟空场 → 有人 10 分钟 → 离开超过 65 秒，出现、持续有人、离开、持续无人各一次。另测多人同入、短暂遮挡、启动时已有人和采集失效。未知状态不得触发离开、无人或关灯 |
| 周期计数 | 用可控时钟验证 24 小时达到 10 次。仅勾达标时，第 9、10、11 次后累计发布尝试应为 0、1、1。覆盖阈值 1、恰好到期、跨期停留、断网、重启、参数变更及重复保存。换板复测同一配置 |
| 故障与送达 | 分别注入初始化失败和采集中断，重试期间相应故障只报一次，恢复只报一次。验证仅本地、单选、多选、离线、主题冲突、规则删除和队列满。核对实际动作与平台记录 |
| 检测效果 | 检测版至少 100 次独立进场和 8 小时空场，有效区停留 ≥ 2 秒时召回率目标 ≥ 90%，空场误报 ≤ 1 次，快速经过和遮挡单列 |
| 界面和权限 | 桌面、320/360 px、键盘、慢网和断网检查。预填、保存、刷新、离页、重复提交、未授权、超长输入和旧缓存均有预期结果。无横向溢出、敏感信息回显、后台轮询或重复建规则。切换板型只变化能力和可选项 |
| 并发和恢复 | 对照关闭、待机、仅检测、仅直播、满额观看加检测，叠加 Web、MQTTS 重连、Modbus 与普通规则。另测弱网、协处理器失联、相机取帧失败、内存不足、半开会话和断电。对比原业务时限与实物反馈，无新增误动作、漏执行、旧指令重放 |
| 原十环境 | 逐一核对[正式矩阵](generated-build-capabilities.md)中 ESP32 三款、C3 一款、C6 两款、S3 四款。对比 ELF/map、Flash、静态 RAM、LittleFS、菜单、路由、旧配置和清单。相机专属增量为零，公共差异逐项说明并复验。覆盖无/有 PSRAM、受限配置和组合峰值 |
| 长稳和同站点 | 依[测试流程](../scripts/README.md)、[资源契约](generic-resource-stability-contract.md)及[稳定性阈值](../scripts/device-stability-thresholds.json)执行 8 小时 Web、24 小时及后续独立 72 小时验证。按板和负载核对 MQTT、Modbus、规则和实物反馈。另测同网旧设备在摄像头关、开和峰值时的实际送达及控制延迟。限时点播循环单独标注 |

**审核通过后的执行顺序**

1. 补齐 [API 矩阵](../scripts/device-api-test-matrix.json)、[测试登记](../scripts/validate-test-coverage.js)、[动作 21 单次发布](../test/unit/test_action21_single_publish.py)、[功能页测试](../test/browser/suites/22-feature-config.spec.ts)，新增板级能力、实例迁移、动态事件、协议状态机、资源释放及浏览器用例。
2. 构建与主机测试使用[仓库锁](../scripts/firmware-build-lock.ps1)串行。先定向验证，再运行 `./scripts/test-all.ps1 -Checks static,native,build,artifacts` 和 `npm run test:e2e:offline`。候选板使用 M1 归档的独立命令，先后交叉构建 P4 和原环境，检查资源串包。离线、编译、设备与长期稳定分别给结论。
3. 经授权后按板执行实机和平台验证。每轮在 `artifacts/p4-camera/<运行编号>/<板型>/<模式>/` 记录输入摘要、脱敏指标、退出码、故障与结论。缺板、缺样、中断或时长不足保持待验证，不拼接时段。

**停止和回退**　正常负载出现 OOM、看门狗、异常重启、泄漏、正文截断、非预期失败、`no-memory` 或 WebGuard 503，均不得通过。先停视频、复核原业务，必要时经授权恢复同机已验证的主从兼容版本和配置。公共回归未解决时停止合入，保留原十环境发布路径。

## 7. 实施记录 · 2026-12-22

### M0a 离线核查 · 部分完成，板级准入未通过

本轮基于 ai-assistant 的 18c86c4f68e50d057c688d00bc864f03ac70d1bb 和工作区既有修改。保留原 IDF 迁移、语音、测试及其他变更，不触碰设备。主目录有 COM3 D6 长测持锁，取消本次在主目录排队的探针，保留长测。独立快照 fastbee-p4x 仅复制探针、主机用例及其输入，使用该快照的 firmware-build-lock.ps1 串行执行。原 .pio/idf-venv 指向不存在的 Python 主目录，在 tmp 内用 Python 3.11.9 和 scripts/idf/requirements.txt 恢复隔离环境。

| 对象 | 本轮核查 | 仍缺证据 |
| --- | --- | --- |
| A | 第 2 节厂商页明确提供 ESP-IDF 开发资料及 Arduino 示例。当前未取得可复建的本板工程。Arduino 预编译库 sdkconfig 指向 C6、SDIO | 核心板和底板修订对应的原理图、传感器与排线、BSP、主从项目与许可、总线与复位配置、分区、恢复包及实板。不能把预编译库参数移植给 C5 |
| B | 暂无确定型号 | 与 A 同项，须有独立差异 |
| C | 第 1 节乐鑫指南当前为板修订 v1.5.2，C6-MINI-1，可选 MIPI CSI 摄像头。板修订和 SoC 修订分开 | 实物版本、选配镜头、主从镜像与备份验证 |
| D | 发现配置未生效但仍可链接的反例，探针已加入目标和能力断言 | 错板、传感器不符、PSRAM 不足的运行时拒绝仍待测 |

| 依赖 | 核查结论 |
| --- | --- |
| 现有基线 | pioarduino 55.03.38，Arduino 3.3.8 声明 IDF >=5.3 且 <5.6，含 P4 目标；本机 IDF 5.5.4，P4 预编译库 5.5.4+sha.735507283d。Arduino 清单要求 esp_hosted ^2.9.2、esp_wifi_remote ^1.2.2，沿用其 P4 锁文件的 2.12.3、1.4.2 |
| 视频候选 | [esp_video 2.6.0 依赖](https://components.espressif.com/components/espressif/esp_video/versions/2.6.0/dependencies) 要求 IDF >=5.4，使用 esp_cam_sensor 2.7.0、esp_ipa 2.5.0、esp_h264 1.4.1。默认约束为 1.4.*。检查包内 LICENSE，esp_video 为 ESPRESSIF MIT，esp_h264 为 Apache-2.0，分发前仍须逐项审查二进制和第三方声明 |
| 固件边界 | scripts/idf/entry.py 仍校验正式矩阵，build.py 的板表和双核判断未含 P4。ChipConfig、ResourceProfile 不可套用旧默认值，InternalAtomicWord 会拒绝未经评审的目标。M1 须核查原子操作、IPC 栈采样、分区、板级保留资源和独立 Web 输出。保持正式入口及保护不变 |
| 平台 | 已重查第 4 节列出的接入、管理、排障、开发四页。IPC 设备和 IPC 通道分别使用平台生成编号。目录对应 SN、点播 Subject 及 Play、100/200/ACK、ZLM 与播放回调分开核验。本机 fastbee-admin 的 mcp 分支 f9e00923 未找到对应 sip-server 实现，不能代表目标部署。缺租户版本、国标版本、认证与传输参数、ZLM 版本、三观看配额及 MQTT 绑定实证 |

[编译探针](../scripts/idf/probe_camera.py) 只生成临时 IDF 工程并链接 ELF，强制解析 Hosted、Wi-Fi、视频初始化和硬件编码器符号，不调用初始化，不生成可发布固件。使用短路径快照，在其仓库锁内依次用锁定 Python 执行 `python -B scripts/idf/probe_camera.py esp32c5` 和 `python -B scripts/idf/probe_camera.py esp32c6`。日志保留组件解析清单和哈希。探针的默认引脚、芯片修订及内存设置不构成板级档案。

**失败与修正**　证据根目录 `artifacts/p4-camera/20261222-162813/offline/m0a/`。iso1～4 记录失效虚拟环境、约束文件缺失、快照复制错误及 Windows 长路径问题。iso5 虽链接退出 0，但未导出 ESP_IDF_VERSION，Wi-Fi Remote 未加载对应 Kconfig，选择 C5 被忽略，实际为 H2 且硬编码开关关闭，判失败。改为导出 5.5 并检查生成配置，iso6 缺少 Path 导入已修正。

### 独立离线开发 · 不作为阶段放行

[人员状态](../include/camera/Presence.h) 使用单调毫秒时钟、有效样本和周期计数，无动态分配。启动及失效后先确认基线，未确认时保持未知。过期阈值由调用者提供，测试值不作为板级默认值。[上行会话](../include/camera/Uplink.h) 只接受上层校验后的递增事务标识，限制单路、区分应答与 ACK，处理取消、超时、释放及旧回调。仅有状态转换，未接 SIP 收发或实际帧池。时限需在联调时复审。

[主机测试](../test/unit/test_camera.py) 编译并运行 [C++ 用例](../test/unit/cpp/camera_harness.cpp)，已登记至覆盖检查。isohost.log 退出 0，覆盖启动有人、遮挡、持续 10 分钟、离开、持续无人、24 小时第 10 次、精确到期、失效、重配、跨期停留、事务重传、第二路拒绝、ACK 超时、计时回绕、100 轮逻辑会话及清理超时。无真实采集、资源释放或消息送达证据。

[采集健康状态](../include/camera/CaptureHealth.h) 独立于人员检测。按尝试代次隔离回调，初始化失败或运行超时后锁存故障，重试不重复通知，连续有效帧达到调用方指定值后通知一次恢复。主动待机不产生故障。实际重试调度、硬件帧归还以及阈值须由 M2/M3 验证。当前调度器对未知事件存在 MQTT 兜底，尚未把任何 cam: 来源接入该入口。M5 需先落实来源与版本校验、禁止动作 21 伪造、禁止兜底，再接现有规则和上报。

| 检查 | 本次结果与边界 |
| --- | --- |
| IDF P4 + C5 | iso7.log，目标断言及 1027 步 ELF 构建退出 0，SHA-256 `194bfac39a3aface0c1d345e46470d0debcaf49704a995553fc935d132ea290f` |
| IDF P4 + C6 | iso8.log，同项退出 0，SHA-256 `5632feea43bd257b133f26f259d635648a1ce84e84032c3a3662d1827e658e41` |
| 输入范围 | 两个 ELF 使用 inputs.json 的快照，仅 IDF 组件探针。未链接 Arduino 和 FastBee 业务，未启用 PSRAM，未验证板型、协处理器固件或真实通信。日志中的组件哈希供后续固定传递依赖。禁止写板 |
| 最终逻辑 | 增加健康状态、拒绝倒序样本和点播前检查超时后，另以 final-inputs.json 为准。host2.log 主机 g++ C++17 编译及断言退出 0；cross.log 使用本机 P4 cpp_flags 和 riscv32-esp-elf-g++ 编译同一测试单元为目标文件退出 0，未在 P4 执行 |
| 覆盖登记 | 快照初次缺少既有检查引用的源码，coverage.log 和 meta.log 失败。按注册表补齐输入，isocoverage2.log 与 meta2.log 退出 0，登记 56 项关键契约。只验证登记，未执行全部用例 |

### 阶段余项和准入

- **M0b、M1**　待 A 的原厂材料、设备核身、同机备份与恢复条件及单独授权。先复建原厂最小工程，再做关闭相机的 FastBee 候选。B/C 各自取证。无正式 P4 环境，未更改十环境、能力矩阵或发布链。
- **M2、M3**　未执行采集和编码资源原型，暂不进行 M2 技术复审。第 3 节成本表各项均待实测，Flash、内部 RAM、PSRAM、Web 增量及关闭、待机、检测、直播和回收开销均无可比数值。未接入功能注册、外设 39、硬件档案、配置事务或驱动。
- **M4、M5**　注册、目录同步、ZLM 收流、浏览器播放、停流、三观看配额、模型检测、规则执行、MQTT 发布与入库分别为 NOT_RUN。页面、API 和生命周期尚未接入，未增加菜单、资源或启用项。主机状态机不代表端到端功能。
- **M6、M7**　正式矩阵、Native、完整静态回归、浏览器、跨板、实物与 8/24/72 小时长测均待验证。主目录仍有其他长测，隔离核查不替代整仓回归。没有发布评审、烧录、平台操作、提交或发布。

## 8. 通用开发线 · 2026-12-22 第二轮

按用户确认，缺少 A 的原厂资料时继续通用代码和隔离验证。以下均为分阶段的离线子项，M0a 板级门槛、M0b、M2 复审及 M6 发布评审保持原条件。第 7 节保留首轮历史，以本节为最新进度。证据位于 `artifacts/p4-camera/20261222-1719/offline/generic/`。基线仍为 18c86c4f，主目录 COM3 长测持锁，使用独立快照 fastbee-cam1719 和该快照的仓库锁串行执行。未操作设备或平台。

### M1/M2 · 编码和传输原型

- [P4 硬件编码适配器](../include/camera/p4/H264Encoder.h) 直接使用 esp_h264 1.4.1，候选档为 640×480、15 fps、GOP 15、目标 1 Mbit/s。输入为交替 UYY/VYY 的紧凑 YUV420，不能把同长度 I420 直接送入。仅允许专用、互不重叠、64 字节对齐的帧缓冲；驱动侧仍须验证 DMA 可达性、缓存一致性和编码超时后的归还。按组件最低输出容量，输入输出各 460800 B，合计 921600 B 为接口容量推算，不含参考帧和其他开销。不得同时占用 V4L2 编码设备。
- [PS/RTP 封装](../include/camera/PsRtp.h) 接收无 B 帧的 Annex B 访问单元，单帧上限 512 KiB，固定一个 1212 B 包缓冲，分段 PES，带参数集的 IDR 写系统头和流映射。按 [RFC 2250](https://www.rfc-editor.org/rfc/rfc2250.html) 的 90 kHz 时基处理，当前末包标记策略须与 ZLM 复核。每次写入由同步回调接受或拒绝，丢帧或发送失败等待新关键帧，无积压重放。
- 独立解码使用隔离目录内的 imageio-ffmpeg 0.6.0 所带 FFmpeg 7.1，未添加项目依赖。将 FASTBEE_CAMERA_FFMPEG 指向可执行文件，运行 `python -B -m unittest discover -s test/unit -p test_camera.py -v`；缺解码器时该项明确跳过。check1.log 首测退出 0。软件生成 45 帧动态画面，380375 B H.264 封装为 381740 B PS，339 个 RTP 包，独立重组后解码 YUV 逐字节一致。仅为主机软件输入，未证明真实传感器、P4 编码输出、UDP 送达或平台收流。

[采集适配器](../include/camera/p4/VideoCapture.h) 不推测接线，仅接收已验证档案选择的设备节点。对照 esp_video 2.6.0 中的 esp_video.c、esp_video_ioctl.c 与 deep_sleep 示例，发现默认 DQBUF 等待为 portMAX_DELAY。显式请求 200 ms 并回读，不接受零或超过上限的结果。仅接受档案确认的布局、匹配的尺寸和精确帧长度，申请三帧，使用该版本 DQBUF 回传的 MMAP 指针，处理丢帧、异常帧、归还失败、STREAMOFF 与关闭失败。640×480 下三帧加单个编码输出共需 1843200 B 载荷容量，不含驱动、对齐、DMA、任务和网络开销。SDK 内部仍有无限互斥等待，编码器内部 H264_TIME_OUT 为 1000 个等待单位，取帧超时不是端到端关停时限。需在板上审核实际 Tick、SDK 停机、缓存和故障恢复。禁止从 Web 或控制任务直接调用。

### M3 · 功能准入和单所有者生命周期

1. [编译开关](../include/core/FeatureFlags.h) 和 [统一构建参数](../platformio.ini) 中 camera、camera person 默认关闭。未提供验证档案和实测预算的构建拒绝开启；检测依赖摄像头。开启时在 [运行时注册表](../src/core/RuntimeFeatureManager.cpp) 末尾追加 camera，出厂关闭，复用 features.json；[启动预算](../src/core/FastBeeFramework.cpp) 使用同一个板级 DRAM 宏。不改变原位号、共用出厂文件或旧环境的运行时注册表。
2. [CameraService](../include/core/CameraService.h) 按现有 shouldEnable 和 FeatureInstanceRegistry 契约实现。驱动输入须为外设管理器已验证绑定，版本单调递增。启动前后检查内部 8 位 DRAM、最大块、DMA、PSRAM 及连续块、任务栈，叠加 MemoryBudget 原有 Web 和 MQTTS 保护。关闭先挡新媒体，逆序收回资源；回收未完成不重开，5 秒未完成标记需重启。尚无真实板档案和调度器实例化该服务，不能据此认定 features.json 热关停已实现。
3. [P4 驱动](../include/peripherals/drivers/P4CameraDriver.h) 由板级绑定提供电源、插槽、独占编码器、缓冲与负载预算。服务只在 ACK 后占用编码器；布防和点播共享采集。原始帧归还后才向 PS/RTP 提交编码数据。检测接口只允许低频抽样，不在借帧期间做推理。实际电源时序、传感器、缓冲分配和模型仍待接入。
4. [资源与服务测试](../test/unit/cpp/camera_service.cpp) 和 [故障注入](../test/unit/cpp/camera_capture.cpp) 使用合成水位、受控 SDK 替身与真实被测状态代码，不能推导 DMA 实际已释放。公共路由、外设 39 增删改查、模板、配置事务与现有任务池的连接尚未完成。

### M4/M5 · 信令和媒体边界

- [注册调度](../include/camera/gb/Registration.h) 单事务、单调时间、票据匹配、5 秒等待、租期 75% 续约、连续 7 次失败后暂停到重新使能或重连。停用在线尽力注销。只负责调度；认证挑战及报文发送须由 SIP 层实现。
- [点播参数](../include/camera/gb/PlayOffer.h) 首版仅接受已鉴权来源交给解析器的单路 Play，校验 Subject 中通道、固定 IPv4 目的地址、受控端口范围、RTP/AVP、PS/90000、recvonly 和实时流 SSRC。参考 [SDP](https://www.rfc-editor.org/rfc/rfc4566.html) 与第 4 节平台流程，不能从报文自行建立媒体目的地信任。并非完整 SDP 实现，其他属性、编码及传输组合待部署复核。
- [XML 消息](../include/camera/gb/Messages.h) 支持 UTF-8 受限三字段查询、单 IPC Catalog、DeviceInfo、DeviceStatus 和 Keepalive。上限 1536 B；通道、设备编号及 SN 保留前导零，不展开实体，不接收 DTD。仅生成应答不代表平台已同步。设备与通道编号长度、中文编码和必填字段还需核对目标版本。
- 尚未实现 SIP 套接字、鉴权、完整事务重传、平台点播对话、ZLM 回调核验和观看配额。人员检测器、当前配置版本的事件来源校验和真实规则/MQTT 分派、摄像头专属 API 和 Web 页面仍未完成。禁止把协议状态代码当成已接入的网络服务。

### 回归证据与未通过项

| 项目 | 结果与对应日志 |
| --- | --- |
| 原功能配置 | 以 `test_feature*.py` 发现的 96 项本轮全部通过（feature2.log）。摄像头是条件注册项，测试强制检查追加位置、宏和默认关，共用出厂快照继续与原功能集合一致 |
| Native | 首次 native.log 中 2523 项有 1 项失败，FeatureFlags 新增项缺少 INI 显式配置。补充两个统一关闭宏后，`npm run test:native` 2523/2523 通过，native2.log 退出 0。未调整 Native 检查规则 |
| 旧环境 | profiles.log 原检查要求指纹相同，因新宏改变指纹失败。profiles2.log 比对脚本解构遗漏 environment，修正后 profiles3.log 逐环境断言全部原始定义不变，仅新增两个值为 0 的宏，能力、分区和板型均相同。已用 `node scripts/generate-build-capabilities.js --write` 更新并以 --check 复核 [正式矩阵](generated-build-capabilities.md)。10 个环境的 Web 指纹均变化，不拿旧 manifest 替代新构建 |
| 离线浏览器 | `npm run test:e2e:offline` 378/378 通过，offline.log 与 browser/offline-ui/browser-results.json。覆盖原功能页和多环境桌面/移动端回归，未覆盖未实现的摄像头页 |
| 分段证据 | esp32c5.log 和 esp32c6.log 是只含编码适配器的早期链接，p4-inputs.json 记录输入。camera2.log 为首批 5 个测试，camera4.log 加入独立 XML 解析和采集异常模拟，6 个测试通过。最终复验另存，保留失败记录 |
| 最终 IDF 链接 | capture-esp32c5.log、capture-esp32c6.log 各 1027 步退出 0，输入 p4-inputs3.json。ELF SHA-256 分别为 `3a6e23d6a0aa6a01ab88517d1fe391559c48678ee1f3072e117e39367c4bdd04`、`e387905990e03787c8c8e6e93c23e9d49588d9e36b91dc642c3b9a15e1309bd7`。链接真实采集及编码调用，不调用硬件；未包含整机、模拟绑定或完整应用服务 |
| 最终主机和目标文件 | inputs5.json，camera5.log 6/6，含开关保护、状态、模拟取帧与编码、服务组合、封装边界及 FFmpeg 回环。模拟绑定验证 ACK 前无媒体、先还帧后发送、编码异常释放且布防不被取消。cross5-0.log 和 cross5-1.log 分别为关闭和开启检测的 camera_service.cpp P4 目标文件编译，非实板运行。validate-test-coverage5.log、test-test-coverage-validator5.log 和 validate-feature-budgets5.log 均退出 0 |
| Web 构建 | 在同一快照切换基线 platformio.ini 与当前 INI，各以 `node scripts/build-web-assets.js --env=<环境>` 重建并逐文件核对。见同名 -before/-after.log 和 .json。仅 index.html.gz、sw.js.gz、web-resource-manifest.json 摘要变化，含构建版本及指纹。两组质量门禁均通过 |

| 环境 | Web 总字节（前 → 后） | gzip 合计（前 → 后） | 差异 |
| --- | ---: | ---: | --- |
| esp32c3-F4R0 | 321945 → 321945 | 316088 → 316088 | 0 B |
| esp32s3-F16R8 | 380578 → 380587 | 374497 → 374506 | 首页 +8 B，SW +1 B，无摄像头专属页面或脚本 |

**下一步与限制**　证据根目录 files.txt、final-sha256.json 列出本功能迄今涉及文件与最终摘要。十环境均做了源配置比对，未执行十环境整机编译、镜像和 LittleFS 对照；不能推导原十环境二进制增量为零。M1 的 P4 芯片能力、原子操作复审、混合整机、网络和资源基线尚待完成。M2 的真实媒体输入、PSRAM/内部 DRAM/栈/CPU/带宽、网络掉线恢复、100 轮实机释放和技术复审仍待验证。优先核对参考板完整 BSP 与可恢复主从版本，建立关相机整机基线后验证真实取帧和独立解码。同步推进不依赖板卡的 SIP 传输与受控测试平台兼容核查。M6、M7 不放行；未烧录、操作平台、提交或发布。

## 9. 通用开发线 · 2026-12-22 第三轮

M4 可离线验证的信令子项继续推进。M0a 板级资料、M0b、M1 整机基线、M2 资源原型和技术复审仍未通过，M3 现有功能及外设系统接入未完成。本节更新第 8 节的 SIP 进度，不变更里程碑顺序或准入条件。分支 ai-assistant，基线 18c86c4f，保留其他工作区修改。主目录仍有长测，未抢占其构建锁。验证使用仓内独立快照 fastbee-gb1843 和快照自身的仓库锁，串行执行。证据目录 `artifacts/p4-camera/20261222-1843/offline/gb/`。

### 实现与适用范围

- [UDP 适配](../include/camera/gb/Udp.h) 采用固定 IPv4 对端、非阻塞套接字、一次读写一个数据报，超长丢弃。套接字筛选来源不能证明对端身份。网络所有者须独立确认授权，变更网络代次时停止旧对话并关闭套接字。[SIP](../include/camera/gb/Sip.h) 首版支持单跳 UDP，限 3072 B、32 个头字段、单行 512 B、正文 2048 B，严格校验长度与关键字段唯一性。多级 Via、路由集、紧凑头等暂不支持。
- [注册与查询](../include/camera/gb/Registrar.h) 复用 Registration 和 Messages。单笔出站事务，5 秒内退避重传。检查 Call-ID、Via branch、From、To 和 CSeq。每次注册只接受一次 Digest 挑战，缺少签名或未经过挑战即返回成功均不建立租期。仅验证显式 Expires 应答路径，停用时尽力注销一次。已授权查询先回 SIP 确认，再单发带原 SN 的 XML MESSAGE。仅缓存最近一次查询标识 32 秒，续约和心跳优先，忙时依赖对方重试。签名由回调提供，测试替身不执行真实认证。实际凭据保护、Digest 提供方、续约与注销兼容性仍待接入。
- [点播对话](../include/camera/gb/PlayDialog.h) 复用 [SDP 校验](../include/camera/gb/PlayOffer.h)、[相机服务](../include/core/CameraService.h)、Uplink 和 PsRtp。校验通道、来源编号、固定媒体地址和端口范围，独立第二路返回 486。同报文重传复用应答，等待 ACK 时 500 ms 起步，上限 4 秒，32 秒超时。仅匹配 ACK 可占用编码器。支持应答前 CANCEL、BYE、授权撤销、配置代次变化、关闭和超时回收。最近 8 个已关闭 Call-ID 保留 32 秒，满时拒绝新请求；最近一笔不超过 896 B 的 CANCEL 或 BYE 可重发确认。参考 [RFC 3261](https://www.rfc-editor.org/rfc/rfc3261.html)，尚未覆盖完整 SIP 事务集或跨重启防重放。
- 试行连续 3 次媒体写入中断即停播，成功发送一帧后清零，等待关键帧期间未写入不计次。仅在模拟驱动中验证。弱网阈值和关键帧间隔须经 M2 实测复审。未引入任务、网络管理器、额外 MQTT 客户端、外设引擎或独立功能开关。

### 验证记录

| 证据 | 本轮结论 |
| --- | --- |
| [IDF 探针](../scripts/idf/probe_camera.py)，esp32c5-1.log、esp32c6-1.log | P4+C5 和 P4+C6 分别 1027 步，退出 0。ELF SHA-256 分别为 `d8a4bd28da5e9f75da87bb3b885f54f1c8668388e481b8cbb05f0173c382e5b3`、`5a4022613fac12ebe17bba456bf6932e53fa80fd4c5c2aa47609967335965358`。链接含 lwIP UDP、当时版本 SIP 解析、采集及编码入口，不调用设备。头文件摘要见各自日志开头。此后增加 Registrar、修订 Sip 和 PlayDialog，最终代码另做目标文件编译，不能把这两份 ELF 视为最终整机 |
| [主机入口](../test/unit/test_camera.py)、[报文与回环](../test/unit/cpp/camera_sip.cpp)，inputs4.json、camera4.log | 8/8 退出 0。127.0.0.1 真 UDP 回环覆盖错误来源端口、超长包、INVITE、100/200、端口重用。另用模拟传输覆盖注册挑战、错误分支、心跳、注销、目录重复、计时回绕、点播与停播、授权和开关失效、媒体写失败。FFmpeg 独立用例 45 帧、339 包，Annex B 380375 B、PS 381740 B；与 SIP 回环分开测试 |
| cross4.log、cross4.su | P4 RISC-V 工具链、Arduino P4 SDK 头和模拟驱动交叉编译通过，未链接整机。nm 显示对话对象 6648 B、注册对象 3408 B、服务对象 1320 B，合计 11376 B，不含套接字、收包缓存、驱动、媒体池及任务栈。编译器报告查询函数单帧 1232 B，点播 receive 单帧 272 B，不能当作栈高水位。生产集成须按生命周期分配并重新评估内部 RAM |
| [覆盖率登记](../scripts/validate-test-coverage.js)，validate-test-coverage4.log、test-test-coverage-validator4.log | 两者退出 0，66 文件、69 组、2523 个 Native 用例登记、82 个主机脚本、56 个关键契约。登记数不代表本轮执行了 Native |
| 失败与复跑 | 首次交叉编译在测试文件复制前取得锁，cross1.log 缺文件，复制后 cross2.log 通过。首次覆盖率检查快照缺少 src、scripts/lib、浏览器用例，两个检查共用日志名导致仅保留第二个的 .log，补齐并分开日志后第 3、4 轮通过。camera1.log、camera3.log 为早期输入 |

**未验收及后续**　本轮信令代码未接到正式固件任务、硬件档案、配置事务、API 或 Web 页面。未新增正式构建依赖或页面资源。十环境固件、Native、离线浏览器未在本轮重跑，Flash、RAM、PSRAM、DMA、栈、Web 增量及启停开销均无本轮整机对照。按第 4 节分别保留注册、通道同步、平台收流、浏览器播放、停止回收、三观看会话限制为 NOT_RUN。检测模型、现有规则及 MQTT 闭环、8/24/72 小时稳定性同样未验收。优先补齐可恢复 BSP 和主从版本，建立 M1 基线，核对目标平台认证、域、Contact、XML 编码和媒体传输组合。M2 复审和 M6 发布评审均未触发。未操作设备或生产平台，未提交、发布。

## 10. 通用开发线 · 2026-12-22 第四轮

**进度**　完成 M4 的受限 Digest 注册、单路信令与媒体调度、模拟平台回环子项。仍按方案③保留前置门槛。M0a 板级、M0b 和 M1 整机证据未齐，M2 未复审。M3 未绑定正式外设与任务池，M4 不能判为 FastBee 平台通过。ai-assistant 基线 18c86c4f，主工作区 COM3-d6 长测持锁，沿用已忽略的独立快照 fastbee-gb1843 与快照仓库锁串行执行，未操作设备或真实平台。证据目录 `artifacts/p4-camera/20261222-1927/offline/digest/`。

### 代码与集成约束

- [Digest](../include/camera/gb/Digest.h)、[ESP 密码库适配](../include/camera/gb/EspDigestCrypto.h)、[注册事务](../include/camera/gb/Registrar.h) 按 [SIP Digest](https://www.rfc-editor.org/rfc/rfc8760.html) 和 [摘要认证](https://www.rfc-editor.org/rfc/rfc7616.html) 实现受限 REGISTER。由配置固定 realm 和算法，默认 SHA-256 且须有 qop=auth。MD5 auth 和旧式无 qop MD5 分开显式选择，不自动降级；旧式模式拒绝连续复用同一 nonce。仅支持单挑战，拒绝重复参数、注入、未知扩展、仅 auth-int 和溢出。启用兼容模式前仍需核实部署版本。仅最近一次 nonce 计数，不提供跨重启保护。
- 固件采用 mbedTLS 和 esp_fill_random，须按 [P4 随机源说明](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32p4/api-reference/system/random.html) 确保熵源有效。口令为调用期间借用，摘要中间缓冲及 Authorization 临时缓冲使用后擦除，带鉴权头的事务包保留至完成、超时或停止以便原样重传。未引入明文配置或出厂凭据，受控凭据保存与更新仍未接入。UDP 对端筛选和出站注册成功均不能代替入站授权。
- [Endpoint](../include/camera/gb/Endpoint.h) 按一个已验证的外设绑定复用 [CameraService](../include/core/CameraService.h)。配置视图必须覆盖整个对象生命周期，调用方传入网络代次、独立授权和随机值。最多一个信令套接字、一个按需媒体套接字、一个 3073 B 收包缓存，每次 poll 最多读一包。网络代次不符时不向新网络发送旧注销，停用时关闭媒体并尽力注销。未增加常驻任务或独立网络管理器。[PlayDialog](../include/camera/gb/PlayDialog.h) 从持久存在的 [Uplink](../include/camera/Uplink.h) 获取下一会话序号，解决重建对话后重新从 1 计数的问题。
- [IDF 组合探针](../scripts/idf/probe_camera.py) 使用抽象板级和功能接口，实例化通用终端、服务、真实 P4 驱动的调用链并保留链接引用。不会启动联网、取帧或初始化硬件。现有正式固件未实例化终端，未增加 Web 资源或改变运行时开关。

### 本轮证据

| 证据 | 结论 |
| --- | --- |
| probe-inputs2.json、esp32c5-2.log、esp32c6-2.log、verified.log | 两个独立 P4 探针分别 1027 步退出 0，ELF SHA-256 分别为 `8a743b41b943ad72648f716d1b160ea2067ed14132f296a9b264377be74de5fa`、`34fa7ea14060cb8f2a3a6333958d292509da658b5455fa1b7cc2035a6e2efb43`。28 个探针输入及两份日志各 20 个头文件摘要均与当前工作区一致。-1.log 为早期鉴权探针 |
| inputs4.json、camera4.log | [主机测试](../test/unit/test_camera.py) 11/11 通过，25 个输入摘要一致。[鉴权与终端](../test/unit/cpp/camera_digest.cpp) 在 Windows 使用 BCrypt，Python hashlib 独立核验，随机合成测试口令经 stdin 传递。三种模式各自覆盖 UDP 注册、401、重传、200、目录与原 SN、心跳、INVITE、ACK、PS/RTP、BYE 和注销请求。仅回环套接字使用测试地址映射。非 Windows 主机测试使用 OpenSSL libcrypto，未在本轮执行 |
| camera3.log、diag.log、camera4.log | 新增回环视频测试首次失败。诊断显示 FFmpeg 默认模式将单帧补为两帧，dup=1，解封装后 H.264 完全一致。采用与 45 帧用例一致的帧率直通，新增解封装逐字节断言。最终单帧 UDP 传输 10611 B H.264、10674 B PS，解码后 460800 B YUV 与源帧完全一致。独立文件回环 45 帧、339 包通过。输入为软件生成，无真实传感器或硬件编码输出 |
| digest4.log、digest4.su、cross4.log | [共用驱动替身](../test/unit/cpp/camera_fixture.h)、[会话回归](../test/unit/cpp/camera_sip.cpp) 和终端测试 P4 交叉编译通过。nm 显示终端对象 13400 B，已含注册、对话、收包和 Digest 状态，服务对象另计 1320 B。单函数编译栈帧 poll 656 B、authorize 560 B、内部哈希调用 512 B。均不含完整调用链、实际任务栈高水位、网络栈、驱动、DMA、帧池或模型，禁止将这些数字作为整机预算 |
| validate-test-coverage4.log、test-test-coverage-validator4.log | [覆盖率登记](../scripts/validate-test-coverage.js) 及检查器自测通过。2523 是 Native 用例登记数。本轮没有重跑 Native、浏览器或十环境整机，未取得整机 Flash、内部 RAM、PSRAM 和 Web 增量 |

**剩余门槛**　待核对部署的算法与 qop、租期头、域和地址、通道映射、XML 编码、上行协议和平台观看配额。真实注册、通道同步、ZLM 收流、浏览器播放、停流回收分别为 NOT_RUN。接下来优先补齐可恢复 BSP 和 M1 关相机基线，同时继续通用外设实例、配置事务、资源准入、凭据保护与关闭回收接入。M5 的检测、规则、MQTT、API 和页面、M6 全矩阵与长测、M7 发布均未验收。未烧录、未提交、未发布。

## 11. 通用开发线 · 2026-12-22 第五轮

**范围**　M3 外设 39 的配置与资源准入、M5 外设弹窗中的固定槽位子项。沿用 ai-assistant 基线 18c86c4f。主工作区 COM3-d6 长测占用构建锁，继续使用独立快照 fastbee-gb1843 和该快照的仓库锁串行运行，证据目录 `artifacts/p4-camera/20261222-2005/offline/slot/`。未烧录、未访问真实平台、未提交或发布。

### 外设与资源管理

- [BoardProfile](../include/core/BoardProfile.h) 在摄像头构建中引用一个可选的 [Slot](../include/camera/Slot.h)。要求槽位标识带板卡 key，最多 24 个固定 GPIO。每个 GPIO 都须有板级声明、硬禁用普通用途、无额外风险且能力匹配。拒绝重复 GPIO。首版只接受独占布线，未实现 SCCB 共享与扩展槽组合。无验证标志或无所有者时不开放配置。未给任何真实板卡补写未知参数。
- [PeripheralTypes](../include/core/PeripheralTypes.h)、[PeripheralConfig](../include/core/PeripheralConfig.h)、[CameraPeripheral](../include/core/CameraPeripheral.h) 复用类型 39 和参数联合体。外设只存 `params.slotId`，`pins` 必须为空。ID、名称、类型和 enabled 沿用原字段。插槽和平台标识分离，不允许通过编辑切换为其他类型或更改逻辑 ID。
- [表单](../src/core/PeripheralParamApply.cpp)、[校验](../src/core/PeripheralManagerValidation.cpp)、[资源规划](../src/core/PeripheralResourcePlanner.cpp)、[声明](../include/core/PeripheralResourcePlanner.h)、[管理器](../src/core/PeripheralManager.cpp)、[保留脚检查](../src/core/PeripheralManagerDiagnostics.cpp) 和 [持久化](../src/core/PeripheralManagerPersistence.cpp) 复用原路径。固定槽位与板载接线持续保留，禁止第二实例，运行资源按需申请。所有者接口仅约定非阻塞绑定、确认退役及引用检查。正式板级所有者、真实规则和通道的引用查询尚未实现。
- [目录](../src/network/handlers/PeripheralCatalogRoutes.cpp) 与 [列表和详情](../src/core/PeripheralRouteMapper.cpp) 读取同一档案和功能管理器。复用 [外设弹窗](../web-src/modules/runtime/peripherals.js) 与 [预检及保存](../web-src/modules/runtime/peripheral-save.js)，显示只读槽位及固定 GPIO，旧绑定与当前槽位不一致时拒绝提交。[模块构建](../scripts/build-web-modules.js) 和 [私有属性审计](../scripts/web-private-properties.js) 在原源码审计后按编译宏裁剪。保留未编译固件已有的不可用类型 39 占位。未新增摄像头独立页面、路由、播放组件或 API。

### 测试与故障记录

- [导入测试](../test/unit/test_peripheral_config_import.py)、[导入夹具](../test/unit/cpp/peripheral_config_import_harness.cpp.in)、[合成插槽](../test/unit/cpp/camera_slot.h) 使用合成板卡和替代所有者，运行真实 ArduinoJson、导入、保存和规划器。覆盖 10 个固定引脚、预检、重复实例、错误板卡、引脚注入、引用保护、原子提交失败和保存回读。未调用硬件。首次测试用 clear 误造 null，slot1.log 记录失败，改为实际空数组后验证删除引用拦截。
- slot2.log 中两项冻结源码契约拒绝未登记的编译分支。补充 [持久化](../test/unit/test_peripheral_persistence_roundtrip.py)、[目录](../test/unit/test_peripheral_resident_shared.py)、[固定字段](../test/unit/test_peripheral_route_fixed_json.py) 的精确分支预期，保留原快照、旧字段计数和逐字节比较。slot3.log 定向复测 10 项通过。新增 [覆盖率登记](../scripts/validate-test-coverage.js)。
- 首次直接调用 Node 缺少 Python 包装器提供的 SD 模式输入，browser1.log 失败。改回标准入口且使用跟踪的 assets/favicon.ico，web2.log 中 18 项通过。[Chromium 用例](../test/unit/test_web_private_properties.cjs) 使用合成能力和真实压缩模块，在 390/1440 宽度验证表单状态、预检载荷及跨板拒绝，未验证真实设备页面。两种正式 Web 构建均通过质量门禁。native1.log 为 2523/2523 通过，覆盖率及验证器自测退出 0。
- 首次新环境安装依赖，ESPAsyncWebServer 先解析到 AsyncTCP 3.6.1，随后安装了独立 3.5.0 副本，补丁检查拒绝 3.6.1，见 matrix1.log。核实各正式环境已有缓存的 AsyncTCP 3.5.0 和 ESPAsyncWebServer 3.12.0 后复制到隔离目录，通过 PLATFORMIO_LIBDEPS_DIR 指向副本，见 pins2.log。未放宽补丁准入。全新安装的解析次序风险仍需单独跟踪。

### 正式环境与离线验证

- matrix2.log 中 test-all.ps1 -Checks build 串行耗时 4114.45 秒，退出 0。十个原环境分别通过应用、LittleFS 和产物校验。matrix2-input.json 和 matrix2-after.json 的 SHA-256 均为 `076C95C5C122636C1BABA8333B526C5F20FEBA6657B472CC5F4D44B600B21257`，workspace-final.log 复核 901 项与主目录一致。保留原有 volatile、OneWire 和多版本 PIO Core 警告。
- sizes.json 含镜像摘要。下表单位 B，应用取 firmware.bin 长度，静态 DRAM 只合计 ELF 的 .dram0.data 与 .dram0.bss，Web 合计含清单和源资产。无同条件旧版应用和 ELF 对照，不能据此声称固件零增长，也不能推算实际可用堆和 PSRAM。

| 环境 | 应用 | 静态 DRAM | Web 总计 | 其中 gzip |
| --- | ---: | ---: | ---: | ---: |
| esp32-F4R0 | 3334608 | 75975 | 319565 | 313718 |
| esp32-F8R0 | 3600416 | 77527 | 332212 | 326258 |
| esp32-F8R8 | 3609616 | 77575 | 332206 | 326260 |
| esp32c3-F4R0 | 3339920 | 63705 | 321960 | 316086 |
| esp32c6-F4R0 | 3346144 | 70464 | 319565 | 313716 |
| esp32c6-F8R0 | 3602864 | 70960 | 330979 | 325021 |
| esp32s3-F8R0 | 3521216 | 73804 | 375932 | 369874 |
| esp32s3-F8R8 | 3525760 | 73890 | 375917 | 369867 |
| esp32s3-F16R0 | 3521232 | 73804 | 375931 | 369872 |
| esp32s3-F16R8 | 4270976 | 104976 | 380614 | 374516 |

- pruning.log 记录两个外设模块关闭相机后的源码与 HEAD 一致（统一换行），十套产物解压检查均未检出插槽字段及标记。web-deltas.log 与第 8 节后测样本比对，C3-F4R0 和 S3-F16R8 总量分别 +15、+27 B。正式打包的 capabilitySource 为 platformio-resolved-build-flags，较直接用 platformio.ini 的清单长 17 B。另用相同直接构建入口复测（*-direct-delta.log），分别为 321943、380577 B，比第 8 节后测 -2、-10 B。仅首页和 SW 摘要不同，两个外设模块摘要一致。未将首页变化归因于摄像头。
- enabled1.log 使用 esp32-F8R0 的交叉编译参数及模拟能力、成本宏，对 9 个相关源文件执行 -fsyntax-only，9/9 退出 0。仅验证宏开启分支语法，未链接，模拟值不可作为生产板级验证或预算依据。
- offline1.log 离线 Playwright 378/378 通过。slot4.log 最终定向回归 121 项通过，含外设、Web 契约和摄像头测试，覆盖模拟 SIP 对话、Digest 注册、UDP 回环、PS/RTP 与视频解码。离线媒体样本 45 帧、339 包。未进行生产平台操作。

**后续与风险**　本轮只覆盖 M3/M5 可独立验证部分及 M6 原环境构建子项。M0a/M1 仍缺可恢复原厂工程、硬件档案、主从版本与实板联网基线。M2 需实测关闭、待机、检测、直播、异常及释放后的内部堆、连续块、PSRAM、DMA、栈、CPU、网络，再技术复审。M3 后续补正式所有者、引用与热释放、配置版本回读、降级至无相机固件的配置保护。M4 真实注册、通道同步、平台收流、浏览器播放、停止回收与三观看会话上限分别为 NOT_RUN。M5 尚缺统一摄像头页、受控 API、检测模型及规则和 MQTT 闭环。M6 设备、故障注入及 8/24/72 小时未验收，未进入发布评审和 M7。

## 12. 配置降级保护与原环境复建 · 2026-12-22 至 23 日

在 ai-assistant 继续实施 M3。证据目录 `artifacts/p4-camera/20261222-2156/offline/protection/`。本节对应收到原厂资料前冻结的隔离构建输入，不能代替第 13 节新代码的验证。

- [外设管理器](../include/core/PeripheralManager.h)、[事务入口](../src/core/PeripheralManager.cpp)、[持久化](../src/core/PeripheralManagerPersistence.cpp)、[相机参数](../include/core/CameraPeripheral.h) 新增只读保护。启动加载失败时保护旧文件。容量截断前检查相机记录，未编译、跨板、重复或无法还原时保留原文件，跳过不兼容相机，继续加载其他外设。拒绝覆盖整个外设文件的增删改、扩展器组操作和配置导入。恢复方式为使用兼容固件和正确板级档案重新加载。相机编译下普通保存增加 128 B 缓冲逐字节回读，关闭临时文件后校验再原子替换。未把读回等同于物理动作。
- 测试修改为 [导入](../test/unit/test_peripheral_config_import.py)、[夹具](../test/unit/cpp/peripheral_config_import_harness.cpp.in)、[持久化](../test/unit/test_peripheral_persistence_roundtrip.py)、[往返夹具](../test/unit/cpp/peripheral_persistence_roundtrip_harness.cpp.in)、[槽位](../test/unit/cpp/camera_slot.h)、[扩展器组](../test/unit/cpp/mcp_group_activation_harness.cpp) 及 [覆盖登记](../scripts/validate-test-coverage.js)。tests3.log 最终 79 项通过，含临时文件截断、等长篡改、换板、未知字段和只读拒写。syntax3.log 两个源文件各按相机开关两种分支语法通过。隔离 CI 输入过旧导致 validate-test-coverage3.log 失败，同步后覆盖检查与检查器自测第 4 次均退出 0。
- 使用第五轮锁定的 PIO 依赖副本，显式运行 `scripts/test-all.ps1 -Checks build -Framework pio`。matrix.log 首轮十环境通过，随后 native.log 为 2523/2523。Native 后原 ELF 不在缓存，首次 sizes.json 的 RAM 零值及其差值全部作废。matrix2.log 同源重建十个应用、LittleFS 及产物校验通过。before.json、after.json、before2.json、after2.json 的 904 个输入清单 SHA-256 均为 `7A0E69BBB83F6C6F292F199594F6C8F82DCE1037081F8EBAD33FD97715D1792A`。其他任务在主目录修改的构建、部署、验证脚本未回写至冻结快照。
- 以下取 sizes2.json 和各 *-sections2.log，单位 B，差值对比第 11 节，静态 DRAM 同口径。镜像差异是两次构建总体变化，不能单独归因于相机业务。未测实机 PSRAM、连续块或启停开销。

| 环境 | 应用 | Δ应用 | 静态 DRAM | Δ静态 DRAM | Web | ΔWeb |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| esp32-F4R0 | 3335008 | 400 | 75975 | 0 | 319570 | 5 |
| esp32-F8R0 | 3600816 | 400 | 77527 | 0 | 332214 | 2 |
| esp32-F8R8 | 3609984 | 368 | 77575 | 0 | 332207 | 1 |
| esp32c3-F4R0 | 3340240 | 320 | 63705 | 0 | 321960 | 0 |
| esp32c6-F4R0 | 3346272 | 128 | 70464 | 0 | 319569 | 4 |
| esp32c6-F8R0 | 3603200 | 336 | 70960 | 0 | 330984 | 5 |
| esp32s3-F8R0 | 3521552 | 336 | 73804 | 0 | 375919 | -13 |
| esp32s3-F8R8 | 3526080 | 320 | 73890 | 0 | 375928 | 11 |
| esp32s3-F16R0 | 3521552 | 320 | 73804 | 0 | 375922 | -9 |
| esp32s3-F16R8 | 4271328 | 352 | 104976 | 0 | 380615 | 1 |

## 13. 原厂资料接入与通用集成 · 2026-12-22 至 23 日

**M0a 新证据**　用户提供本地 ESP32P4C5-Cam 视觉模块原厂资料。仅只读提取接线与版本，不复制工程、不读取或使用现场账号。以下路径相对资料根目录。证据目录 `artifacts/p4-camera/20261222-2339/offline/integration/`，隔离构建锁排队首次超时 7200 秒，重新排队后获得，未删锁。

| 来源 | 可确认内容与边界 |
| --- | --- |
| 3.使用教程/ESP-IDF例程/Image_transmission_function_AP、Image_transmission_function_STA | 原生 P4 主机 C 源码，含网络启动和 V4L2 MMAP。两份 dependencies.lock 均锁 IDF 6.1.0、esp_video 与 esp_cam_sensor 2.0.1、esp_h264 1.0.4、ESP-Hosted 2.12.3、esp_wifi_remote 1.6.4。AP 与 STA 的 factory 偏移分别为 0x10000、0x20000，禁止互刷 |
| 两份 sdkconfig、4.技术参数&原理图&三维模型/SCH_ESP32P4C5-CAM Module_V1.0.pdf 第 1、2 页及 Carrier Board 第 1 页 | GC2145、MIPI CSI、RGB565、SCCB I²C0 SDA28 SCL29 100 kHz，独立 Y2 24 MHz，不驱动未装接的复位与掉电脚。默认 800×600@30，候选选择原厂支持的 640×480@15。C5 SDIO1 4 位 40 MHz，CLK18 CMD19 D0～D3 为 14～17，GPIO50 经 R61 至 C5_EN，驱动配置高有效延时 700 ms，禁止自行推断手动复位操作 |
| 原厂目标与本机 SDK | 16 MB Flash DIO 80 MHz、PSRAM 200 MHz 是构建配置，PSRAM 容量待实测。P4 rev 1.x 不能外推至 3.x。本机 Arduino 3.3.8 的 IDF 兼容范围不含 6.1，采用独立 5.5.4 验证。通用 P4 variant 可能覆盖 RESET 为 54，实验 variant 需显式校验所有七个信号 |
| 1.产品简介/1.2 上手使用.pdf 第 1 页 | 指向离线固件烧录 ESP32P4C5Mini_Factory_20260918.bin。当前包中缺该镜像和 C5 从机固件，未知实际从机版本及可恢复性。示例源码未获得整体再分发许可，未打入仓库 |

[原厂核验脚本](../scripts/idf/camera_bsp.py) 对 AP/STA 和共享视频组件生成输入摘要。audit-1.log、bsp-1.log、arduinotest-1.log 退出 0。M0a 仍为部分通过，M0b 依赖实物，M2 成本复审和 M6 发布评审均未触发。

### 本轮文件与状态

- **板级与驱动**　[板卡档案](../include/camera/boards/HiwonderP4C5Cam.h)、[档案声明](../include/core/BoardProfile.h)、[档案选择](../src/core/BoardProfile.cpp)、[芯片识别](../include/core/ChipConfig.h)、[启动 BT 能力守卫](../src/main.cpp)、[CSI](../include/camera/p4/CsiSource.h)、[V4L2](../include/camera/p4/VideoCapture.h)、[驱动](../include/peripherals/drivers/P4CameraDriver.h)、[检测入口](../include/camera/p4/PersonDetector.h)。固定 GPIO 与网络信号留在板级，未核实的 GPIO 不开放。RGB565LE 在采集帧内转换为硬件编码器需要的 O_UYY_E_VYY，V 分量临时空间 320 B。候选 3 个 640×480×2 采集缓冲及 460800 B 编码输出共 2304000 B，检测采样另需 224×224×2 = 100352 B。只是按尺寸算出的下限，不包含驱动、DMA、模型、堆碎片、网络及任务栈。
- **M3/M4**　[插槽](../include/camera/Slot.h)、[资源生命周期](../include/core/CameraService.h)、[实例所有者](../include/core/CameraSlotOwner.h)、[通道](../include/core/CameraChannel.h)、[GB28181 终端](../include/camera/gb/Endpoint.h)、[目录](../include/camera/gb/Messages.h)。按代次、资源余量和对端授权准入，用户停止请求绑定当前会话。网络变化、摄像头关闭时回收，清理超时禁止另开。故障候选为 3 秒无有效帧、恢复连续 3 帧。主机用例验证期望行为，生产板缺少实测资源与受信网络授权，不安装生产所有者。
- **通道设置**　[字段验证](../include/camera/ChannelConfig.h)、[版本草案](../include/camera/ChannelSettings.h)、[存储](../include/core/CameraSettingsStore.h)、[路由](../src/network/handlers/CameraRoutes.h)、[注册](../src/network/handlers/FeatureRouteHandler.cpp)、[API 矩阵](../scripts/device-api-test-matrix.json)。复用 ConfigTransaction 和受控接口。使用设备 NVS 独立单值一并保存通道与凭据，避免版本跨文件错配，不进入配置下载、出厂数据或 MCP。最大 2048 B，版本冲突拒绝，写后回读不明返回未知，禁止自动重放。密码留空保留，换认证目标须重新设置或清除。未证明 NVS 已加密。配置保存后需重启，运行中拒绝直接换参。设备擦除、断电及升级恢复均待验证。
- **M5 事件**　[八类来源](../include/camera/Events.h)、[校验](../include/core/PeriphExecConfigValidation.h)、[规则存储](../src/core/PeriphExecConfigStore.cpp)、[动态目录](../src/network/handlers/PeriphExecRouteHandler.cpp)、[管理器](../src/core/PeriphExecManager.cpp) 及[声明](../include/core/PeriphExecManager.h)、[调度](../src/core/PeriphExecScheduler.cpp)、[执行](../src/core/PeriphExecExecutor.cpp)、[来源令牌](../include/core/UartEventOrigin.h)、[来源复核](../src/core/PeripheralManagerUART.cpp)。沿用规则触发类型 4、动作 21 与原 MQTT 客户端，拒绝伪造来源、过期事件和未知目标兜底。首版检测采样最高 2 Hz，单槽，默认不并发。原厂 pedestrian_detect 锁定组件 0.3.3、esp-dl 3.3.14，目录中的姿态模型不能充当行人模型。尚未用目标权重进行真实推理，未完成快捷模板的跨文件原子保存，未确认所有动作组合。
- **页面与裁剪**　[摄像头页面](../web-src/pages/camera.html)、[运行模块](../web-src/modules/runtime/camera.js)、[导航](../web-src/index.html)、[模块加载](../web-src/js/module-loader.js)、[页面状态](../web-src/js/state.js)、[Web 档案](../scripts/web-profile.js)、[构建模块](../scripts/build-web-modules.js)、[资源报告](../scripts/web-asset-report.js)、[私有字段](../scripts/web-private-properties.js) 和 [生成表](generated-build-capabilities.md)。通道与平台、事件与联动、运行诊断采用现有页面样式。只读状态和管理员更改分开，无嵌入播放器。
- **构建和测试入口**　[视频探针](../scripts/idf/probe_camera.py)、[Arduino 探针](../scripts/idf/probe_p4_arduino.py)、[业务源码探针](../scripts/idf/probe_p4_application.py)、[原子指令检查](../scripts/idf/probe_p4_atomic.py)、[Arduino 依赖锁](../scripts/idf/p4-arduino.lock)、[业务依赖锁](../scripts/idf/p4-application.lock)。测试在 [test_camera.py](../test/unit/test_camera.py)、[BSP](../test/unit/test_camera_bsp.py)、[Arduino](../test/unit/test_p4_arduino_probe.py)、[应用](../test/unit/test_p4_application_probe.py)、[UI](../test/unit/test_camera_ui.cjs)、[Web 组合](../scripts/test-web-capability-build.js)、[Web 档案](../scripts/test-web-profile.js)、[覆盖率](../scripts/validate-test-coverage.js)。夹具为 test/unit/cpp/camera_{board,capture,channel,detector,event_rules,owner,service,settings}.cpp、action21_single_publish_harness.cpp.in 及 test/unit/fixtures/camera/nvs.h。

### 验证及故障追踪

| 证据 | 本次结果 |
| --- | --- |
| camera-1.log、ui-1.log | 18 项定向测试通过。包含两种人形裁剪、合成板卡、故障注入、UDP 回环、摘要注册、真实解码和模拟 NVS。动作 21 原矩阵 404、含摄像头 425 个用例，拒绝 4 个故意破坏保护的变体。仅模拟 MQTT 接收端 |
| syntax-1.log、events-1.log | 10 个源文件按开关各运行一次，20 次语法检查退出 0。复用第五轮交叉编译模板及模拟成本，不能当作 P4 整机证据 |
| validate-device-api-matrix-1.log、validate-test-coverage-1.log、test-test-coverage-validator-1.log | API 矩阵 74 项登记，覆盖率及检查器自测通过。未向设备发送请求 |
| test-web-profile-1.log、test-web-capability-build-1.log、test-web-quality-gate-1.log、totals-2.json | 12 次干净组合构建及质量门禁通过。同一合成环境仅切换相机宏，Web 143053 → 150560 B，gzip 138000 → 145465 B，增量分别为 7507 与 7465 B，专属资源 7073 B。未编译不含专属页面和脚本。生成能力表首次陈旧，已通过生成器 --write 和 --check |
| offline-4.log | 离线 Playwright 378/378 通过。另以模拟 API 在 Chromium 360、390、1440 像素宽度验证相机配置、凭据留空、冲突、离页及停流 |
| p4-1.log | 原厂档案参数与解析后 sdkconfig 一致，P4 视频探针 1028 步链接，ELF SHA-256 `93b12f3d8029d9874cf91a819c37fee9f461e75c82811435f07ce83d8b8de11c`。只保留调用链链接引用，不启动硬件 |
| arduino-1/2/4.log | 首次无法连接组件仓库，第二次显式 REQUIRES 导致未继承 esp_wifi_types.h，改用 IDF main 自动依赖。第四组 Arduino 3.3.8 + IDF 5.5.4 + WiFi Remote + ESP-Hosted 与板级档案 ELF 链接通过，SHA-256 `4be61503980b772716b9b0832b48ec750b8870d35e75d2b012d6d3d8847040d7`。未初始化 C5 |
| application-1.log、atomic-3.log、atomunit-3.log | 首次应用归档有 77 处原子存储准入错误。核对 IDF 5.5.4 soc.h、esp_memory_utils.h 和 newlib 的 esp_stdatomic.h，内部 DRAM 区间 [0x4ff00000,0x4ffc0000)，不含外部 RAM。用 P4 真实 cxxflags、GCC 14.2、-Og 编译核验 bool lbu/sb 与 32 位 lw/sw、lr.w/sc.w、amoadd.w，未调用外部锁，17 项测试通过。仅此候选入口通过代码生成检查后允许 P4 内部原子存储，保留双端地址检查和分配失败保护。LR/SC 仍可能重试，不对 64 位或一般字节 CAS 作保证。application-3.log 再次遇组件仓库连接失败，后续采用已解析的锁文件 |


## S06 联合记录 · 2026-12-23 · 微雪 P4 与 C6

关联[三仓计划](device-display-p4-mcp-execution-plan-20261222.md)的 S06、S07、M0a～M2。以下是可独立复验的资料与编译工作，未替代幻尔 P4+C5 的原厂基线。未操作设备，未生成可发布的 P4 合并镜像。

### 板型与差异

[产品资料](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-7B/)、[原理图](https://www.waveshare.net/w/upload/e/e3/ESP32-P4-WIFI6-Touch-LCD-7B.pdf)、[厂商 Gitee](https://gitee.com/waveshare/ESP32-P4-WIFI6-Touch-LCD-7B) 和 [GitHub 示例快照](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-7B/tree/452e998af0fdf200f9ce154efb1f5509854b8b6b/examples)分开核对。图纸 SHA-256 为 `d577a6a8d4caafceea1e6770c8877c32db88a8359c67e2285de2ed9dc156dc21`。实际 PCB 丝印、P4 修订及 C6 从机固件尚未确认。

| 项目 | 可复查输入 | 限制与待验证 |
|---|---|---|
| SKU | 32510 对应 7B，32511 对应带 OV5647 套件的 7B-C。候选容量 `esp32p4-F32R32` | 共享容量不等于同一镜像。不能仅凭相机座或 I²C 应答识别传感器 |
| 主控 | P4 32 MB Flash、32 MB PSRAM 作为资料规格。示例区分早期 1.3 和 v3 组 | IDF 5.5.4 的早期探针使用 REV_MIN_100 和小于 v3 条件，v3 组使用 REV_MIN_300。编译分组不能证明具体硅片修订、总线或容量 |
| 网络 | P4 SDIO D0～D3 为 GPIO14～17，CLK18、CMD19，C6 使能 GPIO54，GPIO6 另接 C6 IO2 | 幻尔 C5 的复位脚为 50，不能沿用。厂商 STA 示例关闭 SoftAP。探针开启 SoftAP 并禁止传输失败自动复位主机。须验证 AP、STA、APSTA、断线和从机失联 |
| 显示 | EK79007、1024×600、双通道 MIPI DSI。厂商色块例程指定 LCD 复位 33、PHY LDO3 2500 mV，示例背光脚为 -1，图纸 R48 接 32 | 组件 2.0.2 的 60 Hz 模板为 52 MHz、每通道 900 Mbps。Arduino 示例参数另核 1 Gbps。须按目标验证电源、时序、背光极性、旋转及停屏顺序 |
| 触摸 | 图纸 R54 接复位 23，INT 引到测试点。Arduino 轮询示例不指定复位和中断。GT911 候选地址为 0x5D、0x14 | 不把测试点当作 GPIO。触摸、音频、外接 I²C 和相机 SCCB 共用 SDA7、SCL8，尚未接入共享仲裁，不能注册成独占固定槽 |
| 其他 | RS485 候选主控 TX27、RX26、自动方向。CAN 候选 TX22、RX21。SDMMC 占用 39～45，音频 9～13 及功放 53 | 板档冻结引脚并拒绝通用分配。需核对收发器、终端、SDIO 与存储控制器、供电域及 DMA，保留 USB 与启动脚 |

### 离线复验及下一关

[板级档案](../include/camera/boards/WaveshareP4Touch7B.h)只在探针显式选择产品号时可用。两款均为 UNVERIFIED，未加入默认推荐或自动烧录。板型冲突、错误目标、未知编号及强开相机业务宏必须编译失败。相机套件仅链接视频库并检查 CSI、OV5647 选项，不创建采集源。早期初探包含 SDK 默认 DVP，第二轮显式关闭 DVP。OV5647 的 SDK 默认档位不等于 M2 要求的实际输出画质。

在持项目锁且依赖符合 `scripts/idf/requirements.txt` 的环境中执行 `python scripts/idf/probe_waveshare_7b.py 7b 3.0`。套件参数可换 `7b-c`，修订参数可换 `1.3`。探针复用 IDF 5.5.4 和受控工具链，校验 Hosted 2.12.3、Wi-Fi Remote 1.4.2、EK79007 2.0.2、GT911 1.2.2，摄像头套件额外校验 esp_video 2.6.0。与厂商 STA 的 Hosted 1.4 系列及 Remote 1.2.5 分开记录。直接依赖受校验，传递依赖以该次锁摘要留证。探针只验证解析值、字段可编译及符号链接，未执行面板模板检查函数或初始化硬件。

证据根为 `artifacts/display-p4/run-2231/`。主机测试 `v7-unit1.log` 3 项通过。各组 `v7-<套件>-<修订>-2.log` 和配套 `.rc` 记录独立构建。单帧 RGB565 需 1,228,800 B，RGB888 需 1,843,200 B。双帧加倍，另计条带、转换、DMA、对齐、触摸、编码器与 TLS 重连峰值。以上是像素净载荷估算。未取得各模式下内部 RAM、最大连续块、DMA、PSRAM、任务栈和退出后残留，不能用两个单项测量推导组合通过。

M0b 需要同机原厂基线及恢复路径。M1 需要主从兼容、断连恢复和现有业务证据。M2 技术审核前不放行显示与采集并行、检测或本地预览。M3～M6 的独立模拟和既有代码按各自证据保留，真实平台与设备长测为 NOT_RUN。M7 未批准。

## 14. 摄像头集成复核与正式环境分批回归 · 2026-12-23

以下为第 13 节的续验，证据沿用 `artifacts/p4-camera/20261222-2339/offline/integration/`。与并行屏幕工作隔离，未改写其他任务的源文件。各次结果仅覆盖对应快照。

### M0a 与 M3～M5 离线证据

- `application-5.log` 使用解析后固定的 14 个注册组件及 IDF 依赖锁，P4、IDF 5.5.4、Arduino 3.3.8 在相机关、OTA 关闭的候选配置下完成 1472 步。191 个应用源文件编译归档为 libmain.a，条件编译排除的路径不计入通过范围。源码、依赖锁和归档 SHA-256 依次为 `032e98d026686d43117d2cd412316cf7d361b3a1a5a8591bbcd40392686f5a11`、`4397bb8875ac01a84c1fa050e901a4701a9e22af782a39eedee74a3310fcc1a8`、`479552c3e596f610f40f42f180dc5394c8d0606c87cd55db653b670ac770e961`。临时探针仅留摘要和日志。没有整机链接、分区或启动结论。
- 通道字段序列化显式复制字符数组，覆盖草案释放后读回。继承第 13 节离线测试，`final-6.log` 129 项通过，包括回环、FFmpeg 解码、配置与契约。功能路由开关两种语法检查及能力表校验通过。注册、目录、收流、浏览器播放四项真实平台结果均为 NOT_RUN。模拟动作 21 未证明真实 MQTT 到达或物理动作。
- `native-6.log` 首次在屏幕卡片指针夹具处退出 3221225477，按主工作区已更新夹具同步测试输入。保留首次故障，`native-inputs-7.json`、`native-7.log` 记录复测 2523/2523 通过。

### M6 编译回归与成本

采用 PlatformIO 持锁串行构建。首批 `matrix-final.log` 前六个环境各通过产物校验，随后 S3 在屏幕指针数组的范围循环处编译失败。同步主工作区已有的 ScreenRuntime.cpp 按 cardCount 遍历修复、HiwonderP4C5Cam.h 芯片宏和 PeriphExecRouteHandler.cpp 触发预检，`matrix-s3.log` 续跑四个 S3 全通过。两批构建前后摘要分别保持 `3FDA9D0301ED944BF9463116BA0C337E2BA96BDEACB340A55E3D4DDFDA09C0C0`、`0E78626EF43FD8C20F9D3D45A4D8A3354C0FC9D0013F89EA8154744FF7829A72`。未完成单一输入全矩阵发布复验。十份 Web 清单均为 camera=false，未发现专属文件，见 `prune-8.log`。

单位 B。以第 12 节 sizes2.json 为基准，详见本轮 sizes.json、各环境 sections.log 及 bin 摘要。应用为 firmware.bin，静态 DRAM 为 ELF 的 data 与 bss 对应段，Web 为 www 文件总量。两轮都裁剪摄像头，差值含并行屏幕等工作，不能据此估计摄像头运行成本。

| 环境 | 应用 | Δ应用 | 静态 DRAM | ΔDRAM | Web | ΔWeb |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| esp32-F4R0 | 3335168 | 160 | 75975 | 0 | 319578 | 8 |
| esp32-F8R0 | 3601072 | 256 | 77535 | 8 | 332226 | 12 |
| esp32-F8R8 | 3610176 | 192 | 77575 | 0 | 332217 | 10 |
| esp32c3-F4R0 | 3340704 | 464 | 63705 | 0 | 321972 | 12 |
| esp32c6-F4R0 | 3346720 | 448 | 70464 | 0 | 319579 | 10 |
| esp32c6-F8R0 | 3603664 | 464 | 70960 | 0 | 330992 | 8 |
| esp32s3-F8R0 | 3528480 | 6928 | 73844 | 40 | 376700 | 781 |
| esp32s3-F8R8 | 3533136 | 7056 | 73930 | 40 | 376693 | 765 |
| esp32s3-F16R0 | 3528480 | 6928 | 73844 | 40 | 376684 | 762 |
| esp32s3-F16R8 | 4278608 | 7280 | 105024 | 48 | 381375 | 760 |

### 分批回归后的定向复测

- `sync-8.json` 固定补入 ChipConfig.h 依赖的 probe_camera.py、诊断状态不可用时保留堆指标并隐藏无效会话的 camera.js 和相应 test_camera_ui.cjs。该批代码与上述固件输入分别记录。`current-8.log` 10 项通过，`events-8.log` 外设执行路由两种开关语法检查通过，`video-8.log` 原厂档案 P4+C5 视频探针 1028 步链接通过，ELF SHA-256 `3f533347d3957c0349b03d0d6f7a6ac810b1aaba484c3428ba55e2e9e90225fb`。没有向设备写入。
- `web-8.log` 12 组干净构建通过。最新 `totals-9.json` 同一合成环境切换相机，Web 143051 → 150703 B（+7652），gzip 137998 → 145608 B（+7610），专属文件 7203 B。实际固件 Flash、开关时内部 RAM、最大块、DMA、PSRAM、栈、CPU、带宽、退出残留和故障恢复依然待测。
- 下一步先取得同版本原厂恢复镜像、C5 从机版本与实物，完成 M0b 基线、M1 联网与兼容复测、M2 单路采集编码资源原型及技术复审。P4+C6 仍须独立核验。保留 UNVERIFIED 与默认关闭，暂不安装生产实例所有者。待补受信网络及引用提供者、主任务启停与异常回收、行人权重实测和快捷模板事务。平台版本、单路上行与平台三观看会话上限、真实 MQTT 与联动、8/24/72 小时稳定性均待验证。M6 发布评审与 M7 未放行。

## 15. 通道运行时和联动集成 · 2026-12-23

本节证据位于 `artifacts/p4-camera/20261223-1222/offline/`。仍按 M0a、M0b 和 M2 各自准入条件区分实验与可部署状态。未访问设备、串口或在线业务平台。

- M0a 在 [应用探针](../scripts/idf/probe_p4_application.py) 中增加独立 `--elf` 和 `--camera-syntax` 路径。前者使用固定依赖、Arduino 自动启动和完整业务入口，P4 专用 [OneWire 适配](../patches/libdeps/onewire-p4-gpio.inc) 仅写入临时依赖副本。后者使用模拟成本且核查每条命令含 -fsyntax-only，禁止与链接同时使用。首次 `elf-1.log` 到第 1734 步链接失败，Arduino NetworkClientSecure 缺失 11 个实现符号。按随 SDK 提供的 P4 sdkconfig 补齐 mbedTLS 编译选项并校验解析值，不设置任何 PSK 或放松证书校验。
- M3～M4 [CameraRuntime](../include/core/CameraRuntime.h) 在框架初始化读取版本配置，由既有 network_update 检查 RuntimeFeatureManager，按需启动单任务。断网、换地址及 1500 ms 未刷新时，[网络快照](../include/camera/NetworkLease.h) 失效，SIP 和 RTP 每个包发送前复查对端。仅接受有有效地址和掩码的 STA，其他链路待适配。[P4 平台](../include/camera/p4/CameraPlatform.h) 接入 CSI、DMA 缓冲、单编码器、检测槽、堆和栈预算、规则引用与事件分派。实测门槛未填写，生产档案继续拒绝安装所有者。硬件熵源、DMA 一致性、模型健康回调、系统负载下的时序均未放行。
- [通道保存](../src/network/handlers/CameraRoutes.h) 在落盘前阻止新会话，写后未知同样禁止恢复旧账号。管理员主动解绑时以递增版本替换通道和凭据，重启后才可删除无规则引用实例。禁用规则仍保护引用，导入等待重启时禁止新增旧相机来源。首次主机测试中 [运行时](../test/unit/cpp/camera_runtime.cpp) 与故障场景通过，UI 夹具返回页面未模拟重新挂载导致超时。直接运行私有属性脚本缺少 SD 夹具变量，改用原 Python 入口。`web-2.log` 发现合并入口未向私有压缩器传能力表，启用相机时也会移除草稿，已修正 [构建脚本](../scripts/build-web-modules.js)。保留失败证据。

### 集成验证及剩余边界

- `elf-3.log` 复测成功。191 个应用源文件、258 个第三方编译单元，1734/1734 步，实际链接 P4 基础应用并通过 app_main、setup、loop、DNS 包装及 ESP-Hosted 入口符号检查。输入 SHA-256 `2f21843800987e043bd1393e0b8316ebc634cc046256a5547afc7a073f5480c5`，依赖锁 `4397bb8875ac01a84c1fa050e901a4701a9e22af782a39eedee74a3310fcc1a8`，ELF `0ce73bf994fe6baf56ab7e95dd79e2ee4a6172cba100e6f4761de437287e4817`。静态段 .flash.text 2910806 B、.flash.rodata 1020392 B、.iram0.text 97886 B、.dram0.data 16880 B、.dram0.bss 40060 B。该结果仅适用于相机关的候选配置。段大小不代表固件镜像体积或运行可用内存。探针不选发布分区，不交付可烧录文件。
- `syntax-2.log` 暴露 Arduino IPAddress 和 lwIP 的 INADDR_NONE 声明顺序冲突。在平台适配入口先引入 Arduino.h。`syntax-4.log` 使用相机开启、模拟资源值，对 191 个 P4 应用单元及额外开启人形的板级实例化共 192 项语法检查通过。未生成应用对象，未链接摄像头开启版本。
- M5 [条件实现](../include/core/CameraCondition.h) 在已有事件的 operatorType 与 compareValue 中保存可选条件。空值沿用既有行为。支持运行中、注册、上行、检测、有人、当前人员状态持续秒数、本期次数。布尔允许等于与不等于，整数允许 6 种比较。使用 [原有来源记录](../include/core/UartEventOrigin.h) 传递条件，摄像头裁剪时不增加该字段。采样失效、切换绑定、配置代次变化、状态未知均拒绝比较，含不等于。按来源复核入队和子规则，保留 Modbus 物理 UART 写票据要求，摄像头事件不能冒充物理 UART 授权。
- [摄像头页面](../web-src/modules/runtime/camera.js) 从已启用的类型 60 设备事件中选目标，复查同一来源规则及当前客户端启用的 MQTT 事件主题数。仅预填一份默认停用且不上报的 [外设执行草稿](../web-src/modules/runtime/periph-exec.js)，由 [现有表单](../web-src/modules/runtime/periph-exec-form.js) 编辑、预检和人工保存。无需同时写两份配置。未覆盖跨文件自动创建目标与规则、并发提交原子去重和平台侧去重。缺少目标时先在外设配置建立，未增加隐式发布或物理动作。
- `unit-4.log` 35 项定向测试通过，含模拟 NVS、同 IP 重连、预算失败、停用清理、检测过期、UDP 与独立解码、摄像头 UI 360/390/1440 宽度及条件编辑。动作 21 三组分别 404、425、425 个用例，含子规则条件及模拟 MQTT。另有 4 个故意破坏保护的变体被拒绝。`coverage-4.log`、`api-4.log`、`private-4.log`、`quality-4.log` 和 `utf8-4.log` 退出 0。`browser-4.log` 离线 Playwright 378 项通过。
- `web-3.log` 首次合并条件后表单 gzip 16.2 KB 超限。把相机条件辅助函数移入编辑器原有入口，保留原门槛。`web-4.log` 12 组干净构建通过，包含草稿开关检查。新表单 gzip 15.3 KB，核心模块 11.7 KB。按 `totals-4.json` 两侧均启用外设执行，切换摄像头后总量 191455 → 202849 B（+11394），gzip 186233 → 197585 B（+11352），独立页面与脚本合计 9173 B。基线包含外设执行，不能与第 14 节轻量基线直接相减。

### 2026-12-24 交接检查点

- 证据仍在 `artifacts/p4-camera/20261223-1222/offline/`。第 5 轮 Native 在隔离依赖目录安装 ArduinoJson 时未进入用例。第 5 轮构建在第二个环境中断。仓库锁自行回收中断进程元数据，`resume-6.inputs.json` 与 `matrix-pre-5.inputs.json` 的 2168 个输入完全相同。
- Native 改用快照已有的 .pio/libdeps（ArduinoJson 7.4.2）和独立构建目录。第 6 轮 2523 项通过、1 项失败。原有 MQTT 重连检查定位到了相机新增回调里的首个 GOT_IP 标识。将租约失效逻辑并入 [现有 WiFi 事件处理分支](../src/network/WiFiManager.cpp)，保留 pendingGotIPEvent 和原测试。此轮仅该源文件与上次冻结输入不同。第 7 轮 `native-7.log` 2524/2524 通过，`frozen-7.inputs.json`、`after-native-7.inputs.json`、`matrix-pre-7.inputs.json` SHA-256 均为 `B836159D182A61BE33C6F916931ECA60A5B917ADECA61469AF4A60CA97EC891A`。
- 01:29 在隔离快照 `fastbee-gb1843` 持锁重新串行运行十个正式环境的 PlatformIO 构建。记录时锁进程 PID 30716 仍在，`matrix-7.log` 已确认 esp32-F4R0 产物通过、esp32-F8R0 正在链接。交接后先复查进程、锁及日志。以 `results-7.log`、构建后摘要、十项产物校验、`sizes-7.json` 和裁剪核查为准。需复核最后 WiFiManager 改动的 P4 开启分支，不能用第 4 轮语法检查覆盖此次修改。尚未完成 M6 发布评审。

### 2026-12-24 02:26 续作与输入复核

- 原快照 fastbee-gb1843 的 2168 项仍匹配第七轮清单，原进程已退出。保留 esp32-F4R0 成功记录，从没有完整产物收据的 esp32-F8R0 开始串行续跑。证据增量存放在 `artifacts/p4-camera/20261224-0133/offline/`。
- 新输入在独立副本并行审查运行时、协议、规则和界面。增加不会调用的链接入口，检查完整基础应用与 CSI、GB、视频和硬件编码组件的实际链接。行人模型探针独立校验厂商锁定的 pedestrian_detect 0.3.3 和 esp-dl 3.3.14。上述改动仍待验证，未设置板型已验证标志或开放生产构建。

### 2026-12-24 03:14 运行时、国标和行人模型复核

- 隔离工作区的运行时、页面、协议与独立复审覆盖旧会话撤销、网络世代、取帧超时、模型故障、通道持久化、同源规则和动作执行时重验。配置并发未实测的组合拒绝新建双开，历史配置保留。快捷入口复用既有对象，缺目标时保持禁用草稿，不把多个独立持久化操作包装成原子提交。异常媒体帧整帧丢弃并等待关键帧恢复。
- 证据目录 `artifacts/p4-camera/20261224-0133/offline/`。qa1 的 14 项摄像头测试退出 0，FFmpeg 独立解码样本 45 帧、339 包。qa2 的 270 项定向主机复验退出 0，摄像头与外设执行同开时 gzip 增量为 13404 B，超过 12 KiB 建议值，继续处理。qa2 的通用架构门禁拒绝直接使用芯片宏，已收口到 ChipConfig。qa3 静态 22/22 通过。
- qa2 真实链接后模型检查发现组件同时含 S3、P4 两种同名权重，未通过。qa3 将检查范围限定到 P4 目录，仍要求唯一文件、适配函数及检测器符号、ELF 可加载段完整包含权重并匹配固定 SHA-256。1236 步完成，`qa3/model.log` 记录 PICO_S8_V1 的 SHA-256 为 `0bc5326cab0f004c9525a2e3e83899b3e7a68796debb2d21c13935329b8006cc`。这是独立组件 ELF。P4 实际图片推理、误报率、片上峰值、跨芯片互通和平台观看人数均待实测。

### 2026-12-24 04:09 页面预算与离线回归

- 原冻结树中 ESP32-F8R0 与 ESP32-F8R8 分别在 `resume2-camera7-esp32-F8R0.log`、`resume3-camera7-esp32-F8R8.log` 通过，前后均校验 2168 项。首轮路径分隔符判断不一致，在进入编译前拒绝。规范化路径后重新验证，没有更改冻结清单。
- 主仓集成了通用并发与事件保护。配置页面合并保存与解绑的版本回读，使用局部变量压缩，不改 API 键。qa4 gzip 增量 12526 B，qa5 为 12283 B，qa6 为 12255 B。同基础对照中总大小 191491 → 203778 B，gzip 186259 → 198514 B。距建议值仅 33 B，后续应继续逐轮复核。源页面和真实 gzip 页面分别在模拟接口下运行 320、360、390、1440 四种宽度。qa3 动作 21 三组 404、425、425 项均通过，含绕过事件来源检查等反例。
- qa6 输入 `4a36db52abb60b349ba7e8487352828b3660ab210eb88d7cca75b0cc40ca1d2a`。正式环境仍裁掉摄像头，尚无 P4 设备推理、平台收流或生产镜像结论。

### 2026-12-24 05:27 P4 应用与组件复验

- 本轮目录 `artifacts/p4-camera/20261224-0133/offline/gate2/`，2287 个文件的清单摘要为 `02334b4ea886e8623e9de3080670f5263c9474ed1066a5751a459ad2789ff593`。固件输入为 04:09 的 922 项，五步全部退出 0，结束时无输入漂移。开启摄像头的 192 个单元限于语法检查，模拟预算未进入 ELF。
- `p4elf.log` 对 191 个应用单元和 258 个三方单元实际链接，ELF SHA-256 为 `cffb94e54ec856b4ef018c8734e8ebbcb0feeae2f6cc4ffd961b0beadc231e5a`。`p4link.log` 保持摄像头关闭，附加未运行的组件引用，在 ELF 中确认 CSI、GB 端点、esp_video 及 esp_h264 符号。SHA-256 为 `07ef88d973c87a59641deaafd51bbff0b55b9497d8a7c6129812f1ab5e5a4fb9`。未启用任何实板验证宏，不能作为可烧录固件。
- `p4c5.log` 和 `p4c6.log` 分别完成 1028 和 1027 步，两个摄像头探针实际链接，未验证从机版本、供电、传感器、带宽与 DMA。新增表单夹具用真实增加和更新处理函数检验跨域请求、整数收窄和比较值不一致，失败时保存次数为零、旧规则不变。证据见同级 `qa7/retry.log`。

### 2026-12-24 12:16 原矩阵闭合与新一轮复验

- 原快照 `fastbee-gb1843` 使用冻结输入清单 `b836159d182a61be33c6f916931eca60a5b917adeca61469af4a60ca97ec891a`。双 F8 和余下七项复用起点不同，首项沿用前次已验证的 F4R0。复核结果记在 `artifacts/p4-camera/20261224-0133/offline/build-steps.txt` 和 `sizes7a/sizes-7.json`，十个目标全部具备真实 ELF、分区、合并固件、LittleFS 和 Web 裁剪检查。sizes7a 退出 0。首轮失败与旧矩阵中断日志仍保留。
- 十环境首版应用均缩小，但有四档静态 RAM 未通过 G4。改为只读指针后，`artifacts/p4-camera/20261224-0133/ramfix/gate4/steps.txt` 7 步通过，静态 22、Native 2528、主机 5224 通过及 2 跳过、浏览器收集 979、离线 379 通过，前后摘要一致。ESP32 F8R8 单项 PIO 相较实施前应用减少 1408 B、静态 RAM 减少 96 B、gzip 减少 65 B。已分别安排 P4 受影响应用和新的十环境双入口复验。

### 2026-12-24 14:52 RAM 修正的编译复验与板卡归类

- `artifacts/p4-camera/20261224-0133/ramfix/gate5/steps.txt` 三步均退出 0。摄像头开启分支语法检查 192 个单元，关闭摄像头的应用 ELF 摘要前缀 `36da5167ec37`。独立带休眠组件引用的 ELF 前缀 `ecbc1dcac92f`，已验证 CSI、GB、esp_video、esp_h264 符号。未以模拟成本开启生产功能。
- 主控与内存档位统一后，幻尔使用 `esp32p4-F16R32`，7B 与 7B-C 均使用 `esp32p4-F32R32`，C6 不单独定档。两个目标均需核实实际内存、BSP、从机、板修订及恢复方法。并发采集工具的独立实机工作不并入本记录。
- 十环境首轮 G4 的四项静态 RAM 增长按用户新范围抽取两项复验，其余留到发布前。M0b、M2 实物资源复审、M6 评审、M7 放行条件未改变。

## 16. 幻尔 P4+C5 实机验证 · 2026-12-24

### 同机基线与恢复范围

- 本轮只操作核身后的 COM11。无复位开口得到原厂 BOOT 存活日志，原生 USB Serial/JTAG 经 ROM 确认为 ESP32-P4 v1.3。JEDEC 5E:4018，Flash 16 MiB，实机 boot 和 app 均为 DIO 40 MHz，启动日志复核一致。原厂示例的 80 MHz 不用于本轮。PSRAM 32 MiB，HEX/X16 200 MHz，启动内存自检通过。安全启动、Flash 加密和安全下载模式均关闭。
- 原厂资料 AP 和 STA 的输入摘要见 artifacts/p4-camera/20261224-141946/bsp.json。板上应用 apriltag_web_server 使用 IDF v5.5.3-dirty，与资料 IDF 6.1.0 不同。实际布局为 boot 0x2000、表 0x8000、NVS 0x9000+24 KiB、phy_init 0xf000+4 KiB、唯一 factory 0x10000+8000 KiB，无 OTA、无文件系统。不能按 STA 偏移部署。
- 原厂重启后 SCCB I2C0 SDA28/SCL29 100 kHz，先探测 SC2336 未匹配，随后 GC2145 PID 0x2145 匹配，CSI 视频从 800×600 中心裁剪为 640×480 RGBP，已启动采集和端口 80/81 服务。SDIO1 4 位 40 MHz，CLK18 CMD19 D0～3 为 14～17，复位 50。主机识别 ESP32-C5、收发通道、RPC 与热点启动。未连接热点，原厂图像和帧率未验收。未改 C5，未取得独立从机版本或从机恢复镜像。
- 私有证据目录 .device-config-backups/p4-camera/20261224-141946/。两次独立 16777216 B 读取逐字节和 SHA-256 一致，表 MD5、boot/app 段及摘要校验通过。后 8 MiB 全 FF。仅允许同一 USB 父设备与芯片 MAC，核对安全状态、原始摘要和当前全片快照。保留 boot 和原厂数据、应用。测试区仅限 0x800000 以上和 0x8000 表扇区。恢复时先回填本轮变更的测试扇区，最后恢复表，逐段及整片比对后复位。模拟范围损坏后恢复一致，尚未实写回退。禁止全擦和整镜像覆盖。

### 2026-12-24 至 26 日 · 实际部署与取帧

- 新增 scripts/idf/p4_firmware.py，限定 esp32p4-F16R32、C5 和实测修订。实际构建 IDF 5.5.4、Arduino 3.3.8、Hosted 2.12.3、WiFi Remote 1.4.2、esp_video 2.6.0、esp_cam_sensor 2.7.0、esp_h264 1.4.1。原厂 boot 保留，候选单 factory 在 0x800000，NVS 在 0xd00000，LittleFS 在 0xd10000。无 OTA 初始数据。合并镜像仅离线检查。专用诊断程序与摄像头关闭的 FastBee 是两个不同应用。
- 首版 artifacts/p4-camera/20261224T065911837402Z/esp32p4-F16R32/。首次 esptool 进度打印发生 GBK 编码异常，核对中断范围后用 UTF-8 重试，base2 整片校验通过。FastBee 识别 P4 和 32 MiB PSRAM，启动时预扫描抢先初始化 C5，2.7 秒时两次网络尝试已失败，3.6 秒后传输才可用，出现软件重启。脱敏日志见 artifacts/p4-camera/20261224-141946/network-boot.log。已将 P4 的扫描改为按需，启动先确认从机版本 RPC。隔离复编仅更新两处业务文件，见 20261224-163337-hosted2/snapshot.json。
- 实机诊断程序 scripts/idf/p4_capture/ 独占 CSI、关闭网络。首次 PID 回读为 0x2145，随后软件复位。增加分阶段报告与 panic 后，cam2 回溯为 VIDIOC_STREAMON → csi_video_start → esp_video_isp_video_device_add_isp_proc → xQueueTakeMutexRecursive 空指针断言。CsiSource 现在同时初始化和释放 ISP 与 CSI，新增失败清理、重复打开与重入测试。cam3 分段验证完成后整片读取发生一次短读，重新核身仅读回，整片摘要与部署预期相同。三次部署前后均保留原厂引导、应用和 NVS。
- 修复版 artifacts/p4-camera/20261226-142246-467903/capture/。RGB565LE 640×480、三缓冲，每帧先复制至私有 DMA 缓冲再归还，硬编 H.264。三轮各 90 帧全部经 USB CRC 校验和 FFmpeg 解码，采样 11.81 / 12.24 / 12.15 FPS，码率 0.931 / 0.832 / 0.852 Mbit/s，IDR 间隔 15 帧。MP4 以 15 FPS 封装，实测间隔见各 result.json。首帧原图与解码图各通道平均绝对差 2.02～2.78，未校准现场色彩。未读传感器帧计数器，不能由输出 FPS 推算丢帧率。
- 独立 1800.022089 秒窗口共 25710 帧、14.28 FPS。仅首 90 帧传 USB 并独立解码，后续持续硬编码。342 次运行采样 DRAM 505311 B、最大块 385024 B、DMA 465699 B、PSRAM 29547208 B、主任务栈余量 14500 B、5 个任务。退出后 DRAM 559815 B、DMA 520203 B、PSRAM 33551752 B，与三轮短测一致。私有目录 .device-config-backups/p4-camera/capture-20261226-150411-519984/。未采集 CPU、逐任务栈、传感器丢帧率。不能作为业务原地转换、网络并发、长期稳定或发布准入证据。

### 2026-12-26 · 新增资料、联网与视觉分项复验

- 厂商新增 1.jpg、2.jpg 标注双频 WiFi 6、200 万像素、123°。图中 BOOT IO0、外接 SDA47/SCL48、USB1 D+2/D-4 与已有图纸的 IO35、46/47、25/24 有冲突，保持保留状态，等待同修订原理图或实测。不能按这些标注改接摄像头 SCCB 28/29。
- 20261224T083359734200Z 的 base3 已烧录并整片核验，启动到 STEP13，Hosted 传输与串口握手成功。AP 配置返回 0x102，授权的 STA 测试返回 201。针对 P4+C5 双频从机增加自动频段设置及回读，覆盖冷启动、诊断、重试及 AP 恢复。band2 编译期间输入改变，未写入。后续构建使用冻结的包清单和 IDF 脚本。
- 取帧样本私有目录 capture-20261226-142908-106340/ 的 measured.mp4 已按实际帧时间重封装，90 帧解码摘要与原码流相同。主机本地 UDP 回放包括 Digest 注册、目录、心跳、INVITE/ACK、PS-RTP、BYE 和注销，799 包还原 90 帧，解码 YUV 一致。见 artifacts/p4-camera/20261224-141946/loopback/20261226-193858-943409.json。未连接平台，设备端 SIP 与 C5 实时视频待验。
- 人形专用应用 artifacts/p4-camera/20261226-155518-777243/capture/ 使用 esp-dl 3.3.14、pedestrian_detect 0.3.3、PICO_S8_V1，person1 已写入并读回一致。私有记录 capture-20261226-172806-723543/。模型加载 133.884 ms，130 次实拍推理平均 77.50 ms、最大 82.49 ms，500 ms 间隔下 1.884 FPS。零阳性，产生一次持续无人事件，现场未提供真人进出对照，不能评估准确率或确认联动。
- 正式驱动增加 614400 B 私有 DMA 缓冲并在转换前归还采集帧。后续重入清理、时间表及 ISP 防护变更尚未重刷视觉应用。artifacts/p4-camera/20261226-final/ 下 unit、receive、replay 三项退出码为 0，分别覆盖 44 项、8 项和真实样本回放。其他芯片历史构建与现有输入不同，本次未访问其他实物。正式板级资源限额、联网并发及人形联动未验收，保持摄像头准入关闭，不发布。

### 2026-12-26 · 基础固件联网复验

- 冻结输入 tmp/fastbee-c526。构建日志 artifacts/p4-camera/20261226-band3.log，收据 artifacts/p4-camera/20261226T130427735310Z/esp32p4-F16R32/receipt.json。base4、5 预读中断，base6 查询 Flash ID 中断，均未写入。调整串口缓冲、握手间隔和传输块后 base7 写入及 16 MiB 整片回读一致，保留原厂引导和现场配置。实际设备运行基础应用，摄像头关闭。禁止直接用合并镜像替换保留配置的部署流程。
- 串口确认身份后 STA 配网成功。两条 Hosted RPC 返回 262 尚待核因。首页、登录、会话、系统信息、状态、健康、指标、外设、退出均返回 200。误测 /api/features 返回 404，按源码改测 /api/features/status 返回 200 且 success 为真。Chromium 实机登录 19 个成功响应，零页面异常。健康采样 PSRAM 可用 33495520 B。连续 305.152 秒、31 次状态请求无降级，空闲堆最低 392147 B，内部最大连续块最低 311296 B。仅基础固件只读短测，不等于摄像头并发或长期验收。
- 私有证据 .device-config-backups/p4-camera/20261224-141946/base7/ 下 receipt.json、browser.json、login.png、dashboard.png、samples.jsonl。重启回连检查单独核对 restart.json，缺失时保持待验证。AP、断网恢复、摄像头实机 Web 管理与平台闭环待验。

### 2026-12-27 · 幻尔 GC2145 与 FastBee 一体化实机复验

- 上轮 base7 重启前后运行时间从 2,331,209 ms 变为 22,292 ms，重新通过相同 STA 身份校验。其相机能力关闭。本轮专用构建使用独立输入、同一主检出锁和新的 Web 目录，不覆盖常规环境或发布目录。
- 限定实测 P4 1.3、16 MiB DIO 40 MHz、32 MiB HEX 200 MHz、Hosted SDIO1/C5、GC2145 640×480、PICO_S8_V1。构建时核对 capture、person、base 三份同机写入及回读记录、实际模型和库、完整源码和 Web 摘要。视频和人形互斥。试验预算按单项实测、工作栈及会话预留确定，运行时逐阶段复核连续内存、DMA、PSRAM 和栈，不能用于其他 P4 的准入。
- 新布局保留原厂引导程序和低 8 MiB（0x8000 分区表除外），上半区单 factory 0x800000+0x680000、NVS 0xe80000+0x10000、LittleFS 0xe90000+0x170000，无 OTA。先在旧副本演练，核实现场后重新全片备份，按文件保留非 Web 内容、目录和属性，NVS 原字节迁移。首次部署 16 处、修正版 5 处差异均已分段和全片回读，保留恢复材料。未改 C5，未实刷回退，离线合并包禁止整片覆盖。
- 第一版 int02 自动恢复后能登录，但首次启动有一次 USB FIFO 写异常。对应 ELF 指向 HWCDC.cpp:105，外设预检还因 P4 未纳入板型判断返回 501。修正版 int03 让 IDF 日志经 HWCDC 队列发送，避免在主机断开时重复初始化串口，仅为专板有效槽位开放资源预检及 Web 板卡目录。保留接线和资源保护。应用 6,801,456 B，余量 14,288 B。构建证据 `artifacts/p4-camera/20261227T055552341456Z/esp32p4-F16R32/receipt.json`，两轮实机收据、定向回归、补丁见 `artifacts/p4-camera/20261227-integration/`。
- int03 在 Web 请求下发现监督过期，int04 调整为每 500 ms 单独核实当前 STA，不延长 1.5 秒租约，失效即撤销。读状态允许显示不超过 500 ms 的采样和年龄，动作仍需实时校验。int04 出现 USB 写入异常、视频注册超时以及检测准入失败。int05 将底层串口输出也接入已有队列，改按实际外部连续块判断候选容量，保留实际 DMA 申请、栈和内部内存校验。通过同机全片读回，真实人形任务运行并上报持续无人状态。单次状态读到 1,839 秒、事件掩码 8、事件数 1，内部可用 330,275 B、最大连续 204,800 B、PSRAM 可用 29,995,424 B。此为现场计数，不替代连续采样。
- int05 实机浏览器登录后切换页签失败，修正摄像头页的 data-tab 及键盘事件重复处理。规则预检在推理忙时误报 CONFIG_CAMERA_EVENT_UNBOUND，绑定查询改用独立短临界区，绑定和解绑同时保护两组状态，实际触发仍检查配置代际、事件来源和实时运行态。专项源码及 gzip 页面在 320、360、390、1440 像素宽通过，绑定竞争、退出和重入测试通过。targeted5 记录过一次测试桩将指针声明为布尔值的编译错误，修正后 targeted6 定向通过。隔离改动和对应主检出基线在 trial9.patch 和 trial9.json。
- int06 应用 6,802,288 B。对照同机备份，写入 22 个差异区间 5,255,168 B，逐段及全片一致。无引脚 DEVICE_EVENT 不上报，预检为低风险。重启回连后使用真实 GC2145 和 PICO 检测，61 秒无人、一次自动触发、一个成功终态，操作类型 21。已核对动作目标、清理临时规则和事件。见 int06-person.json。浏览器实机登录、三个页签、刷新、390 像素和退出通过，27 个响应成功。健康采样曾出现检测短暂停止和自动恢复，保留失败，不能判为持续稳定。
- int06 在仅本机对端的 GB28181 中完成 SHA-256 注册、Catalog、Keepalive 和点播。三轮分别收到 53、8、93 个 RTP 包，未完成 60 帧解码。第二次 BYE 获确认。第三次允许 48 个序号、350 ms 的有限重排，仍有 17 个包的缺口。测试使用双向 UDP，不更改电脑网络和防火墙，不向生产平台发送数据。已读回临时凭据清除。trial10 增加专板分包让时、每帧分包时限、监督间隔及实际推理计数，限制 USB 串口背压。保留每个分包的会话与网络校验，不重发丢包。targeted8 四项全部通过。
- int07 20261227T083550675559Z 的 8 个区间和整片读回通过，保留现场配置。首次启动 Core 1 出现 Store access fault，异常地址 0x500d2000，本轮 ELF 0x401d18fe 定位到 HWCDC.cpp 第 105 行 hw_cdc_isr_handler 写 EP1。随后自动重启进入 STEP13 并识别 GC2145。中止后续自动测试，保留失败记录。限制等待与改日志路径无法单独消除故障。专板的下一轮试验在复制后的 Arduino 3.3.8 组件上应用固定摘要补丁，防止中断写入时另一个核刷新同一发送 FIFO。SDK 原件、普通构建和其他设备不改动。
- 在主检出的 tmp 下构建专板独立副本。HWCDC 补丁第一次在嵌套目录检测到产物哈希不符，未写入设备。改用仓库根目录应用基于已审查源码的固定补丁并禁用该命令的换行转换。SDK 原件、补丁及结果均比对固定摘要，重复应用会拒绝。targeted10 通过。int08 整片核验通过，未复现启动异常。实机刷新时检测短暂停止，39 秒内任务启动 3 次，监督间隔最大 2,208 ms。保留失败。
- int09 使用一项仅专板按需创建的监督任务，栈 6,144 B，启用时每 250 ms 读取真实功能状态。视频需持有网络切换读保护并重新核实 STA、地址及掩码。纯本地检测不依赖 SIP 或视频传输。保留原 1,500 ms 超时与停用清理，禁止在休眠、切网、资源不准入时沿用旧授权。targeted11 中两分钟模拟前台占用、失败重入、停用、切网、代际校验和资源诊断通过，测试和专板补丁对应 trial13.json 与 trial13.patch。常规构建输入尚未合入。
- int09 构建收据位于 artifacts/p4-camera/20261227T101745853222Z/esp32p4-F16R32/。应用 SHA-256 为 4be1c2f135438771b63ab975954fc988c2124062d089f91fcf8398ccfeb9d5d1，6,804,304 B，应用分区仅余 11,440 B。独立 Web 共 57 个文件、335,478 B。现场确认 5 个差异区间共 6,807,552 B，逐段和全片一致，原厂引导、现场非 Web 文件、分区和 NVS 保留。首次启动与自动回连成功，真实浏览器登录、视频平台、事件、诊断、刷新、390 像素窄屏和退出验证通过，25 个成功响应、零页面错误。4 组健康观察无降级，实机推理数从 51 增至 143，模型与任务均只启动一次，最大监督间隔 294 ms。缺少真人进入和离开对照，持续无人仅证明相应事件。
- int09 延长观察至开机 5,079 秒，累计有效推理 9,275 次。分段抽读时监督间隔最大 294 ms，模型与任务各启动一次。实际进入计数曾为 1，但缺少现场真人比对，不能据此判定识别正确。重启后持续无人 61 秒，真实无引脚规则执行一次成功，临时规则与事件已移除。自建局域网对端两次点播、BYE、无 ACK 超时和 CANCEL 已实测，两个接收窗口分别缺 160 与 360 个 RTP 序号，只解出连续 22 和 21 帧。原有失败记录保留。临时视频口令在下一次烧录前已清除并回读。
- 2026-12-27 晚，int10 只将幻尔试验档 H.264 编码目标从 1,000,000 调到 240,000 bit/s，分包间隔从 4 调到 8 ms，分辨率 640×480，编码配置 15 FPS、GOP 15。仍逐包核对会话与网络，其他档位保持原配置。targeted12 两项通过。本轮隔离补丁 trial14.patch 与 27 个输入的 trial14.json 放在 artifacts/p4-camera/20261227-integration/。共用改动未并入常规构建。
- int10 构建位于 artifacts/p4-camera/20261227T120127890982Z/esp32p4-F16R32/。应用 SHA-256 为 4a1d1a2d60dfe35938683d3ed110729a4243eec15005258e6507f118e6679fac，6,804,304 B，应用槽仅余 11,440 B。Web 资源 57 个文件共 335,469 B。核实同机、原厂双份备份、分区和写入范围后写入 7 个差异区间共 32,768 B，逐段和完整 16 MiB 一致。现场 NVS 字节、非 Web 文件、原厂引导保留。烧录证据见 int10-device.json，构建收据独立记录。专板单 factory，无 OTA。
- int10 实机登录、三个摄像头页签、刷新、390 像素窄屏和退出通过，26 个成功响应，页面错误及横向溢出均为 0。两次开机抽样结束时分别有 305 和 216 次有效推理，模型与工作任务在各自窗口均只启动一次。20 次状态抽读的末次推理耗时范围 90.475 至 124.449 ms，监督间隔最大 298 ms。内部空闲最低采样 284,723 B，最大连续块最低 188,416 B，DMA 最大连续块最低 188,416 B，PSRAM 空闲最低 29,989,524 B，摄像头栈余量最低 28,812 B。6 次健康抽读与这些瞬时采样分开记录。无人持续 62 秒，事件位 8、规则触发 1 次、DEVICE_EVENT 成功终态 1 个。未驱动 GPIO 或发送 MQTT，测试规则和事件均已删除。无真人正样本，视频和检测按档案互斥。
- int10 第一次 GB28181 试验在本机经真实 C5 链路完成 SHA-256 注册、目录、心跳、INVITE、ACK、PS/RTP、BYE 和停流。13 秒窗口收到 217 包，重排 2 包，序号缺口 0，92 个完整帧含 7 个 IDR。连续 60 帧 FFmpeg 解码通过，按首末时间戳约 7.57 FPS。无 ACK 试验 36 秒未发媒体，共 11 次 INVITE 应答。再次点播收到首包后出现不属于当前 Call-ID 的 SIP 报文，接收端拒绝把它当成当前会话应答，未取得第二次停流应答或 CANCEL 结果。gbrun1 退出 1，不能将第一次解码推广到整个流程。事后核实停流、注销、解除绑定，清除临时口令和实例，复位后自动回连，无清理积压，恢复摄像头关闭。详见 int10-runtime.json。

### 2026-12-28 · int11 本地显示和人形检测

- 幻尔 P4 v1.3，16 MiB DIO 40 MHz、32 MiB HEX PSRAM 200 MHz，原 C5 经四线 SDIO 联网。专板 trial18 应用 6,808,528 B，单 factory 余 7,216 B，无 OTA。7 个区间与 16 MiB 全片读回已通过，未重复写入。应用位于 0x800000，禁止当作通用合并包。启动后进入 STEP13。
- 同一可信局域网内先核对设备当前 STA 身份，再登录管理端，在摄像头页面开启本地预览。当前保留本地通道和人形检测，国标与本地推理互斥。无人持续 63 秒，规则触发一次且终态成功，临时规则和事件已清除。真人识别、误报和运动场景待验。
- 连续 1800.0 秒共 61 点，间歇查看 12 组，实收 61 个完整 320×240 RGB565LE 帧。有效推理增加 3304 次。内部空闲最低采样 279,455 B、最大块最低 176,128 B、DMA 块最低 176,128 B。首轮浏览器采样不足，第二轮有变化且停止后清空。退出扩展用例超时。CPU、预览丢帧率及长期负载待测。
- GB28181 两轮各两次点播，H.264 经 PS/RTP 后均能连续解码 60 帧。序号仍有缺口，早取消缺完整证据，两轮严格验收均失败。未接外部平台。仅限该档试验，不能推广到其他 P4 或正式发布。

### 2026-12-28 · r8 三项并发专板部署

- 本轮在原幻尔 P4 v1.3 与 C5 专板上升级。应用 SHA-256 为 `1b447f8cba8bf13ddfde919859003ddb5b4261ea3c88bbb49d266f0387f492d0`，长度 6,813,936 B，单 factory 槽仅余 1,808 B。应用起始偏移为 `0x800000`，不可从地址零写入，不适用于其他同容量板型。未改 C5。
- 原 USB、P4 出厂 MAC、旧应用和分区均匹配。两次整片备份一致，完成逆向恢复演练。一次写入 8 个区段共 6,955,008 B，逐段和整片 16 MiB 读回一致。低 8 MiB、NVS 和 12 个非 Web 文件保留，57 个 Web 文件核对通过。启动到 STEP13，复核 32 MiB PSRAM，运行第 60 秒及 90 秒串口报告同一 STA 地址。
- r8 共享一次采集，按需向本地预览、国标 H.264 硬编和异步人形检测提供数据。int11 的互斥限制只适用于旧版本。配置保留本地预览通道和人形检测，未设置远端。主机已覆盖七种非空组合、启动和停止各六种顺序、重入及单项故障。
- 先在可信的直连局域网核准板上 C5 的 STA 身份，再用核实的当前地址登录管理端，从摄像头页开启本地预览，查看图像变化及人形检测样本增量。请勿对外开放管理端口。P4 串口身份无法单独证明网络对端身份。
- 本轮原 C5 网卡直连尚未核准。三项同窗的实机变化帧、隔离国标对端两次各 60 帧无序号缺口解码、推理与事件、资源回收和长期负载均待实测。未连接真实平台，未验证真人进出。上一版的性能和稳定性结论不沿用到 r8。
