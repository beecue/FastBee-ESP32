# 设备扩展的选型与验收

所有选项仅供定制开发，出厂选择均关闭。先按芯片、Flash、PSRAM、板卡引脚和已有外设选择编译范围，再在设备功能配置中启用。配置保存、启动准入、资源分配与实物功能分别核验。现有 30 个基础功能占用 32 位状态中的 30 位，每个构建最多再加两项。蓝牙沿用已有位置。媒体、串口协议、蓝牙三类分开构建，不与摄像、语音、WiFi 感知或 ESP-NOW 混用。

| 档案 | 允许的候选 | 关键约束 |
| --- | --- | --- |
| ESP32-F8R0 | 自定义串口、LoRa 透传 | 无 PSRAM，限制为单实例接收。占用通用 UART |
| ESP32-S3-F8R8 | SD 背景或音频，允许组合 | 彩屏帧放在 PSRAM。DAC 另需三个已核实引脚 |
| ESP32-S3-F16R8 | 媒体组合、Modbus 只读从站加自定义串口、自定义串口加 LoRa 或限时蓝牙 | 按独立用途选择其中一组。Modbus 从站和 LoRa 分开编译 |
| 其余七个常规环境 | 沿用原推荐 | 未为新增功能开放编译选项。尤其 F4 不占用新增驱动和 Web 资源 |
| P4 两个容量与各专板 | 不准入此轮扩展 | 核对真实分区、协处理器与引脚，不按主控容量直接套用 |

## 试用入口

在固件仓执行以下命令只会预览，不写入构建配置。

```powershell
npm run configure:features -- esp32s3-F16R8 --on modbusSlave,uartFrames
npm run configure:features -- esp32-F8R0 --on uartFrames,loraUart
npm run configure:features -- esp32s3-F8R8 --on sdBackground
npm run configure:features -- esp32s3-F16R8 --on ble
```

以上均从各自推荐配置出发。确认档案、接线和测试条件后才用 `--write`，每次换组先预览 `--reset` 的影响。恢复推荐编译不会自动清除已保存在设备上的选择。固件与 Web 必须同源同组，禁止写入正式下载目录。关闭运行开关可阻止新任务，不能收缩 Flash。涉及启动分配的驱动须核对重启提示。停用后仍有未释放资源时先查看原因，不自动重放。

- [SD 背景图和音乐](optional-sd-media.md)使用原有 SD 管理器，覆盖挂载、文件更换、版本和停播，首版为定长 RGB565 背景及受限 PCM WAV。未提供 MP3 解码或任意网页上传。
- [Modbus RTU 从站](optional-modbus-slave.md)供 PLC 使用 01、02、03、04 读取缓存值及质量。没有自动开放线圈、寄存器写控制或 GPIO 映射。
- [自定义串口与 LoRa](optional-uart-lora.md)按有界帧接收，LoRa 限外部已配置透传模块和 T1 温度协议。原生射频驱动、LoRaWAN 入网、任意下发、开放脚本和标准 PLC 输出均不在当前候选中。
- [蓝牙配网](optional-ble-provisioning.md)由管理员从受保护的本地热点手动开启，WiFi 试连成功后再保存。不会代替产品注册和平台绑定。

## 保存和重启

蓝牙配网、自定义串口帧、LoRa 及只读从站只在启动时取得本次运行许可。功能配置中停用自身或依赖功能后，立即撤销新操作的准入，已有资源由相应任务收尾。即使在下一次轮询前又保存为启用，或者恢复旧配置快照，也要重启才能再次准入。功能页此时应显示“重启后启用”，状态接口应同时返回 `userEnabled=true`、`active=false`、`pendingRestart=true` 和 `admissionState=restart_required`。开机时的选择仍可从 `bootEnabled` 查询。临时内存降级仍按各驱动原有条件恢复。

这些定制镜像共用一个 32 位原子字段记录本次启动许可。默认构建和 SD 媒体构建均不引入此字段。主机用例 `test/unit/test_feature_boot_snapshot.py` 覆盖连续保存、依赖停用、写入失败、重载和重启。现场还需分别核对广播停止、接收任务退出及串口占用。

## 性能验收

启动时各项最低内部空闲 RAM 为自定义串口 36 KiB、LoRa 40 KiB、Modbus 从站 40 KiB、两项媒体各 52 KiB、蓝牙 104 KiB。它们是拒绝启动的门槛，不能按数值相加推导实际 RAM 占用。功能页体积值为估算。尚需对原推荐、开启、运行中、停用和恢复推荐五种状态核对实测数据。分别记录应用槽和 LittleFS 余量、Web 压缩体积、内部 RAM 低水位、最大块、DMA、任务栈、PSRAM、队列和失败次数。每组都需验证串口占用、断流、卡拔出、内存不足、配置回滚及重启，组合峰值超限时保持原运行态。尚未取得实机和长期结果前不作为通用推荐。
