# 亚博 MicroROS Robot 板档、上位机与实机验收

整车离线准备与上电前核对见[第 6 节](#robot-preflight)。

**当前发布结论为 HOLD。** 本文配套 [S7/S8 计划](micro-ros-robot-peripherals-plan-20261231.md)，提供公开资料核对、离线工具、只读图谱观察器和测试用例。已完成[隔离主机回环](robot-micro-ros-build.md)，覆盖 UDP 和伪终端收发。板卡实测、实车 ROS 发现、板端收发、动作、长稳、恢复和发布均为 `NOT_RUN`。没有已批准的亚博 PCB 修订。本文和工具不会分配引脚、选择镜像、授权设备或改变运行开关。

## 1. 先确认是哪块板

| 资料对象 | 可核对的事实 | 验收处置 |
| --- | --- | --- |
| [亚博 MicroROS-ESP32 四电机板](https://www.yahboom.net/study/MicroROS-ESP32/10485) | [模组](https://www.yahboom.net/study/MicroROS-ESP32/10585)为 ESP32-S3-WROOM-1U-N4R2。[乐鑫容量表](https://documentation.espressif.com/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf)列 4 MiB Quad SPI Flash、2 MiB Quad SPI PSRAM | `yahboom-microros-robot`、`esp32s3-F4R2` 仅为离线对照，状态 `UNVERIFIED`，不在常规矩阵中 |
| [MicroROS V2](https://www.yahboom.net/study/MicroROS-V2/20031/) | 同型号模组，但为双电机、QMI8658B，接线不同 | 排除。不得使用四电机表 |
| [MicroROS 平衡车](https://yahboom.com/tbdetails/id/652) | N4R2 作通信板，底层控制还有 STM32 | 排除。不能按通信模组认主控 |
| [原厂图传联配说明](https://www.yahboom.net/study/MicroROS-ESP32/11343) | V2.1.0 指原厂固件及配套联配流程的版本界线 | 不作 PCB 修订号，不推定 FastBee 支持联配、APP 或私有参数协议 |

### 四电机原板的只读核对表

这些信息仅用于核对照片、器件与实测记录，不能导入为接线配置。当前通用 S3-F16R8 不匹配原厂 N4R2 容量与存储总线。即使匹配全部示例字段，也保留 `AUX_YAHBOOM_N4R2_UNVERIFIED`。

| 原厂资料 | 可核对的示例 | 放行前仍需确认 |
| --- | --- | --- |
| [四路电机](https://www.yahboom.net/study/MicroROS-ESP32/10579) | M1 左前、M2 左后、M3 右前、M4 右后 | 车体前方、接线顺序、编码器倍率和方向、独立禁能门、制动真值及每轮实测停机范围 |
| [PWM 舵机](https://www.yahboom.net/study/MicroROS-ESP32/10578) | S1 / S2 对应 GPIO8 / GPIO21，50 Hz，示例脉宽 500～2500 μs | 云台装配方向、中位、机械安全范围、供电与回读。示例端点不能用作安全限位 |
| [云台角度](https://www.yahboom.net/study/MicroROS-ESP32/10593) | 原厂下限、启动值、上限分别为 S1 −90° / 0° / 90° 和 S2 −90° / −60° / 20° | 依照[装配要求](https://www.yahboom.net/study/MicroROS-ESP32/11346)另测中位和安全行程。S2 的 −60° 只是例程启动值，不能当机械中位 |
| [蜂鸣器](https://www.yahboom.net/study/MicroROS-ESP32/10575) | 示例为有源蜂鸣器，GPIO46 高电平响 | 板修订、电平、引脚复用和独立输出截止时间 |
| [电池检测](https://www.yahboom.net/study/MicroROS-ESP32/10577) | GPIO3，ADC1 通道 2，示例对校准后的引脚电压乘 4.03 | 分压、电表多点对照、量程及欠压阈值。禁止把示例倍率写成通用校准值 |
| [独立相机模块](https://www.yahboom.net/study/MicroROS-ESP32/11341) | 原厂热点示例为 HTTP 端口 81、路径 `/stream` | 模块身份、STA 网络、配对授权、响应类型、帧边界、大小和 CORS。热点能打开视频不能证明跨源页面能读取或安全联配 |

可信集成须在启动前通过 `registerRobotAuxHardware` 登记常驻硬件与独立联锁。启动时再次匹配保存版本和受管实例。无身份、无审批、缺失独立禁能及其状态回读、无法验证截止时间时保持拒绝。动作指令、计时器到期和独立停稳反馈分别记录。标定急停只能在现场复核后由已审核的本机服务解除，浏览器无复位授权。

现场需独立记录 PCB 正反面丝印、BOM、各器件标识与驱动型号、四个电机接口、实测容量和总线、USB 模式、活动槽与分区、原厂固件版本、匿名设备代号。将 **实物 PCB 修订** 写入 `pcbRevision`。以上公开资料不足以建立本项目的焊接修订白名单。模组吻合也保留 `PCB_REVISION_UNVERIFIED`。原厂[仅提供 BIN](https://www.yahboom.net/study/MicroROS-ESP32/10489)，未核对同机备份、原厂恢复材料和独立授权前保持原机不动。FastBee [4 MiB 分区](../partitions/4MB.csv)为单应用槽，不能拿厂商分区例程或同容量通用镜像替换。

### 四电机板的资源对照

以下数值来自[原厂 GPIO 表](https://www.yahboom.net/study/MicroROS-ESP32/10485)，均按 MCU 方向。代码中的 [FOUR_WHEEL](../scripts/robot-validation/robot_contract.py) 只用于比较。缺失的电平、倍率、真值表、分压、限位、驱动禁能门和 D1/D2 接法留空待测。

| 字段 | 顺序与参考 GPIO | 现场复核 |
| --- | --- | --- |
| `m1`、`m2` | 驱动 A/B、编码 A/B 各四项。M1 为 4/5/6/7，M2 为 15/16/47/48 | [轮序例程](https://www.yahboom.net/study/MicroROS-ESP32/10595)给出左前、左后，逐轮核方向、极性与制动 |
| `m3`、`m4` | M3 为 9/10/11/12，M4 为 13/14/1/2 | 右前、右后。四轮共占四个双相 PCNT 单元 |
| `servo`、`imu` | S1/S2 为 8/21。[ICM42670P](https://www.yahboom.net/study/MicroROS-ESP32/10582) 的 SDA/SCL/INT 为 40/39/41 | 禁止将通用 I²C 8/9 套到此处，核 JTAG、WHO_AM_I、方向和中位 |
| `lidar` | [MS200](https://www.yahboom.net/study/MicroROS-ESP32/10583) 用 UART1，TX/RX 为 17/18，230400、8N1 | 独占 UART，核 CRC、损坏帧、跨圈和恢复 |
| `boot`、`key`、`led`、`beep`、`battery` | 各一个，依次为 0、42、45、46、3 | 保护启动和调试，逐项核电气状态与独立电压表 |
| `consoleOrAgent`、`expansion` | 43/44、35/36 | [电脑用 Wi-Fi UDP，树莓派可走串口](https://www.yahboom.net/study/MicroROS-ESP32/10486)。[串口例程](https://www.yahboom.net/study/MicroROS-ESP32/10598)为 UART2、TX/RX 43/44、921600，须先排除 UART0 控制台、烧录、配网与监测争用 |

### 原厂照片与实物分开核验

[原车手册](https://drive.google.com/drive/folders/1BF-aR7EhsyWKW99geivCo0tjn1nO6wx9)内 `MICRO ROS-12.jpg` 的丝印为 `YB-EET01-V1.0`。与下述 V2.0 照片分档，不能跨修订推断线路、联锁和允许的电气参数。

[四电机控制板照片](https://github.com/YahboomTechnology/Mirco-Ros-Car_VM/blob/e097a1e076f1169be3e1282412ddc6418e8ba82a/01.Introduction/4.%20Introduction%20to%20microROS%20control%20board/4.%20Introduction%20to%20microROS%20control%20board.pdf)和[相机课程照片](https://github.com/YahboomTechnology/Mirco-Ros-Car_VM/blob/e097a1e076f1169be3e1282412ddc6418e8ba82a/16.ESP32%20basic%20course/17.%20ROS-WiFi%20camera%20module.pdf)的样板丝印为 `YB-EET01-V2.0`。它与双电机 MicroROS V2 产品名称分开记录。样板丝印不能填写为用户实物的 `pcbRevision`。

- 主板相机座按照片从上到下为 5V、GND、IO36、IO35。`expansion` 字段保存占用集合，不描述线序。核验期间 GPIO35、36 保留给扩展接头。相机侧资料中的 5V、GND、TX、RX 是另一视角，必须另核线束贯通、收发方向和信号电平。
- [原厂 STA 示例](https://www.yahboom.net/study/ROS-WiFi/11395)确认可读取 `sta_ip` 并用 YahboomCam 观看。网页直连仍须核对模块型号、地址、新鲜配对回读、CORS、响应和每帧长度。原版与 V2 附件分别审批。未核实协议时关闭图传，不自动发现、代理或改写模块配置。
- 原版 ROS-WiFi 与普通 ESP32Cam 的示例版本可能相同。[配置查询](https://www.yahboom.net/study/ROS-WiFi/11372)返回的 `wifi_ver` 单独不能证明模块或镜像身份。原版配对须核对授权档案 `cameraFirmware` 与现场 `moduleFirmware` 的独立镜像标识、三段版本和最新观察时刻。型号、版本或地址变化后停止取帧，不能自动继承原来的跨域许可。
- [原车模块教程](https://www.yahboom.net/study/MicroROS-ESP32/11342)与独立教程分别以 2.0.5 和 1.8.3 为例。[主控固件 2.1.0](https://www.yahboom.net/study/MicroROS-ESP32/11343)的同步能力不表示模块为同版。另款 V2 教学相机 `AI_V1.5.1` 的跨域 MJPEG 示例只用作格式测试，不能作为原版 STA 端响应证明。
- [附件参考档](../include/robot/RobotAuxYahboom.h)只提供约束。云台安装中位为 0° / 0°，不得在启动时写入例程角度。N4R2 在受管运动档案核验前保留 `AUX_YAHBOOM_N4R2_UNVERIFIED`。每次复位须具备晚于最新急停的本机复位观察、独立断动力和新鲜反馈。

## 2. 可离线使用的入口

从固件仓根目录执行。Python 3 标准库即可运行 [robot_acceptance.py](../scripts/robot-validation/robot_acceptance.py)，无需 ROS、串口或网络。输出只到标准输出。保存到本批新建的忽略目录，用 UTF-8，保留失败版本。下例使用 PowerShell 7，`$dir` 指向已有的空目录。先从原始材料填写模板，由独立复核人冻结文件并留存原始字节的 SHA-256，再将复核人给出的摘要填入相应变量。不要把待核文件当场重算出的摘要当作独立凭据。

```powershell
$tool = 'scripts/robot-validation/robot_acceptance.py'
python $tool template --environment esp32s3-F4R2 --mode whole | Set-Content -Encoding utf8 "$dir/scope.json"
```

| 操作 | 已填数据与用途 |
| --- | --- |
| `template` | 输出空白范围。默认 `esp32s3-F16R8`、`local`。有资料的参考字段预填，其余留空。生成模板不代表该组合可启用 |
| `board` | 独立对比冻结板档与测得的板档，含修订、资源和占用。可在无固件和无 ROS 时核对 |
| `graph` | 核对既有图谱快照和范围，不连接现场。可用于对照原厂固件 |
| `scope` | 核完整板档、选项、输入摘要、时限、资源、安全条件及适用的图谱契约 |
| `evidence-template` | 对完整范围生成待填证据单。每组只给一行样本字段，必须据实展开。未做的条目保留 `NOT_RUN` |
| `review` | 比对完整范围和证据单，核窗口、故障、板卡与资源。与正式 L0～L5 工具分开出结论 |

```powershell
python $tool board "$dir/scope.json" "$dir/board.json" --sha256 $scopeHash --evidence-sha256 $boardHash
python $tool graph "$dir/scope.json" "$dir/graph.json" --sha256 $scopeHash --evidence-sha256 $graphHash
python $tool scope "$dir/scope.json" --sha256 $scopeHash
python $tool evidence-template "$dir/scope.json" --sha256 $scopeHash | Set-Content -Encoding utf8 "$dir/evidence.json"
python $tool review "$dir/scope.json" "$dir/evidence.json" --sha256 $scopeHash --evidence-sha256 $evidenceHash
```

按模式和阶段单独选用命令。每次检查 `$LASTEXITCODE`。校验退出 1 表示 `BLOCKED`，先查固定原因码并保留原件。退出 0 的 `CONSISTENT` 仅覆盖所选材料的一致性。任何结果都不会授予发布许可。JSON 必须是本地普通文件，范围至多 64 KiB，其余至多 32 MiB，拒绝重复键、未知字段、非整数数值和以布尔值填数字。摘要为 64 位小写十六进制且非全零。使用匿名代号，不放 MAC、网络地址、账号、凭据、原始配置、授权令牌或私有日志。

### 2.1 冻结范围与读回

- `schema=1`。用 Unix 整数毫秒填写 `frozenAtMs`、`expiresAtMs`。只检查冻结后、到期前且不晚于本机现在的记录。到期后不能重签旧样本补测。完整范围要求 `custom=true`。离线文件不能设置设备的已验或已授权状态。
- `local` 只验无 ROS 底盘，`transport=none`、`graph=null`。`scalar` 只验通用 S3-F16R8 单个 Float32 发布，1 Hz，不含动作。`whole` 用于 S3-F16R8 和四电机 N4R2 的三发四收对照，保留 `FULL_GRAPH_REFERENCE_ONLY`。ROS 每份只选 `udp` 或 `serial`。选择串口只说明对照范围，不表示固件已支持该传输。
- `board` 先填匿名 `target`、实际 `module`、`pcbRevision`、`usbMode` 和 `pins`。通用 S3 按[仓库板档](../scripts/idf/build.py)比对，F8R8 为 Quad，F16R8 为 Octal 和原生 CDC，其余通用 S3 使用 USB Serial/JTAG。无 PSRAM 用 `none`。通用双轮删掉 m3/m4、将 `wheels` 改为 2，并缩短两组租约数组。通用板串口另在 `pins.agent` 填 TX/RX 两项。禁止照抄亚博脚位。
- `pcnt` 按轮填单元 0～3。`mcpwm` 按轮填组号 × 3 + 组内操作器号，范围 0～5。`ledc` 按舵机填通道 0～7。`lidarUart`、`agentUart` 为真实控制器编号，未用填 `null`。在 `reserved` 分别填其他占用，确无占用才写空数组。复用冲突和超额均阻断。四电机表保守预留全部板载脚和雷达口。实际定时器、比较器、生成器、禁能门、ADC 标定、驱动真值及布线仍需独立审查。不得从参考表推断亚博采用某个驱动芯片。
- 单独核板只需范围头、模式、传输与板档。独立的 `board.json` 与完整证据的 `observedBoard` 同形，四键分别为 `scopeSha256`、`observedAtMs`、`sourceSha256` 及 `board`。最后一项来自实物与资源读回，逐字段和计划核对。不得复制预期板档冒充读回。
- 完整范围的 `buildSha256` 绑定提交、工作树差异、双链工具、最终宏、分区、驱动、依赖锁和构建收据清单。应用、Web、配置与版本、实例与负载、回退材料、原理图和实测布线各自摘要另填。用 `observedInputs` 逐项比对。将采样计划、业务频率、设备和 Agent 版本、故障方法、网络干扰和隔离条件写入冻结清单。
- `maxAgeMs` 与 `queueTimeoutMs` 达到即失效。`maxIdleMs` 限制业务最长静默，`maxRecoveryMs` 从故障实际解除起算。`queueLimit` 为预定同一队列的上限。运动必须预先给定正整数 `TcmdMs`、`ToutMs`、`TstopMs`、`DstopMm` 及保护隔离、硬件真值表摘要。独立反馈方法 `feedbackMethod` 可选 `optical`、`tachometer`、`motionCapture`、`externalEncoder`、`instrumentedBench`，另存距离基准与仪器精度。未知时禁止带载。

## 3. 只读上位机核验

### 冻结图谱

观察原厂参考时，仅需填写范围时间、目标档、传输和 `graph`，保留目标档内已知的固定字段，未知板修订仍待核。填写全限定节点名 `node`、`domain`（本项目 0～101）、`topics`。节点与话题使用同一命名空间，例如节点 `/car1/YB_Car_Node` 对应 `/car1/imu`。板端方向为 `pub` 或 `sub`。按独立的版本资料或已冻结对照填写 `reliability`，可取 `RELIABLE` 或 `BEST_EFFORT`。本核验范围使用 `VOLATILE`，不猜原厂实际 QoS。

| 板端 | 相对根命名空间的话题 | 类型 | 仍要另验 |
| --- | --- | --- | --- |
| 发布 | `/imu` | `sensor_msgs/msg/Imu` | [六轴发布例程](https://www.yahboom.net/study/MicroROS-ESP32/10596)，同帧、单位、坐标、时间戳和协方差 |
| 发布 | `/odom_raw` | `nav_msgs/msg/Odometry` | [原始里程](https://www.yahboom.net/study/MicroROS-ESP32/10595)的距离、转角和 frame_id，交给[上位机融合](https://www.yahboom.net/study/MicroROS-ESP32/10498) |
| 发布 | `/scan` | `sensor_msgs/msg/LaserScan` | [雷达例程](https://www.yahboom.net/study/MicroROS-ESP32/10597)的 360 点距离与强度、角度方向、无效点、序列化字节和可靠流预算 |
| 订阅 | `/cmd_vel` | `geometry_msgs/msg/Twist` | 隔离链路、唯一授权速度源、限幅、超时、重连不复动。Twist 自身无源时间戳 |
| 订阅 | `/beep` | `std_msgs/msg/UInt16` | 持续时间白名单与欠压报警优先 |
| 订阅 | `/servo_s1`、`/servo_s2` | `std_msgs/msg/Int32` | 两路独立校准有符号角度、机械限位和失联处置 |

[原厂节点说明](https://www.yahboom.net/study/MicroROS-ESP32/10495)把里程发布列为 `/odom`，查询却使用 `/odom_raw`。本表按发布代码与融合教程核原始量。发现原版只发 `/odom` 时记录固件版本和差异，不能静默映射。板端额外发布 `/odom`、`/tf` 或 `/tf_static` 也会阻断本表。

### 在线观察边界

仅在**另获图谱发现许可**、已核目标且控制端隔离后使用 [ros_graph.py](../scripts/robot-validation/ros_graph.py)。前置环境为 Ubuntu 24.04 或等价的已授权隔离环境、ROS 2 Jazzy、Fast DDS 和对应的 [rclpy](https://github.com/ros2/rclpy/blob/jazzy/rclpy/rclpy/node.py) 和已由现场维护的 Jazzy Agent。记录主机、VM 网络模式、容器摘要、设备映射、Agent、组件和 RMW 版本。不要为发现图谱开放全设备映射或启动镜像烧录。

```bash
python3 scripts/robot-validation/ros_graph.py --observe "$dir/scope.json" --sha256 "$scopeHash" --discovery-seconds 5
```

该命令会参与 DDS 发现，ROS 客户端自身可能建立参数事件端点。脚本在加入域之前要求 ROS_VERSION=2、ROS_DISTRO=jazzy 且实际加载 rmw_fastrtps_cpp，拒绝其他发行版与中间件。观察节点关闭 rosout、参数服务与类型描述服务，不创建机器人发布者、动作、订阅或服务调用，不打开串口、不启动 Agent、不修改设备。发现等待可设 1～30 秒，随后隔 1 秒核两次，检查同名节点、话题方向与类型、发布者数量及[对端 QoS 兼容性](https://github.com/ros2/rclpy/blob/jazzy/rclpy/rclpy/qos.py)。最多处理 512 个节点、每话题 64 个订阅端。控制话题允许无发送端，发现多个发送端阻断。仅将成功输出保存为本次 `graph.json`。正常退出只证明当次图谱符合所选映射，不能证明端到端收发、队列深度、消息新鲜度、节点身份或停车。

图谱快照的 `observerDistro` 与 `observerRmw` 分别记录观察端的环境发行版和实际加载的 RMW。缺字段、非 `jazzy` 或非 `rmw_fastrtps_cpp` 的旧快照不用于本批验收。上述字段无法证明对端 Agent 或固件版本，另核它们的构建清单与摘要。两个 4 MiB 串口遥测候选使用独立的双发布契约，不能套用单标量或整车图谱。

## 4. S8 分档实机清单

下表各项均为 **NOT_RUN**。以每个实际板修订、输入、负载和传输为一份范围。校验器只接收前述三种机器人组合，十档常规回归作为独立来源清单交叉核验。不得把 N4R2 或 P4 并入十档。

| 分档 | 独立核验与阻断点 |
| --- | --- |
| 经典 ESP32 的 F4R0、F8R0、F8R8，C3 的 F4R0，C6 的 F4R0、F8R0 | 保留原主营业务。六档逐项拒绝机器人宏、别名、模板和跨芯片导入。两条构建链、ELF、依赖、Web 清单、启动与运行注册均无机器人增量 |
| 通用 S3-F8R0 | 双轮本地、IMU、最多 32 区摘要。无 PSRAM，不验整帧。面板冲突须拒绝 |
| 通用 S3-F8R8 | 四轮本地、IMU、摘要。检查 8 MiB 槽、Quad、屏幕和媒体互斥 |
| 通用 S3-F16R0 | 四轮本地、IMU、最多 32 区摘要。严核内部连续块与并发，不验整帧 |
| 通用 S3-F16R8 | 本地与显式 ROS 单标量分别验。四轮、双舵机、整帧、三发四收仅整车目标，严查 OPI、USB、TLS、Web 与重连峰值 |
| 亚博 N4R2 | 单槽容量、同机回退、独立断动力与停止证据缺一项即隔离。只能单列原厂互通、本地子集、完整原板和 APP 结果 |
| P4-F16R32、P4-F32R32 与既有专板 | 另立主控、协处理器、网络、分区、屏幕和触摸证据。微雪 7B 和 7B-C 分开，不接受通用 S3 结果、探针或临时 ELF |

按[驱动验收](driver-reliability/hil.md)和[原计划第 10 节](micro-ros-robot-peripherals-plan-20261231.md#acceptance)准备证据。

1. **关闭、恢复和回归**。A、D 各十档独立检查原推荐、拟定定位、加回功能、超限及还原。B 比较既有串口、媒体、扩展和非法组合。C 逐档作上述六档拒绝验证。保留静态、双链、Native、主机、驱动和离线浏览器退出码及差异清单。E 独立驱动与无 ROS 底盘，F 独立标量、接入与故障重连，分别验无反向依赖。
2. **无动力到实物**。先核身份、备份、独立保护、灯键、蜂鸣、ADC、总线和传感器，核逻辑分析仪与示波器。依次验断动力输出、隔离单轮、轮组、经授权带载停车，再验云台和雷达。记录最大边沿率、测速误差、PID 超调、距离和角度误差，逐故障记录实际停车。缺少板级真值或独立急停即停在无动力阶段。
3. **G、H、I**。手机与桌面逐验松手、失焦、崩溃、双端接管、断网、控制页重入和急停。并发峰值要在同机同窗叠加已批准的控制、图传、Web/SSE、通信及导航。升级、降级、写满、断电、缺依赖和回滚须保留配置与身份，复核旧速度不会重放。
4. **上位机配套分列**。电脑 UDP 与树莓派串口分别留证。独立验证 Wi-Fi 与 BLE 数据、图传手配与自动联配、相机校正、云台标定、PD 和充电。键盘、手柄、VM、手机页与原厂 APP 分别核失联与接管。URDF、TF、RViz2、姿态估计核时间、方向、唯一发布者与无环。分别用 Gmapping、Cartographer 保存并重载地图，Nav2 测定位、目标、避障、取消和断链。APP 必须使用真实版本完成闭环。至少双车同时检验域、命名空间、坐标前缀与权限隔离。
5. **场景与复现**。雷达避障、跟随、警戒、巡逻各验无效帧和目标丢失。OpenCV、MediaPipe、跟踪、巡线、手势及动作组逐项保留输入样本、帧率、时延、误识别、冻结和人工接管结果。记录教学环境、工具、模型与镜像来源，独立重现仿真和录包回放。回放必须在隔离环境，不接执行器。上述配套均需独立原始材料与人工复核，核心图谱或 `review` 不会给出厂商兼容结论。

## 5. 填写与判读证据

- **收据与容量**。每条 `checks` 填独立运行 ID、范围摘要、来源清单摘要、完成时间、实际状态、正观察数、失败数。A～D 的每条来源另核目标环境与统一输入，不能把其他档的原始材料改名复用。先核身份与保护再按台架顺序递进。`appBytes` 用应用长度，`filesystemBytes` 用实际文件系统占用，按仓库 CSV 核算。单槽百分比保留两位，达到 90% 提醒，98% 阻断。归档另核单件和合计增量。峰值 P95 与不少于三次基线的中位数比较，增幅同时超过 10% 和 20 ms 阻断，每次仍受绝对上限约束。每个所有者至少重入 100 次，ROS 另验至少 100 次 Agent 故障重建。
- **连续窗口**。按 [8/24/72 小时流程](../scripts/README.md#8-小时-web-功能验收)分别保存原报告。8 小时取最终浏览器 verdict，24、72 小时取只读监测 summary，另核真实退出码、无续跑、完整覆盖。按 [L5 材料规范](driver-reliability/soak.md)展开 `samples` 和 `stack`，每组至多 25,000 行。每行绑定范围、运行、启动、从 1 连续编号、进程单调毫秒与墙钟。双钟跨度均足时，尝试次数等于行数且覆盖至少 90% 向上取整，D6 间隔 300～600 秒、首尾偏差不超过 600 秒、标志为零、完整组最低栈余量至少 512 B。
- **资源与业务**。内部空闲、最大块、PSRAM 的最低值和首末下降按[发布阈值](../scripts/device-stability-thresholds.json)及首尾各 20% 中位数核对。R0 的 PSRAM 填 `null`。Web 另查活动与冷却、菜单完整性和 5000/7000 ms P95。所有异常计数必须为零。每类 `counts` 和 `observedAt` 来自独立成功事件，不更新计数不得刷新时间。控制反馈、规则、采集、Agent 发送和接收各自核对。纯本地不补网络计数，纯标量不补指令。既有 MQTT/Modbus、每核 CPU、新任务栈、DMA、积压趋势和资源释放必须保留各自原始报告。
- **实时性**。运动按冻结的 10 ms 周期检查，正常窗口最大执行 5000 μs、唤醒绝对偏差 P99 最多 1000 μs、命令年龄严格小于 `TcmdMs`。高频原始记录单独保存。独立接收端在首末样本间按 60 秒窗、每秒滑动一次汇总各流最小和最大条数、总窗口数、最大时延与最大静默，频差不超过 5%。逐流 `received` 取整个样本区间的有效收件数，不累加重叠窗口，合计须等于 `agentTx` 的首末增量。初始目标为标量 1 Hz、IMU 和原始里程各 20 Hz、扫描 10 Hz。事件型命令按触发逐条复核。汇总值不能证明原始记录真实或完整。
- **故障**。每项使用独立运行和独立来源，不与正常窗口或其他故障重叠。填 `before`、`fault`、`after` 三条，故障时无有效时间且成功数不变。明确记录实际解除的 `clearedWallMs`、`clearedMs`。恢复必须在两个时钟上均未超期，且每类计数增长、真实事件时间晚于解除。运动故障用独立仪器同一单调时基的 `lastCommandMs`、`fault.sampleMs`、`safeOutputMs`、`stoppedMs` 及 `distanceMm` 逐项验最大值。超时场景的故障起点为最后有效命令加 `TcmdMs`。确认安全输出与机械停稳后才允许解除，保持停机，禁止复动。
- **决策**。缺证、错板、超时、重复运行、输入漂移、未实测、来源无法回查、超出可验证协议范围均阻断对应组合。原配置回归影响共享变更时阻断主发布。单一候选失败须隔离并复核共享输入。当前 [driver-hil-soak.js](../scripts/driver-hil-soak.js) 不受理独立 local 或 microRos 的 L5 认证，本工具只作补充预检。正式 L5 还需原工具支持、冻结的完整原始证据及独立复核。任何模板、哈希一致或 `CONSISTENT` 都不能代替授权、实测、正式收据或发布决策。回退先撤权、确认物理安全，再停协议和驱动并回读，恢复须按同机材料和新授权操作。

[离线用例](../test/unit/test_robot_acceptance.py)仅在测试内构造合成材料，由主会话按批次统一执行 `python -m unittest discover -s test/unit -p test_robot_acceptance.py`。不接现场，不把夹具写入实物证据。

<a id="robot-preflight"></a>

## 6. R51～R57 离线准备与上电前核对

当前开发状态和构建数据见[计划 11.3](micro-ros-robot-peripherals-plan-20261231.md#r51-r57)。按[整车开发组合](robot-micro-ros-build.md#robot-kit)选择固件。现有 `whole` 验收表固定为三发四收，包含整帧扫描。额外电池发布和不含扫描的串口档需要分别留证，不能套用该表判为整车通过。每台设备单独保留以下记录。

1. 对照 PCB 正反面、主控模组、容量、总线和所用附件，记录接线审核号。YB-EET01-V1.0、YB-EET01-V2.0 照片和另一代课程板不能相互代证。F4R2 只说明容量，页面模板没有授权效力。
2. 先确认独立断能、断能回读、现场急停和复位条件。缺少任一项时保持无动力。核查四个轮位、编码器方向、双舵机安装、限位与有源鸣笛。S1/S2 的课程启动值 0/−60 不能充当机械中位或自动动作。图传仍需原版模块身份、同一镜像版本和 STA 的 HTTP、跨域及帧头实证。
3. 根据实际安装记录静止姿态、重力方向、温度和六轴读数，分别计算加速度、角速度偏置，保留重力分量。先预检再保存，重读核对。记录电池分压实测值、触发和恢复条件。雷达记录安装角、扇区编号、距离门槛及遮挡。无效、过期或不同代次的观测不得延续旧事件。
4. 先用离线记录核对车号、时钟、话题、单位和 frame，再核对只读遥测。控制验收单列独立授权、重复包、乱序、断链、抢占、急停和复位。每项同时记录许可变化、停机时序、信号空闲与物理反馈。重连后不得补发动作。
5. 按第 4、5 节分别留存实机与长测证据。开发固件的编译通过、页面草案和主机回环均不能代替这些记录。
