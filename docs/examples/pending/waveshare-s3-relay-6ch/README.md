# Waveshare ESP32-S3-Relay-6CH 配置包

[基础配置](base.json) · [可选扩展](extensions.json) · [补测清单](../../testing/board-verification-checklist-20261226.md)

基础版只保留 RS485 总线定义。sensor 只引用停用的只读任务，原始 config/ 中历史 devices 传感器占位保留作比对，预览不带入。六个通道与 RGB 可独立选择。F16R0 旧端口记录不能证明本板硬件身份。原始五份样例已与 Git 15d040df 逐字段比对并补摘要。

以下为历史样例说明，旧批次的部署参数、地址和测试结论仅供追溯。

[返回配置样例索引](../../../README.md)

目标环境为 `esp32s3-F8R0`。GPIO 映射如下：

| 功能 | GPIO |
| --- | --- |
| WS2812 RGB | 38 |
| 继电器 1-6 | 1、2、41、42、45、46 |
| RS485 TX / RX | 17 / 18 |

## 配置内容

- `peripherals.json`：六路继电器、1 颗 RGB 和 RS485 UART（9600-8-N-1）。
- `periph_exec.json`：六路继电器和 RGB 的平台控制规则。
- `protocol.json`：默认关闭 MQTT，并保留一个默认关闭的 Modbus 温湿度轮询模板。
- `device.json`、`network.json`：使用无设备身份、无 STA 凭据的公开默认值。

平台控制示例：

```json
[
  { "id": "relay1", "value": "1" },
  { "id": "rgb", "value": "red" },
  { "id": "relay6", "value": "0" }
]
```

Modbus 模板使用从站 1、FC03、寄存器 0/1 和 0.1 缩放。接入传感器后必须先核对厂家寄存器表，再启用轮询任务。传感器采集使用 `master.tasks`；`master.devices` 只用于继电器、PWM、PID 和电机等控制类子设备。

部署参数为 `-Env esp32s3-F8R0 -BundlePath docs/examples/pending/waveshare-s3-relay-6ch/config`。完整命令和凭据规则见[配置样例索引](../../../README.md#部署与配置保护)。
