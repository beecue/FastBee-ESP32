# ESP32-S3 的 micro-ROS 开发包与接入

[FastBee-Robot 隔离联测](#r58-link)

整车多话题、控制权限和观测回放见[第 8 节](#robot-kit)。

本专项对应[机器人计划第 7 节](micro-ros-robot-peripherals-plan-20261231.md#ros)。通用产品默认不编入 micro-ROS。第 1 至 5 节说明 S3-F16R8 控制台定制包，第 6 节说明独立的 S3 4 MiB 串口固件，第 7 节说明 4 MiB Web 控制版。各目标单独准备依赖并核验，禁止互换。主机隔离回环结果见 5.2，板端 Agent 联调、USB/UART 隔离和硬件仍待验证。

## 1. 首轮试验范围

本项目与 FastBee-Robot 共用 **ROS 2 Jazzy**。上位机为 Ubuntu 24.04、`rmw_fastrtps_cpp`，仿真配 Gazebo Harmonic。板端只交叉编译 Jazzy 的 C 类型支持与 Micro XRCE-DDS 客户端。上位机的 micro-ROS Agent 也须单独锁定 Jazzy 来源和产物摘要。旧 Humble 方案仅作历史参照，禁止混用头文件、静态库和测试收据。相关依据见 [ROS 2 发布周期](https://github.com/ros2/ros2_documentation/blob/rolling/source/Releases.rst)和 [Gazebo 配对表](https://gazebosim.org/docs/harmonic/ros_installation/)。

- 只在通用 `esp32s3-F16R8` 显式定制。保留认证、会话、Web 和机器人控制台。最小试验使用 UDP 单播 IPv4，发布启动后单调秒数 `uptimeSeconds`，类型 `std_msgs/msg/Float32`，1 Hz。[配置接口](../src/robot/RobotConfig.cpp)要求填写绝对话题，如 `/unit/uptime`，节点命名空间可填 `/unit`。两者分别保存，命名空间不会再拼到绝对话题前面。Agent 地址、端口和 Domain 由试验配置提供。
- 开启 `microRosOdometry` 及其本地依赖后，可改用[原始里程计](../include/robot/MotionTelemetry.h)单发。映射固定为 `pub`、`/odom_raw`、`Odometry`、`base`、1 Hz。必须具备受信绑定、标定和有效的轮组反馈。缺失或过期时不发布。两种试验共用一个发布名额，不能同时启用。标量加里程计的开发包选择 `--transport udp --groups scalar odometry`，与纯标量包分开核验。
- 预览命令为 `npm run configure:features -- esp32s3-F16R8 --robot-dev --on microRos,microRosUdp,microRosScalar`。确认实际输入、冲突和预算后由主构建流程决定是否追加 `--write`。运行时 `robot`、`microRos` 均默认关闭，沿用功能配置页。编入没有自动连接、开串口或接管运动的副作用。
- 关闭时不需要 ROS 包、额外 Python 模块或网络下载。回退时先由所有者停用连接，核实清理结果，再按原配置关闭传输、消息组和核心并重新构建。若原先就是推荐配置，可先预览 `npm run configure:features -- esp32s3-F16R8 --reset`。不要用重置覆盖不相关的定制项。
- 双链使用相同静态库和头文件。固件直接调用 Jazzy 的 `rmw_microxrcedds` 与生成的 C 类型支持，不启动另一套网络初始化、DNS、定时器或执行器。本节单话题试验只用一条发布映射。整车多话题配置见[第 8 节](#robot-kit)。当前控制台不授予执行器许可。串行定制需要本地受信板档先通过 [bindRobotSerial](../include/robot/RobotAgent.h) 提供独占租约，网络请求不能选择硬件端口。

## 2. 单独准备依赖

[官方 Jazzy 组件](https://github.com/micro-ROS/micro_ros_espidf_component/tree/5cd71f525eedc1e59a48e3a12184ba75b60b05b7)的 [idf_component.yml](https://github.com/micro-ROS/micro_ros_espidf_component/blob/5cd71f525eedc1e59a48e3a12184ba75b60b05b7/idf_component.yml) 标为 24.0.0。[默认 colcon.meta](https://github.com/micro-ROS/micro_ros_espidf_component/blob/5cd71f525eedc1e59a48e3a12184ba75b60b05b7/colcon.meta) 为 1 节点、2 发布、2 订阅、1 个历史槽。[上游 Makefile](https://github.com/micro-ROS/micro_ros_espidf_component/blob/5cd71f525eedc1e59a48e3a12184ba75b60b05b7/libmicroros.mk) 按分支取源码。这里用[版本锁](../scripts/robot-ros/jazzy.lock.json)固定组件、5 个关键构建输入摘要、29 个直接源码仓的提交和全部源码树摘要、SDK 和主要 Python 依赖。完整 Python 环境及工具版本仍需随试验单独存档。

[准备工具](../scripts/robot-ros/prepare.py)只供明确授权的离线构建流程调用。先在干净 Linux 或 WSL 环境准备 ESP-IDF v5.5.4、Xtensa `esp-14.2.0_20260121`、Git、GNU Make、GCC/G++、CMake 和 Ninja。使用独立的 IDF Python 环境，不加载其他 ROS 工作区。项目和工具链路径避免空格。下列命令从仓库根执行。

```sh
. "$IDF_PATH/export.sh"
python -m pip install catkin-pkg==1.0.0 colcon-common-extensions==0.3.0 colcon-core==0.19.0 lark==1.2.2 empy==3.3.4
python scripts/robot-ros/prepare.py --transport udp --groups scalar
```

最后一行只打印输入。确认资源与网络条件后，按项目共享构建锁串行执行下列**独立依赖构建**。它会联网获取锁定源码，并在仓库 `tmp/fastbee-ros-*/` 的新隔离目录执行 IDF 配置阶段的交叉编译，不写入设备。

```sh
python scripts/robot-ros/prepare.py --transport udp --groups scalar --build
```

准备工具只修改该隔离目录中的副本。它核对上游摘要，提前按固定提交取源，去除浮动分支下载和无对应目标的依赖，串行执行 colcon，关闭示例 WiFi 与以太网初始化，保留上游交叉工具链和静态库打包流程。每次使用新目录，失败后保留现场。输出 `package/` 含 `libmicroros.a`、`include/` 和 `manifest.json`。只把这整个目录作为输入，避免将源码仓和临时构建树放入固件依赖目录。

受信准备过程必须留存输出的 `FASTBEE_MICRO_ROS_SHA256`，它是清单原始字节的摘要。两条构建链使用同一值和 `FASTBEE_MICRO_ROS_DIR`（当前操作系统下包目录的绝对路径）。不要用待验包现场计算的摘要替代受信记录。跨系统拷贝时保持内容和换行不变。

## 3. 构建入口与资源上限

[双链接入函数](../scripts/robot-ros/integration.py)分别为 `configure_platformio(env, flags)` 和 `configure_idf(target, defines)`。前者在 PlatformIO 的 pre 钩子内设置搜索路径及完整库文件，重复调用核查身份。后者返回附加的 CMake、输入目录和清单摘要。关闭时不打开依赖目录。检查项包括板档和显式开发宏、清单与逐文件摘要、归档成员的 Xtensa ELF 类型、生成的 RMW 和 XRCE 头。准备阶段另查符号。实际链接、SDK ABI、内存余量及 Agent 互通仍须分别验收。

| 编译组 | 底层消息 | 应用映射上限与负载 |
| --- | --- | --- |
| `scalar` | Float32、Bool、UInt16、Int32 | 轻量上限 2 发 2 收，合计发布 ≤10 Hz，首轮入口收紧至 1 发 0 收、1 Hz |
| `motion`、`sensors`、`odometry` | Twist 订阅、Imu 与 Odometry 发布 | 标准上限 3 发 4 收，IMU 和里程计各 ≤20 Hz，合计发布 ≤50 Hz |
| `scan` | LaserScan 发布 | 至多 1 个整帧话题、360 点、≤10 Hz，完整组合 ≤4 发 4 收，合计发布 ≤60 Hz，串口整帧未准入 |

传输只能选一种。UDP 使用已有 STA。串行验证包用 `--transport serial`，走带帧边界的 custom transport。其他消息组需同步选取本地数据源及对应宏，单独准备匹配的包。归档可包含上游生成的额外类型，最终固件引用范围应以链接图和符号核验。

- 单节点、单会话、单等待集，禁止 RMW 动态扩池。传输 MTU 为 512 B，输入可靠流深度 2，输出深度 4，含扫描时输出深度 8。轻量和标准的 RMW 接收历史总槽数为 2、4。应用各订阅 KEEP_LAST 深度 1，volatile。标量、IMU 及订阅用 Best Effort，Odometry 和 LaserScan 用 Reliable。
- 估算 CDR 上限依次为标量 4 B、Twist 48 B、Imu 352 B、Odometry 800 B、LaserScan 3072 B。发布预检按每条另加 48 B、总计 ≤60,000 B/s。该估算未覆盖实际分片、确认、重传及系统开销。请实测最大帧、最长名称、同负载峰值和堆栈，实测前禁止按此推断硬件稳定。
- 话题名限 63 字节。配置页仅接受绝对话题。底层 C++ 接口另支持相对话题，按命名空间展开后查重。节点非空，Domain 为 0 至 101。样本序号须非零、逐源递增，采样时间来自与 `millis()` 相同的单调钟。时间同步仅用于 ROS 时间戳。失效、非有限、重复、过期样本都不发布。IMU 采用 SI 单位，无有效姿态时写入协方差首项 -1。里程计由来源提供坐标系和协方差。整帧借用不可变快照直到 `releaseSample`。

## 4. 运行时调用与故障恢复

[MicroRosClient.h](../include/robot/MicroRosClient.h) 提供 `FastBee::Robot::microRosClient()`。外层单一低优先级 worker 依次调用 `start(config, hooks, probeOnly)`、`tick()`、`status()`、`stop()`，跨任务只交接状态副本，回调禁止重入。首次申请和持续运行均由外层核对内存及功能准入。调用期间不持运动控制锁。

1. `start` 只受理配置。短探测只有 `reachable` 或 `unreachable`，不创建 ROS 节点。正式连接逐项完成探测、会话、节点、实体和同步。带 Header 的发布缺时间同步时不进入运行。探测与心跳单次预算 40 ms，创建超时设为 100 ms，连接尝试 2 次，间隔参数 100 ms。单次操作可能包含多条中间件请求，最大占用时间待实测。
2. 每轮先取就绪输入，再至多发布一个样本。每秒心跳，约每分钟校时。断线后先撤权再逆序销毁，退避从 500 ms 倍增至 16 s，另加 0 至 250 ms 抖动。销毁使用 Best Effort，成功仅说明本地清理返回成功，远端实体消失另验。任何本地清理失败进入 `blocked`，禁止覆盖或自动重用。重连时产生新代次，旧授权、命令及结果不明的样本不能自动重发。
3. `tx` 为中间件受理的发布数，`rx` 为取出的输入数，均不能替代对端观测或动作反馈。订阅需要 `authorized`、`input`、`revoke`。只允许受信上层按代次授权并重新校验有限数、单位、速率和本地时效。Twist 仅接受线速度 x 和角速度 z，必须设置正的双轴上限及 ≤250 ms 的年龄上限。普通 Twist 没有源时间和序号，不能证明端到端新鲜度。实际输出还需独立停机、绑定校准、蜂鸣器白名单和限时、舵机机械行程等上层保护。单话题发布试验不提供这些动作许可。整车接入仍须独立授权。
4. 串行回调只接受平台独占租约。UART 限控制器 1 或 2，需要明确波特率。独立 USB CDC 必须与控制台和日志通道分开。平台负责核对物理端口、引脚、资源冲突和所有权，读写回调遵守超时，短写触发撤销；未绑定时拒绝启动。UDP 不调用 WiFi 配网，域名只允许已有非阻塞解析器提供已解析 IPv4，当前正式入口只接受字面单播地址。

## 5. 主会话统一验收清单

- [状态机与映射用例](../test/unit/test_robot_ros.py)使用[主机边界替身](../test/unit/cpp/robot_ros_harness.cpp)，覆盖关闭、标量、组合、串口、回绕、退出重入、失联、过期、撤权和清理失败。[依赖用例](../test/unit/test_robot_ros_build.py)只验证解析和拒绝路径。测试夹具不能作为真实库或 Agent 证据。
- 在相同冻结输入上核对关闭、编入未启用、Agent 缺席、运行、重连，以及回退后两条链的依赖树、符号、Flash、内部 DRAM、最大连续块、任务栈和 PSRAM。记录包清单与 Agent 实际版本或镜像摘要，保留失败收据。
- 取得设备授权后，在隔离网络按实际端口和 Domain 启动 Jazzy Agent，核对节点与 `ros2 topic info /unit/uptime --verbose`。用 `ros2 topic echo /unit/uptime std_msgs/msg/Float32 --qos-reliability best_effort` 核对秒数和频率。另测 Agent 重启、STA 丢失、长时弱网、串口混流和并发业务。没有这些记录时保持待验证。

<a id="jazzy-interop"></a>

### 5.1 FastBee-Robot 的接入条件

当前 FastBee-Robot 是隔离的单车仿真。以其 `docs/INTERFACES.md`、`src/fastbee_robot_base/config/controllers.yaml` 和 `src/fastbee_robot_base/README.md` 为准。只核对消息契约，不接入仿真网络、派发服务或速度门。微控制器和主机分开建包。编译时保持 IDF 环境干净，验证主机时仅加载 Jazzy 及审核过的同版安装空间。

| 接口 | 首轮验证与拒绝条件 |
| --- | --- |
| 域和命名 | 用独立回环网络、域和进程树做主机试验。主机与客户端核对同一 Domain、节点名、完整话题名与 QoS。独立串口候选固定域 20。仿真单独选择域和分区，禁止自动桥接。绝对话题逐车核对，禁止多个来源覆盖同一输出。 |
| 观测 | 先核标量样本、频率和重启后序列，再核受信轮组的原始里程计。消息类型、来源、时间戳、坐标系、单位、协方差和过期样本各自检查。1 Hz 试验不能直接满足仿真 50 Hz 的轮反馈要求。只允许 EKF 发布 `odom → base_link`。 |
| 时间 | 真实传感器保留采样时刻并经 Agent 校时。失去同步时停发带时间戳的样本。仿真只用 Gazebo `/clock`。禁止把系统 UTC 或接收时刻直接替换成仿真时间。停车截止、撤权和超时始终使用本机单调时钟。 |
| 指令 | 亚博原厂的 `geometry_msgs/msg/Twist` 只作兼容性核对。上位机使用 [TwistStamped](https://control.ros.org/jazzy/doc/ros2_controllers/diff_drive_controller/doc/userdoc.html)，还检查原始时刻、单一发送者、序号、许可代次和心跳。不能给旧消息补接收时间或把速度话题直接重映射到执行器。现阶段禁止 ROS 驱动真机。 |
| 运动学 | 仿真保留 100 Hz 双轮差速控制器。若真机选择 S3 本地四轮闭环，主机须使用独立底盘适配器，避免二次差速换算。断链撤权、急停锁存、独立禁能与复位回读必须单独验收。 |

### 5.2 Jazzy 主机隔离回环

[主机入口](../scripts/robot-ros/agent/jazzy.py)与[依赖锁](../scripts/robot-ros/agent/jazzy.lock.json)用于 Ubuntu 24.04 amd64，要求 Python 3.12、C/C++ 编译工具、CMake、Jazzy 的 rclpy、std_msgs、Fast DDS 2.14.8、Fast CDR 2.2.9 和 rmw_fastrtps_cpp 8.4.6。固定 [micro-ROS Agent 5.0.2](https://github.com/micro-ROS/micro-ROS-Agent/tree/81c801d913ee5a763f200cf26a39b860a2c491e5) 与 Micro XRCE-DDS Agent 2.4.3。客户端、micro-CDR 和 micro_ros_msgs 的来源须与板端锁一致。

从仓库根目录执行。仅 `fetch` 需要联网，已有完整缓存可跳过。其余步骤在共享构建锁下串行运行。要求能创建私有用户、网络、IPC、PID 和挂载命名空间。无法隔离时停止，不能退回宿主网络。

```sh
/usr/bin/python3 -I -B scripts/robot-ros/agent/jazzy.py fetch
/usr/bin/python3 -I -B scripts/robot-ros/agent/jazzy.py build --jobs 2
/usr/bin/python3 -I -B scripts/robot-ros/agent/jazzy.py udp
/usr/bin/python3 -I -B scripts/robot-ros/agent/jazzy.py serial
```

各次结果独立保存在 `tmp/fastbee-jazzy-agent/`。每条链分别检查 Domain 20 的 `/fastbee/jazzy_probe/int32`。主机 XRCE 客户端分两代发送共六个有序 Int32，独立 Jazzy 订阅者核内容。中间停掉 Agent，确认失联、旧发布端消失、会话重建且旧帧不重放。最终检查端点清理。UDP 仅走回环，串口只用临时伪终端。两项均不使用板端 ELF，也不计作真实 UART、无线网络或实车通过。

2027-01-01 在隔离环境完成 Jazzy 主机回环。UDP 和伪终端各自收到 `-1001, -1002, -1003, 2001, 2002, 2003`，发布者数量均为 `0 → 1 → 0 → 1 → 0`。首次试验只有 XRCE 确认，独立订阅者漏收启动样本，修正后才复验通过。为覆盖 DDS 发现延迟，仅回环探针按会话代次使用可靠传输、Transient Local 和四条历史。固件话题的 QoS 保持原设置。

## 6. ESP32-S3 4 MiB 独立串口固件

**仅供离线构建，板卡与实物状态为 `UNVERIFIED`。** [亚博四电机版资料](https://www.yahboom.net/study/MicroROS-ESP32/10585)标注 ESP32-S3-WROOM-1U-N4R2。实物修订尚未确认。[板档核对表](robot-yahboom-acceptance.md)继续适用。两个串口候选都不能用来推断 V2 双电机板、平衡车或其他同容量板的接线。

| 独立构建目标 | 内存约束 |
| --- | --- |
| `esp32s3-F4R0-ros` | 4 MiB Flash，禁用 PSRAM。只用内部 RAM，不探测外部 RAM，也不能证明板上没有外部 RAM |
| `esp32s3-F4R2-ros` | 4 MiB Flash，要求 2 MiB Quad SPI PSRAM。启动初始化并检查容量，常规分配仍使用内部 RAM |

这两个目标由[独立构建入口](../scripts/robot-ros/firmware.py)生成。通用 `esp32s3-F4R0` 不使用该入口。独立镜像只包含 ESP-IDF、串口传输和共享的 micro-ROS 客户端，无 FastBee Web、Wi-Fi 配网、OTA、运动订阅或执行器驱动。以[原厂串行教程](https://www.yahboom.net/study/MicroROS-Board/10796)为试验依据，UART2 使用 TX GPIO43、RX GPIO44、921600 8N1、Domain 20。必须先核对桥接芯片和实际接线。应用和二级引导关闭控制台日志，不卸载 UART0，ROM 启动输出仍需实测隔离。

[固件入口](../scripts/robot-ros/standalone/main.cpp)使用主任务的 16 KiB 栈和 2 KiB RX 环形缓冲，单次收发预算不超过 40 ms。内部 8 位可用堆低于 32 KiB、最大连续块低于 8 KiB 或任务栈余量低于 2 KiB 时停止会话。阈值为试验保护值，仍需同负载实测。Agent 缺席时退避重连，清理失败时停止重试。节点 `/fastbee_s3` 每秒各发一次 `/fastbee/uptime_seconds`（Float32）和 `/fastbee/internal_free_bytes`（Int32）。均用 best effort，深度为 1。前者使用单调时钟，后者只计内部可按字节访问的堆。

主会话在第 2 节的受控环境中持锁串行运行。省略 `--build` 仅输出配置。

```sh
python scripts/robot-ros/prepare.py --transport serial --groups scalar --firmware esp32s3-F4R0-ros --build
python scripts/robot-ros/prepare.py --transport serial --groups scalar --firmware esp32s3-F4R2-ros --build
```

构建按[现有 4 MiB 分区](../partitions/4MB.csv)检查应用长度、链接符号与合并镜像分段。成功后 `FASTBEE_ROS_CANDIDATE` 指向独占的 `tmp/fastbee-ros-*/candidate/`，内含带 `UNVERIFIED` 的合并镜像和 `receipt.json`。回执列出镜像及输入摘要、依赖包、容量与未测项。合并镜像含引导程序、分区表、初始 OTA 数据和单应用，不打包 Web 或文件系统。不能作为现场保配置更新或正式发布镜像。回退时丢弃候选选择，通用环境无需恢复依赖。

统一验收需核对两个目标的独立收据、配置与错误混用拒绝。实机另行授权后，核对容量、串口独占、无日志混流、Agent 重启和断线重入，再按 Domain 20 观察两话题的实际值与频率。不得用本地发送计数代替上位机接收证据。

## 7. ESP32-S3 4 MiB 独立 Web 控制版

同一容量标识有两条互斥的开发路径。选择前要同时核对目标名、入口、传输和产物清单。两条路径都不加入常规编译、在线烧录或升级清单。

| 项目 | ESP-IDF 串口遥测 | FastBee Web 控制 |
| --- | --- | --- |
| 入口 | `prepare.py --firmware` | `prepare.py --control-sdk` 加 [control.js](../scripts/robot-ros/control.js) |
| 通信 | 独占串口，运行时间和内部空闲堆 | STA 上的 UDP。默认发布运行时间或受信里程，F4R2 整车另支持多话题和受控订阅 |
| 页面与存储 | 不包含 Web 和 LittleFS | 机器人控制台、功能配置、外设和零代码执行，包含 LittleFS |
| 能力限制 | 无驱动和运动指令 | F4R0 最多两轴、两轮，F4R2 最多四轴、四轮。仅在实际资源、板档和安全许可符合条件时可用 |
| 产物证据 | `candidate/receipt.json` | `dist/firmware/<目标>/control.json` 和 `manifest.json` |

通用 `esp32s3-F4R0` 不具备机器人控制能力。两种开发控制包均默认关闭机器人，保留原有认证、配置事务和资源准入。编入客户端不能代替实际可用内存，缺少受信板档时不允许输出。F4R2 的 2 MiB PSRAM 仍不能替代内部堆。

**依赖与构建。** 本节使用 `--control-sdk`，不使用第 6 节的 `--firmware`。从项目根目录按第 2 节准备固定的 Jazzy 环境，在持有构建锁的隔离工作区串行执行。以下仅示例 F4R0。测试 F4R2 时须将命令中的目标全部换为 `esp32s3-F4R2-ros`，重新准备对应依赖，不能复用 F4R0 或 F16 的包。

```bash
python scripts/robot-ros/prepare.py --transport udp --groups scalar odometry --control-sdk esp32s3-F4R0-ros --build
```

按输出设置 `FASTBEE_MICRO_ROS_DIR` 和 `FASTBEE_MICRO_ROS_SHA256`，确认当前主机可读取包路径。示例中的控制版目标只写入隔离配置，原始 `platformio.ini` 保持不变。

```powershell
$target = 'esp32s3-F4R0-ros'
$ini = node scripts/robot-ros/control.js $target
if ($LASTEXITCODE) { throw 'control configuration' }
pio run -d . -c $ini -e $target
if ($LASTEXITCODE) { throw 'control application' }
pio run -d . -c $ini -e $target -t buildfs
if ($LASTEXITCODE) { throw 'control filesystem' }
python scripts/robot-ros/control_image.py $target
if ($LASTEXITCODE) { throw 'control receipt' }
```

[镜像验证器](../scripts/robot-ros/control_image.py)检查镜像身份、引导、分区、初始 OTA 数据、应用与 LittleFS，核对应用收据、ELF 和 Web 所需资源。4 MiB 镜像要求应用不超过 3,066,912 B。F4R0 禁用 PSRAM，F4R2 使用 Quad SPI。启动前核对实际容量和分区，失败停止启动。通用 F4 的部分驱动、脚本、设备大屏与日志功能在控制版裁掉，具体以 [控制配置](../scripts/robot-ros/control.js) 和产物能力清单为准。

**资源与输出。** [RobotAgent](../src/robot/RobotAgent.cpp) 要求内部可用堆至少 109 KiB 并通过任务池检查。F4R0 还要求内部最大连续块至少 64 KiB，F4R2 则要求 PSRAM 最大连续块至少 64 KiB。静态占用不能证明客户端能在高负载下取得这些资源。校准、绑定、急停和独立断能条件未满足前不得执行云台、鸣笛、点动与驾驶。镜像仅供离线验收，保持 `UNVERIFIED`、`releaseApproved=false`。资源实测表见[计划 11.2](micro-ros-robot-peripherals-plan-20261231.md)。

### 7.1 R60 整车与扫描裁剪

以下三档共用 `esp32s3-F4R2-ros` 目标，均为独立开发包。依次替换上例的目标名、`--groups` 和生成配置命令。每档单独准备 SDK，重新设置对应的目录和摘要。构建下一档前单独归档本档的完整 `dist/firmware/esp32s3-F4R2-ros`、`.pio/build/esp32s3-F4R2-ros/firmware.elf` 和 SDK 的 `manifest.json`。同名目标的下次构建会覆盖工作目录中的产物。

| controlMode | prepare.py 的 --groups 参数 | 生成配置 | 发布 / 订阅槽 |
| --- | --- | --- | --- |
| compact | `scalar odometry` | `node scripts/robot-ros/control.js $target` | 1 / 0 |
| vehicle-no-scan | `scalar odometry motion sensors` | `node scripts/robot-ros/control.js $target --vehicle-no-scan` | 3 / 4 |
| vehicle | `scalar odometry motion sensors scan` | `node scripts/robot-ros/control.js $target --vehicle` | 4 / 4 |

无扫描档保留 MS200 扇区和本地传感器，裁掉整帧采集和 LaserScan 发布。整车档可同时映射电量、IMU、里程、扫描和底盘、双舵机、鸣笛订阅。必须满足消息类型、频率和带宽预算。订阅需要设备侧受信审核、逐帧许可及现有运动服务授权，只有 Agent 连通或已保存映射不能取得输出许可。未审核的亚博板仍禁止动作。F4R0 只接受 compact。

### 7.2 R69 对比静态成本

固定源代码、分区、PIO 工具链和构建选项，按上述三档的顺序比较。例中每档归档目录包含完整的 `dist` 子目录、`firmware.elf` 和单独保存为 `sdk.json` 的 SDK 清单。在已安装 pyelftools 的环境中执行。

```bash
python scripts/robot-ros/compare_control.py \
  --build compact/dist compact/firmware.elf compact/sdk.json \
  --build no-scan/dist no-scan/firmware.elf no-scan/sdk.json \
  --build vehicle/dist vehicle/firmware.elf vehicle/sdk.json
```

[对比工具](../scripts/robot-ros/compare_control.py)复核应用、合并镜像、Web 能力、ELF 和 SDK 清单，对比 SDK 工具版本，按相邻两档输出后者减前者的字节差。第一段反映整组多映射和受控订阅的成本，第二段反映整帧驱动、发布和传输缓冲的合计成本。静态 DRAM 计 data 与 bss，IRAM 计 vectors 与 text，noinit 单列。若容量受限，先考虑无扫描档，只需单话题时退回 compact。超限档保留失败记录，仅比较有完整证据的两档或三档。切换前先核对所选档支持原配置中的全部映射，不能用静态差值推断运行堆或直接减小安全余量。

### 7.3 R74 亚博四电机候选

[只读模板](../include/robot/RobotBoardYahboom.h)仅编入独立 F4R2 控制工程。默认不登记。离线 BSP 测试通过常驻 `Yahboom::FourMotorCandidate` 和 `Yahboom::candidateTemplate` 生成常驻板档，补入本地审核记录与只读观察回调，再经 `stageRobotBoard`、`registerStartupRobotBoard` 复核。禁止从配置、Web 或模型直接生成受信板档。

预检区分 YB-EET01-V2.0 样照、其他修订、芯片身份、Flash/PSRAM 容量和总线、32 个引脚角色、绑带负载、相机及独占 UART、PCNT、桥驱动和舵机的 LEDC 总量、标定和独立断能反馈。示例引脚只用于冲突核对。门控回读、静止信号、独立截止与现场复位反馈缺任一项均拒绝。全部模拟证据齐备也返回 `AUX_YAHBOOM_N4R2_UNVERIFIED`，不进入驱动安装。错误修订不得改名为通用 S3。测试中的通道数、身份和安全证据不能用于实机。

### 7.4 R84 独立整车串口

在第 7 节同一隔离流程中另建一档。专用 SDK 与独立遥测、UDP 三档均不可互换。

```bash
python scripts/robot-ros/prepare.py --transport serial --groups scalar odometry motion sensors --control-sdk esp32s3-F4R2-ros --build
```

按新包设置目录和摘要，用 `$target = 'esp32s3-F4R2-ros'`、`$ini = node scripts/robot-ros/control.js $target --vehicle-serial` 替换第 7 节示例开头，再执行应用和 buildfs 两步。清单须为 `vehicle-serial` 和 `serial`。该档可作为第 7.2 节的第四份输入，紧接 UDP 无扫描档比较通信成本。

发布 3 槽、订阅 4 槽。保留鉴权 Web 和本地 MS200 扇区，禁整帧扫描、UDP 端点和共享控制台。默认无串口绑定，必须通过现有板档、专用 UART1/2 和租约检查。按全双工 8N1 单向分别计费，每 448 B 载荷计 64 B 开销，允许两倍转义，预留 25% 线路容量。IMU 与里程各 20 Hz、电量 1 Hz 的上行预算为 538,960 bit/s，921600 可通过预算，460800 超限。该估算不证明引脚可用、实际吞吐或时延达标。传输与动作授权分别验证。

### 7.5 R84 BLE 主机模拟

[候选服务](../include/robot/RobotBleCandidate.h)由主机测试显式引用，没有无线栈、真实广播、配对入口或执行器绑定。仅在模拟适配器报告已加密、已认证、身份一致、独占且本地明确许可时接收单帧预览。14 字节依次为版本 1、操作码、小端 32 位代次和连续序号、两个小端有符号 16 位参数。操作 1 是虚拟速度与转速，2 是虚拟双轴角度，3 是最长 100 ms 的鸣笛提示，4 是停止并释放。应答仅表示模拟收帧。

单任务调用，适配器在本地记录接收时刻并持续轮询。帧龄和链路观察均限 50 ms，普通写入间隔至少 50 ms，停止优先。200 ms 无新输入、30 秒会话到期、身份改变、乱序或撤权均清空预览。释放失败保留原代次并拒绝重入，确认清理后只接受更高代次。真机 BLE、原厂手机应用和物理反馈未验证。

### 7.6 R117、R118、R140、R141 整板离线装配与诊断

[FourMotorBench](../include/robot/RobotYahboomBench.h) 仅供 F4R2 整车组合显式构造。常驻工作表和本地适配器提供身份、独立断能、传感器、电池、辅助及 ROS 端口。实例按 M1 左前、M2 左后、M3 右前、M4 右后排列双路 PWM 和编码器，保留 S1、S2 的示例命令范围与有源蜂鸣器标识。端口名称只作对照。桥型、方向、实际限位、控制批准、视频配对与标定数值仍需独立审核。登记必须经过原来的启动检查，完整模拟也返回 `AUX_YAHBOOM_N4R2_UNVERIFIED`，不会初始化驱动或通电。

调用 `inspect(sample, nowMs, internalReserve, contiguousBlock)` 检查实际修订、资源、四路反馈、独立断能回读、供电、IMU、雷达和 Agent。时间均取本次启动的单调时钟。整车与断能样本限 50 ms，感知限 250 ms，Agent 限 1000 ms。两个内存参数按字节传入，不得用外部 RAM 补足。返回位图为零仅表示所给离线观测齐全。`recent(0..7)` 保留最近八次状态变化，恢复也入列，`seenFaults()` 保留累计故障。全部常驻内存，不写 Flash。

`FourWheelDiagnosis::evaluate` 输入直行距离、正向原地转角和四轮各自直行转数、转向转数、目标转速及 10 个等工况采样点。左轮原地转向转数取负。按直行距离除以转数与 π 得轮径，按单轮转向弧长的两倍除以转角得轮距。每轮相对均值偏差超过 5%、间隔超出 5～100 ms、反向、堵转、过饱和、超调超过 15% 或最后三点未进入 ±5% 稳态带时不给整车轮距。报告保留逐轮平均绝对相对误差、超调和进入稳态带时间。门限只用于诊断录制数据，无通电自整定或 PID 参数写入。

### 7.7 R124 配置差异与回退

在含底盘且裁掉屏幕的控制页打开“管理 → 亚博四轮配置对照”。依次检查轮组 ID 与 PCNT 需求、感知绑定、话题和速率。PCNT 比例按本机声明的最大轮数计算，不保证通道空闲。通过预检后显示变化字段，数组显示数量变化，具体绑定和顺序在对应编辑区核对。保存并回读一致后可点“撤销修改”，只把上次底盘和 ROS 配置填回草案，沿用当前版本，再次预检及保存才写入。感知配置沿用独立修订，单独预检和保存。草案有修改、版本不匹配、状态不新鲜或不具备编辑权限时禁止覆盖。离页、断开和重读会丢弃上一次快照。

### 7.8 R138 可选 NimBLE 预览

[RobotBleService](../include/robot/RobotBleService.h) 仅限隔离 F4R2 控制构建显式定义 `FASTBEE_ROBOT_BLE_PREVIEW=1`。禁止与 BLE 配网共用，要求启用安全连接、GATT Server 且关闭调试密钥和调试日志。默认不创建、启动或广播无线栈。提供独占 NimBLE 主机的本地集成方在初始化后、主机运行前调用 `instance().install()`。由同一事件队列在确认连接已加密、认证、密钥 16 字节、无绑定记录及独立许可后调用 `attach(handle, link)`，每 50 ms 内调用一次 `poll()` 并转发订阅、加密变化、断开事件至 `gap(event)`。

| 用途 | UUID |
| --- | --- |
| 服务 | `88472201-d2e3-4b01-ac8c-382292319151` |
| 有响应写入 | `88472202-d2e3-4b01-ac8c-382292319151` |
| 读取与通知 | `88472203-d2e3-4b01-ac8c-382292319151` |

读写均用第 7.5 节的小端 `<BBIIhh`。初读版本 1、动作 0、当前代次、序号 0、参数 0 和 0。订阅立即发送当前状态，首帧序号 1，随后逐帧加一。通知可能先于写响应到达。短鸣结束发送同序号空闲状态。停止帧关闭预览，不发送末帧。退订、加密失效、通知失败或超时均撤销预览。重新接入要求更高代次。任何响应只代表预览状态。

`stopGap()` 请求断连后等待 GAP 回执。关闭前先 `retire()`，失败保留原代次并重试释放。部分安装失败同样需完整回收。只有独占宿主排空回调并销毁无线栈后才能调用 `hostStopped()`。主机模拟使用测试专用 GATT 接口，不能证明真实配对、无线资源归还、手机兼容或物理动作。

<a id="robot-kit"></a>

### 7.9 R145、R146 整车装配与清单

在 F4R2 整车组合中，可由本地 BSP 通过 [FourMotorFactory](../include/robot/RobotYahboomBench.h) 装配一套常驻实例。传入四轮工作表、含受信板卡身份及观察回调的端口表、底盘权限接口和辅助联锁。工厂复制工作表，外部所有回调对象仍须常驻。身份观察只读。缺少修订、总线宽度或审核号，或者观察与声明不一致时拒绝。V1.0 不得借用 V2.0 的端口。

- 离线检查由单一调用方执行。调用 `begin(observers)`，依次获取独立安全、计数器、传感器、电池和 Agent 的只读观察接口。调用 `poll(nowMs, reserve, block)` 读取同一批次。初始化失败连同失败项逆序释放，采样中断或诊断故障即退出。若 `pending()` 为真，保留原对象并显式重试 `close()`，不可改用另一套实例。调用 `diagnostics().recent(0)` 查看最近状态变化。模拟观察实现仅见[专项夹具](../test/unit/cpp/robot_bench_checks.h)。
- 在第 8.2 节所述的 `localRobotBoardProfile()` 中，可由受信实现返回常驻工厂的 `startup()`。只交付一次，只读观察尚未释放时拒绝。原登记器继续复核芯片身份、容量、接线和准入。四轮原版仍为 `AUX_YAHBOOM_N4R2_UNVERIFIED`，不得用离线通过记录代替实际板卡核验。

无屏幕的底盘控制页进入“管理 → 亚博四轮配置对照 → 整车向导”。首行按轮径 mm、轮距 mm、速度上限 m/s 填写，其后每轮一行，依次填写已创建的电机 ID、编码器 ID 和方向符号。两轮按左、右，四轮按左前、左后、右前、右后。例如以下仅示意格式。

```text
60 170 0.2
frontL encFL +
rearL encRL +
frontR encFR -
rearR encRR -
```

“从表单提取”只复制当前底盘清单到空白输入框，可手动复制留存。填入前要求状态新鲜、控制已释放、修订一致且没有未保存草案。检查 ID 唯一性、完整方向、轮数上限及尺寸范围后仅修改表单。先核对实际外设、资源和机械参数，再按第 7.7 节预检、确认、保存、回读。清单不携带 GPIO、板档批准、网络参数或感知配置。离开管理页、断线或重读配置时清空清单。

### 7.10 R167、R169、R170 会话与诊断

[RobotBleSession](../include/robot/RobotBleService.h) 在第 7.8 节相同裁剪下统一管理预览。采用该入口时不要再直接操作底层单例。由独占宿主实现 `Host` 的初始化、启动、关停确认。初始化失败也须能幂等关停。回调内不能阻塞等待自身退出，应在队列排空和宿主实际停止前返回 false，并在外层继续 `stop()`。启动成功后使用本次返回的非零代次转发 `attach`、`gap` 和 `poll`。轮询间隔超过 50 ms、30 秒到期、连接失效或撤权均退出。清理失败禁止新会话，旧代次事件不能影响重启后的同号连接。测试只模拟宿主，无配对、广播及实物动作。

四轮诊断保留原几何和闭环阶跃分析。新增 `FourWheelDiagnosis::suggest` 只接收独立录制的**恒定占空比开环**十点转速响应，首点为静止时刻，目标值为录制时确认的稳态转速。要求等周期、方向一致、占空比幅值 5%～80%、响应收敛且与一阶模型相符。用首个响应间隔估算离散极点，按闭环极点 0.8 计算归一化 PI，再仿真 40 步，拒绝削顶、发散和末端误差超限。输入误差以目标转速幅值归一化，输出为占空比比例，积分系数按秒计。失败清空建议。结果仅用于比较模型，不能直接填入固件 PID，未执行自动通电、参数写入或现场标定。

## 8. R51～R57 整车开发组合

`esp32s3-F16R8` 支持两种显式开发组合。普通固件保持默认关闭。专用组合保留认证、Web、I²C 传感、规则、Modbus 和设备控制，裁去屏幕、LCD 及中文字库。带屏单话题组合仍可用。各档实测见[计划 11.3](micro-ros-robot-peripherals-plan-20261231.md#r51-r57)。

### 8.1 准备构建

`--robot-kit` 只接受尚未定制的基线。先预览，再在隔离工作区持锁选择一种组合。恢复时使用 `--reset` 并复核差异。下面的 `--write` 只调整该环境的本地编译配置。

```sh
node scripts/configure-build-features.js esp32s3-F16R8 --robot-dev --robot-kit udp
node scripts/configure-build-features.js esp32s3-F16R8 --robot-dev --robot-kit udp --write
python scripts/robot-ros/prepare.py --transport udp --groups scalar motion sensors odometry scan --build
```

按第 2、3 节分别把生成目录和清单摘要交给构建入口。串口档把上述命令中的 `udp` 改成 `serial`，并从消息组移除 `scan`。使用通过审核的常驻串口驱动和 [RobotSerialPort](../include/robot/RobotSerialPort.h) 申请 UART1 或 UART2。板级适配负责管脚、日志与控制台隔离，失败时确认停止后才能释放控制器。串口档保留 MS200 本地摘要，整帧扫描只在 UDP 组合提供。

两种 F4 Web 控制包按第 7 节的 `--control-sdk` 分别重建，旧清单不可复用。F4R0 和 F4R2 的 compact 档均只允许一个发布映射，固件移除接收路径。F4R2 的整车 UDP、无整帧扫描 UDP 和串口档分别按 7.1、7.4 节选配，不能混用 SDK。带 Web 控制的固件仍经设备认证控制。第 6 节的独立串口遥测固件没有 Web，不能用于控制。

### 8.2 板档和零代码配置

1. 已核验的板级集成可在框架初始化前调用 [stageRobotBoard](../include/robot/RobotBoard.h)。对象需常驻。外设管理器初始化前封存并核对板档，身份冲突或部分登记失败则阻止启动。未提供板档时保留诊断。原版亚博四电机参考档保持隔离。
2. 机器人页先查板档、轮位和外设占用。模板只供对照，填入草案不会注册板档、打开串口或执行动作。按实际能力分别预检、保存、读回。变更硬件身份需重新审核。Agent 运行中先断开再改绑定。
3. IMU 的 `imu.bias` 同时填写 `ax/ay/az`（m/s²）和 `gx/gy/gz`（rad/s），全部留空可取消补偿。未校准读数不进 ROS。MS200 同时填写从零起算的 `sectorIndex` 和 `tripMm`，用 `robot:lidarNear` 作规则条件。低电池事件为 `robot:batteryLow`。只接受设备本地产生的有效事件，样本过期后不能继续执行旧告警的延迟动作。低压锁存需要按板档现场复位。雷达告警不能替代独立急停。
4. 整车 UDP 完整扫描档最多 4 发 4 收，无整帧扫描 UDP 和串口标准档最多 3 发 4 收。话题采用绝对路径，跨车时显式加命名空间。相同方向的每个来源只能绑定一次。多映射适用于编入 `microRosMotion`、`microRosSensors` 或 `microRosScan` 的 S3 F16R8 和 F4R2 开发组合，主配置上限 3,072 B，其余档为 2,048 B。按下表配置时还需满足速率、带宽、新鲜度及本地许可条件。
5. 在机器人管理页展开亚博模板差异，按需分开填入发布、订阅两组草案。每次只补齐本档支持且未设置的项。来源冲突、命名空间错误或总量超限时不开放相应批量操作。原有映射不改动。可撤销最近一次批量添加，手工改动映射后不再覆盖编辑。重新预检通过后才可保存，并核对版本和完整回读。结果未知时只重读。不会自动修改外设方向、连接 Agent 或授予驾驶权。

| 方向 | 话题示例 | 消息类型 | 来源或目标 | 配置示例或限制 |
| --- | --- | --- | --- | --- |
| 发 | `/imu` | Imu | `imu` | 20 Hz |
| 发 | `/odom_raw` | Odometry | `base` | 20 Hz，需有效轮反馈 |
| 发 | `/scan` | LaserScan | `scan` | UDP 10 Hz |
| 发 | `/battery` | Float32 | `battery` | 1 Hz，电压 V |
| 收 | `/cmd_vel` | Twist | `cmd_vel` | 20 Hz，差速纵向和偏航 |
| 收 | `/servo_s1`、`/servo_s2` | Int32 | `servo_s1`、`servo_s2` | 各不超过 10 Hz，按审核角度范围 |
| 收 | `/beep` | UInt16 | `beep` | 仅短鸣码 1 |

标量还可选择 `uptimeSeconds` 或 `cache.<缓存键>`。后者使用外设执行中的精确缓存键，键长不超过 31 字节。需要已配置、正在采样并携带有效配置代次的数字观测。按原通道单位解释，布尔只接受 0 或 1，整数须在目标类型范围内。配置替换、重复、超龄、错型或无读数时不发布，不另行轮询传感器。

实际配置 LaserScan 才可发布四路，未配置扫描的标准映射最多三发。纯标量整车组合最多两发两收，合计不超过 10 Hz。订阅来源必须等于话题末段。启用 `/scan` 需开启 MS200 的 `fullScan` 并取得有效非空整帧，扇区告警可单独使用。

`/beep` 建议配置 1 Hz，命令值为 1，板档脉宽不超过 250 ms，两次短鸣至少间隔 1,000 ms。两路云台和短鸣共用独占脉冲，必须等待上一次动作结束并确认清理。进入执行层后因资源忙或冷却被拒绝会撤销该次 ROS 驾驶许可。

#### 显式板档装配

仅本地已审核的 BSP 可在编译时声明 `FASTBEE_LOCAL_ROBOT_BSP=1`，并在同一镜像实现 [localRobotBoardProfile](../include/robot/RobotBoard.h)。工厂一次性返回只读常驻板档，汇集已经独立审核的身份、联锁、底盘或单轴、传感器和可选通信实例。初始化顺序为工厂、暂存、身份与资源复核、登记、外设管理器及服务启动。工厂不得再调用启动或暂存入口，不读取 Web 数据，不分配引脚，不通电。工厂与手动暂存互斥，空返回、重复、重入或部分登记失败均中止启动，禁止继续使用部分登记结果。未链接实现会导致构建失败。

常规构建和独立开发档均不默认选择工厂。未指定任何板档时允许只读诊断。容量、MAC、PCB 或外设组合不能单独构成批准，原版亚博候选即使通过所有诊断也保持隔离。主机复验覆盖模拟登记、受管断能和亚博拒绝路径，见 [板档用例](../test/unit/test_robot_board.py) 和 [F4 裁剪用例](../test/unit/test_robot_ros_control.py)。

### 8.3 本地许可和 FastBee-Robot 对接

[RobotRosGateway](../include/robot/RobotRosGateway.h) 可封装板级 `RobotVerifiedLink`。须单独审核连接、全部映射、速度限值、单写者隔离、独立停机和每包认证记录。记录需匹配审核号、连接代次、许可序号、跨通道递增序号、签发单调时刻、话题、类型及原始指令。当前实现要求许可观察小于 50 ms，指令年龄小于 100 ms，单次许可不超过 30 s。裸 Twist 没有签发时刻与发送者证明。新连接不能继承授权，控制消息不能自行申请驾驶权。没有独立可信输入时不安装授权者。禁止从仿真速度、Web 请求或 ROS 发现结果生成许可。

[观测适配器](../scripts/robot-validation/robot_observations.py) 的 `ObservationPort.receive_ros` 接受已授权的外部观察者传入的 Jazzy 原始消息。每个来源、域、车号和连续时钟各建一个对象。绑定三路 16 字节发布者 GID 的小写十六进制值，记录中的 GID 只用于一致性检查。仿真示例使用 `/rb1/imu`、`/rb1/scan`、`/rb1/diff_drive_controller/odom` 和 `gazebo` 时钟。硬件示例使用 `/imu`、`/scan`、`/odom_raw` 和 `unix` 时钟。保留源 frame、符号、米制、协方差和采样时戳，不做安装变换、TF 发布、数据补帧或控制转发。

```sh
python -B test/robot-jazzy-observations.py
python -B scripts/robot-validation/robot_observations.py recording.json --sha256 "$RECORDING_SHA256"
```

首条在已加载 Jazzy 的环境运行，仅序列化和反序列化。第二条使用本地记录的实际 SHA-256 校验有界 JSON。结构见[两类记录样例及反例](../test/unit/test_robot_observations.py)。`scope` 固定身份与发布者，`samples` 中每条保留话题、类型、域、GID、时钟、当前时间、到达单调时间及消息正文。输入异常或时钟回退须结束本次回放。输出的频率与最大间隔供离线诊断，不能用于板卡放行或连续稳定性判定。

<a id="r58-link"></a>

## 9. FastBee-Robot 与板端的隔离联测

FastBee-Robot 的 `fastbee_robot_microros` 负责只读观测，`fastbee_robot_command_link` 提供独立授权通道与 Jazzy 发布器。两个包都不随仿真自动启动。观测包不发布指令，控制包不订阅导航速度、回放、浏览器或 MCP 请求。当前范围限 Linux 隔离网络和临时命名空间，不包含真实电机驱动。

### 9.1 授权与消息怎样对应

1. 受信监督端为一次本地许可固定审核号、连接代次、许可号、板端单调时钟、速度及舵机限位。客户端使用匿名 Unix 套接字对，核实创建进程 PID 和 UID。文件描述符须保持私有。进程身份、发现图和话题名称各自都不能代替独立的设备授权。
2. `Broker.supervise()` 监视请求、断开和空闲退出。每次请求只允许一个在途命令。板端授权记录为网络字节序 `!4sBBHIIIIQQdd`，56 B 头部加 1～63 B 绝对话题。只接受 Twist、S1、S2、短鸣四种操作码。序号在四路间递增，许可最长 30 秒。
3. 板级适配实现 [RobotRosInterlock](../include/robot/RobotRosLink.h) 的实时观察与独立停机。常驻 `RobotRosInbox` 接入 [RobotRosGateway](../include/robot/RobotRosGateway.h)，由可信板档交给 `RobotBoardProfile.ros` 对应的授权接口。只有经认证且独占的外部通道才能调用 `reserveVerified`。拒绝覆盖未消费的记录。没有可信板档就保持未绑定，不得从 Web、配置 JSON、普通 ROS 消息或仿真时间构造硬件许可。
4. 预留成功才返回 RDY1。发布前再次核对端点、套接字和 45 ms 截止。独立订阅者收到标准消息后，网关校验映射、值、时效、代次和序号。断链或失败必须触发独立禁能，旧许可和旧记录不得重新使用。预留成功、已发布、网关受理及实际动作分别取证。
5. 真实板级传输仍需认证、独占、时钟和断能回读。记录没有自带签名，测试中的进程间管道、合成许可和固定时间值都不能作为实车的信任来源。硬件档案不得注册测试替身。

### 9.2 离线复验

在 Ubuntu 24.04 的 Jazzy 环境中，从 FastBee-Robot 根目录运行。设置 `ESP32_ROOT` 指向固件检出，`FASTBEE_TEST_ARDUINOJSON_INCLUDE` 指向已安装的 ArduinoJson 头文件目录。先按各仓要求固定输入并取得共享锁。下列命令不启动完整 Gazebo 世界或访问任何串口。

```bash
set -eo pipefail
source /opt/ros/jazzy/setup.bash
export PYTHONPATH="$PWD/src/fastbee_robot_sim:$PWD/src/fastbee_robot_microros:$PWD/src/fastbee_robot_command_link:${PYTHONPATH:-}"
mkdir -p .runs
export ROBOT_RUN="$(mktemp -d "$PWD/.runs/robot-link.XXXXXXXX")"
bash deploy/isolate.sh bash -ec '
  export TMPDIR=/dev/shm PYTEST_ADDOPTS="--capture=sys -p no:cacheprovider"
  python3 -B -m pytest -q src/fastbee_robot_command_link/test src/fastbee_robot_microros/test
  python3 -B "$ESP32_ROOT/test/robot-jazzy-command-link.py"
  for mode in simulation hardware; do
    file="$ROBOT_RUN/$mode.json"
    python3 -B src/fastbee_robot_microros/test/isolated_probe.py "$mode" "$file"
    sha=$(sha256sum "$file" | cut -d " " -f1)
    python3 -B "$ESP32_ROOT/scripts/robot-validation/robot_observations.py" "$file" --sha256 "$sha"
  done
'
```

[控制探针](../test/robot-jazzy-command-link.py) 通过 [C++ 交互进程](../test/unit/cpp/robot_ros_interactive.cpp) 在同一进程生命周期内预留、消费和撤权，覆盖值不符、跨话题重放、重复发布者及有未消费记录时退出。两类观测均为合成消息，覆盖 IMU、里程计和 360 点扫描。硬件格式使用顺时针负角步，要求里程计坐标系为 `odom` 和 `base_link`。部分 Jazzy 版本只能从发现图取得发布者 GID，观测端验证唯一发布者与持续一致性，不将其视为逐包身份认证。
