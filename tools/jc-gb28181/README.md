# JC7 电脑视频网关

JC1060P470C V3 新版专板固件已支持[直接接入 GB28181](../../docs/jc1060p470c-integration-plan-20261226.md#jc1060p470c-v3-固件直接接入-gb28181)。在大屏 Web 的「扩展应用 → 平台监控」配置 FastBee-Edge 或 FastBee Java 即可，无需本工具。

以下电脑网关方法适用于已支持「本机监控」和「开启共享」的 JC1060P470C V3 大屏。大屏提供经实屏授权的摄像头画面，电脑负责向平台注册、编码和推流，须保持运行。现有[通用相机页面](../../web-src/pages/camera.html)供具备板载国标能力的固件配置 IPC，使用本工具无需在该页面启用国标。

## Windows 启动

在仓库根目录打开 PowerShell，准备带 Tk 的 Python 3.12 和同架构的 MinGW-w64 `g++`。首次安装依赖并编译动态库。

```powershell
py -3.12 -m venv tmp/fastbee-jc-gb28181
$py = (Resolve-Path tmp/fastbee-jc-gb28181/Scripts/python.exe).Path
& $py -m pip install av==16.1.0 psutil==7.1.3
g++ -std=c++17 -O2 -Wall -Wextra -Werror -shared -static -Iinclude tools/jc-gb28181/endpoint.cpp -o tools/jc-gb28181/jc_gb28181.dll -lbcrypt -lws2_32
```

确认编译成功后启动面板。以后可直接执行这一条命令。

```powershell
& ./tmp/fastbee-jc-gb28181/Scripts/python.exe -B tools/jc-gb28181/panel.py
```

## 连接与停止

1. 电脑、大屏的 Wi-Fi 地址、SIP 服务器和媒体服务须在同一可信内网子网。填写实际私有 IPv4，不经代理。大屏需开启开发者模式并支持本机监控。**大屏登录和取帧使用明文 HTTP，信令和视频也未加密。** 只在获得拍摄和传输许可后使用。
2. 在电脑输入大屏登录信息、平台分配的编号和平台密码。展开「高级设置」核对网卡、认证方式和媒体端口。示例编号和端口须按现场修改。「保存设置」会保留地址、编号和连接参数，排除用户名及两种密码。请妥善保管设置文件。
3. 在大屏进入「摄像头监控」，点「监控」再点「开启共享」。在电脑核对接收方，勾选本次同意，点「启动推流」。平台显示设备和通道后发起实时点播。注册期间会向平台发送设备和通道信息，处理点播 ACK 后才向大屏申请画面。「已送出」只表示电脑已发包，请在平台核对是否能播放。
4. **结束时点电脑的「停止推流」，再点大屏「关闭共享」或「停止监控」。** 关闭电脑面板也会请求停止并等待释放。两端各自限时 60 秒，注册有效期不会延长共享。仅停止平台播放会结束本次点播，剩余时间内仍可再次点播。仅关闭实屏共享会拒绝后续取帧，已经发出的数据无法撤回。平台可能在心跳或注册过期后才显示离线。

网关不录制音视频。接收平台的存储和查看权限由平台管理。遇到画面被占用时，请先关闭其他查看窗口，再重新确认共享和接收方。

## FastBee-Edge 参数

以下字段对应相邻仓库 `modules/edge/video/worker.py` 和 `gb.py` 的受管视频模块。平台端须已登记设备，摄像头来源为 `gb28181`。

| 面板字段 | Edge 对应设置 |
| --- | --- |
| SIP 服务器 IPv4、端口、ID | `gb.host`、`gb.port`、`gb.platformId`。服务器 ID 为 20 位数字 |
| SIP 域、认证域、认证方式 | SIP 域填 10 位 `gb.realm`，认证域留空时沿用 SIP 域。选择 MD5（`qop=auth`） |
| 设备 ID、平台密码、本机 IPv4 | 20 位设备 ID 对应 `gb.devices` 的键及摄像头条目的 `device`。登记的对端地址填写**电脑网卡 IPv4**，密码与该设备一致。网卡留空时须能唯一选中 |
| 通道 ID | 对应摄像头条目的 20 位 `channel`，与业务字段 `channelId` 区分。编号须保留前导零 |
| 媒体 IPv4、平台媒体起止端口 | Edge 使用同一主机，媒体地址可留空。范围对应 `gb.mediaPorts`，含首尾，最多 256 个端口。平台 SIP 和媒体端口均须 ≥1024，且不能重叠 |
| 本地 SIP、本地 RTP 端口 | 电脑上两个不同的空闲 UDP 端口。面板初值为 5062、31002，平台 SIP 初值为 5060，平台媒体范围初值为 30000–30199 |

## FastBee Java 平台参数

接收平台选「FastBee Java 平台 · UDP」，平台端使用 UDP 信令和 UDP 实时点播。该模式对应相邻 FastBee 项目 `springboot/fastbee-server/sip-server` 的 SIP 模块。

| 面板字段 | Java 端对应设置 |
| --- | --- |
| SIP 服务器 IPv4、端口、ID | `SipConfig.ip`、`port`、`serverSipid`。须使用电脑能直达的地址和 20 位服务器编号 |
| SIP 域、认证方式、平台密码 | `SipConfig.domain` 为 10 位数字，Realm 留空或填同一值。使用 MD5（无 qop）和平台为该设备配置的非空 SIP 密码 |
| 设备 ID、通道 ID | 对应 `deviceSipId` 和 `channelSipId`，各 20 位。平台应先绑定有效产品与视频通道，同一设备的产品、租户和用户归属需一致 |
| 通道名称 | 目录采用 GB2312，使用可编码的中文、英文和数字 |
| 媒体 IPv4、平台媒体起止端口 | 填 `MediaServer.ip` 和媒体服务实际分配的 RTP 接收端口范围。媒体和 SIP 地址相同时，媒体地址可留空 |

注册后，平台应自动查询设备信息与目录。若已注册却看不到通道，请先查平台的产品和通道绑定。`RegisterReqHandler` 在核实绑定和更新在线状态之前就会回复注册成功。若通道可见却无法播放，请检查平台点播方式、媒体地址、接收端口范围和本次共享授权。

本模式支持普通和高级两种实时点播 SDP，只发送单路 PS 视频。暂不提供 TCP、报警订阅、历史回放、云台控制或音频。电脑停止时会尝试发送一次注销请求，遇到新的认证挑战不等待重试。请在平台另行核对离线状态。

## 工程与验证

[panel.py](panel.py) 管理单次授权。[gateway.py](gateway.py) 从大屏读取 320×180 RGB565LE 画面，取帧间隔至少 0.5 秒，使用 PyAV/libx264 编成独立 H.264 关键帧，无音轨。[endpoint.cpp](endpoint.cpp) 复用[固件国标协议](../../include/camera/gb/Endpoint.h)，按点播协商的地址和端口发 PS/RTP。授权编号改变、网络检查失败或发送错误会停止本次会话，失败帧不重发。

[java_udp.h](java_udp.h) 仅在显式选择 Java 模式时处理注册应答、查询标签、GB2312 编码和 Java 点播报文。网关核对平台、通道、Subject 和 SDP 的目标后，仅协商 PT 96 的 PS/90000。共享协议继续执行 Digest 认证、单路会话和 ACK 校验。Edge 不经过该适配层。

同一 PowerShell 会话可按需运行以下检查。第一项使用模拟输入和隐藏窗口。第二项需要同级 FastBee-Edge 源码，在电脑实际私有 IPv4 上自收发 UDP，不连接大屏，不读取 Edge 部署配置。

```powershell
$py = (Resolve-Path tmp/fastbee-jc-gb28181/Scripts/python.exe).Path
$env:GB_LIBRARY = (Resolve-Path tools/jc-gb28181/jc_gb28181.dll).Path
& $py -B tools/jc-gb28181/test_gateway.py -v
$localIp = Read-Host '本机已启用网卡的私有 IPv4'
& $py -B tools/jc-gb28181/test_edge.py --edge-root ../fastbee-edge --ip $localIp --library $env:GB_LIBRARY
```

同机互通用例调用 Edge 的 `GBPlatform`，用合成图像检查注册、目录、心跳、ACK 前拦截、两次点播共六帧解码、BYE 和端口释放。通过范围限于同机协议互通，实屏摄像头、平台部署和最终播放器需分别验收。

Java 的第一项检查只处理合成报文。第二项需要同级 FastBee 源码、JDK 21 和本机 Maven 缓存中的[指定依赖](test_platform_fixtures.py)。`--job` 每次填写新的目录名，须匹配 `^java[a-z0-9_-]{1,30}$`。可用 `--m2` 指定其他缓存目录。

```powershell
g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude tools/jc-gb28181/test_java_udp.cpp -o tmp/fastbee-jc-gb28181/java_udp.exe -lws2_32
& ./tmp/fastbee-jc-gb28181/java_udp.exe
$jdk = Read-Host 'JDK 21 根目录'
& $py -B tools/jc-gb28181/test_platform.py --platform-root ../fastbee --jdk $jdk --ip $localIp --library $env:GB_LIBRARY --job java1
```

Java 互通用例在本机用真实 SIP 处理器和 JAIN-SIP 检查认证、设备信息、首次目录及心跳后的再次目录查询。普通和高级点播各解码 3 帧，验证 ACK 前和 BYE 后无媒体、两次停止和端口回收。退出时仅核验平台收到了注销请求，本机已关闭发送端。平台是否完成注销需单独确认。

数据库、缓存、媒体服务和设备图像使用测试替身。实际部署的在线状态、ZLMediaKit 入流与播放器显示仍需现场验收。
