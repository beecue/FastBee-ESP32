# 外设驱动覆盖与验证矩阵

由 scripts/driver-inventory.js 渲染已登记数据，--write 生成新矩阵，--check 只读校验。[完整字段](inventory.json) · [验证收据](inventory-evidence.json) · [审查注释](../../scripts/driver-inventory-catalog.js) · [逐项验收卡](acceptance.md) · [实物验证手册](hil.md)

## 已登记版本与待复验范围

下表的等级和 PASS 仅针对[登记收据](inventory-evidence.json)绑定的输入。2026-12-26 23:33 的[第六轮离线复验](../peripheral-driver-reliability-plan-20261224.md#第六轮离线复验)发现 7 组摘要变化，当时 57 项均待统一复验。未沿用旧等级判定新输入。

按[第七轮收据复验](../peripheral-driver-reliability-plan-20261224.md#第七轮收据复验)准备 2 组主机、3 组应用及 2 组 P4 的新证据。使用 node scripts/driver-inventory.js --recheck-plan 导出每个驱动对应的收据、所需主机方法、待绑定文件与快照。仅生成计划不执行测试。

每行的台架链接打开该驱动的故障、隔离和恢复判据。许可按最高目标 L5 列出，实际权限须按场次另行确认。L3、L4、L5 依次核实实物、业务和长稳，空表、离线演示与脚本预检均不提升等级。

## 统计口径

PeripheralType 共 44 个枚举槽，isPeripheralTypeImplemented 有 36 个条件分支（含逻辑 DEVICE_EVENT 和受档案限制的 CAMERA）。其余槽位为 UNCONFIGURED、CAN、USB、GPIO_TOUCH、JTAG、SWD、ETHERNET、RESERVED_46。ETHERNET 槽不等于网络服务 W5500。未配置和保留槽无业务语义。

分母为 57 个外接驱动、可独立选择的型号或接口实现。上下拉、触发沿、ADC/PWM 同实现别名合并。SHT30/SHT31 各自注册，LCD 别名按控制器拆分。I²C 工厂 8 个注册名，默认容量 12。另有 8 个内建传感器枚举。平台服务、逻辑设备、协议子设备、板卡探针及同一驱动的不同接线不重复计数。

|证据维度|驱动数 / 57|口径|
|---|---:|---|
|源码关联|57|关联到可读的测试入口，含间接场景，不代表分支或行覆盖|
|目标芯片编译|57|能在指定目标最终 ELF 中定位驱动，含下列两种范围，按驱动去重|
|应用镜像|55|指定环境的 ELF 与应用镜像匹配，且能定位驱动|
|P4 离线探针|2|临时应用或组件 ELF，仅限已链接的实现，最高 L2，不计入镜像|
|正常功能|57|有正常及协议断言|
|异常场景|57|故障、边界或争用断言|
|模拟闭环|57|同一范围的正常、异常均有凭证|
|实物|0|身份、初始化、实际反馈|
|业务|0|Web、API、配置、规则、通信、恢复|
|长稳|0|足时连续、资源达标、业务与恢复|

|级别|数量|占比|进入条件（逐级累计）|
|---|---:|---:|---|
|L0|0|0.0%|源码与注册入口|
|L1|0|0.0%|指定目标链接|
|L2|57|100.0%|主机模拟闭环|
|L3|0|0.0%|实物反馈|
|L4|0|0.0%|业务链路|
|L5|0|0.0%|长期稳定|

主机结果可与相同版本的目标构建合并，不跨板卡或配置拼接实测。级别取单一范围最高值，逐范围见 JSON verification.results。缺证据显示 —，代表 NOT_RUN 或未收录，不能据此判失败。临时日志按收据的 LF 规范化 SHA-256 核对。输入不匹配时拒绝使用旧收据。人工复核命令、输入和结论后才登记，禁止手填级别。

新增驱动在审查注释中关联实际实现和测试，在 scripts/driver-inventory-host.js 登记通过所需方法。执行带 -v 的 unittest 后，使用 node scripts/driver-inventory-host.js 日志 状态文件 状态键 日期 "测试命令" 输入快照.json 输出待复核收据。状态文件须有唯一的 键=0，快照为执行前的仓库相对路径到原始 SHA-256 的映射。人工复核后录入 inventory-evidence.json，再生成和校验矩阵。基线 inventory-baseline.json 独立维护，--write 不会覆盖已有准入范围。

## 芯片与编译候选

|系列|常规候选|通用镜像已链接|专用板已链接|合计去重|
|---|---:|---:|---:|---:|
|esp32|44|44|0|44|
|esp32c3|42|0|0|0|
|esp32c6|43|0|0|0|
|esp32s3|51|51|3|54|
|esp32p4|待板级准入|—|—|—|

十个常规环境按 platformio.ini 的显式宏解算。候选还需板级资源、用户启用、预算、实例配置及初始化准入。RF 以学习能力计，普通发送另走 PeripheralManagerRf.cpp。常规环境中的 PCA9557、FT6336U、ES8311 仅列 OSPTek 4 Pro 专用组合。XPT2046 仅限非 OSPTek 的 S3。JC1060 的 JD9165、GT911 和直连功放 ES8311 限于 P4 离线探针。P4 相机为实验路径，需专用构建、已核实的固定槽和绑定。微雪 7B/7B-C、OV5647、MIPI DSI 不从 GC2145 或 RGB 推导。

## 实际应用链接证据

|目标|板级范围|已链接|其中通过源码行定位|范围内未定位|可复核证据|
|---|---|---:|---|---|---|
|esp32-F8R8|generic|44|ONE_WIRE、ULTRASONIC、CURRENT、VOLTAGE、CURRENT_LOOP|无|[6b4d41ca75a7](links/esp32-F8R8-generic.json)|
|esp32s3-F16R8|generic|51|ONE_WIRE、ST7789、ILI9341、ST7796、RGB800、ULTRASONIC、CURRENT、VOLTAGE、CURRENT_LOOP|无|[4150d6cded2c](links/esp32s3-F16R8-generic.json)|
|esp32s3-F16R8|osptek-touch-lcd-4-pro|3|无|无|[dcf5d46a3307](links/esp32s3-F16R8-osptek-touch-lcd-4-pro.json)|

各行范围有重叠。专用板只核算专用驱动。通用镜像不能证明专用板可用。仍缺少匹配应用镜像的驱动为 JD9165、GC2145。

ELF 与应用头中的芯片、入口和完整 ELF 摘要交叉核验。仅采信最终代码段的非空函数，内联时同时要求特定源语句的 DWARF 地址处在对应调用函数范围内。符号、源码行、地址及 SHA-256 见表中清单。检查流程和 P4 限制见[专项记录](../peripheral-driver-reliability-plan-20261224.md)。

## P4 离线编译与链接

|驱动|板级范围|可复核证据|对照与限制|
|---|---|---|---|
|JD9165|esp32p4-F16R32 / jc1060p470c-i-w-y-v3|[临时应用 ELF · 2157e8b7f1a4](links/p4-JD9165.json)，应用 198 单元|显示相对关闭显示的加载段差值 577998 B，叠加音频差值 242720 B。修订号 301 为构建假设|
|GC2145|esp32p4-F16R32 / hiwonder-p4c5-cam|[组件 ELF · baebeb05eff5](links/p4-GC2145.json)，应用 198 单元|按修订号 103、40 MHz 构建。组件相对移除强制引用的加载段差值 338586 B，对照保留 SDK 探测。相机开启仅做 199 单元语法检查，使用模拟预算，应用对象 0。独立模型 ELF 41be75f3958f，推理 NOT_RUN|

JD9165 对应 P4+C6，GC2145 对应 P4+C5，两份档案均为 UNVERIFIED。GC2145 组件未由应用启动。仅语法检查、SDK 探测函数、目标文件或静态库均不授予 L1。加载段差值按 ELF 各 PT_LOAD 的 p_filesz 求和后相减，包含相关依赖，不能作为独立驱动 Flash、运行堆或任务栈测量值。实物、发布及长稳待验证。

下表镜像列只列已核对的应用镜像，候选系列不表示每个系列均已编译。

## 支持与可靠性

|驱动|名称|类型号|接口|候选系列或受限档案|镜像|模拟|实物|业务|长稳|风险|登记级别|台架与许可|
|---|---|---|---|---|---|---|---|---|---|---|---|---|
|[UART](../../src/core/PeripheralManagerUART.cpp)|串口|1|UART|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[总线与存储](acceptance.md#uart) B/C/D/E|
|[I2C](../../src/core/I2CBusManager.cpp)|主机总线|2|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[总线与存储](acceptance.md#i2c) B/C/D/E|
|[SPI](../../src/core/PeripheralManagerSPI.cpp)|同步串行总线|3|SPI|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[总线与存储](acceptance.md#spi) B/C/D/E|
|[GPIO_IN](../../src/core/PeripheralManagerGpio.cpp)|数字输入与上下拉|11/13/14|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|低|L2|[基础输入输出](acceptance.md#gpio_in) B/C/E|
|[GPIO_OUT](../../src/core/PeripheralManagerGpio.cpp)|数字输出|12|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[基础输入输出](acceptance.md#gpio_out) B/C/D/E|
|[GPIO_IRQ](../../src/core/PeripheralManager.cpp)|边沿中断|18/19/20|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[基础输入输出](acceptance.md#gpio_irq) B/C/E|
|[ADC](../../src/core/PeripheralManagerAnalog.cpp)|模数转换|26/15|ADC|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[基础输入输出](acceptance.md#adc) B/C/E|
|[DAC](../../src/core/PeripheralManagerGpio.cpp)|数模转换|27|DAC|esp32|[esp32-F8R8](links/esp32-F8R8-generic.json)|PASS|—|—|—|高|L2|[基础输入输出](acceptance.md#dac) B/C/D/E|
|[PWM](../../src/core/PeripheralManagerPwm.cpp)|LEDC 波形输出|17/16|PWM|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[基础输入输出](acceptance.md#pwm) B/C/D/E|
|[SD](../../src/peripherals/SDCardManager.cpp)|microSD（类型名 SDIO，实际 SDSPI）|37|SPI|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[总线与存储](acceptance.md#sd) B/C/D/E|
|[SERVO](../../src/core/PeripheralManagerServoControl.cpp)|PWM 舵机|41|PWM|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[运动与事件](acceptance.md#servo) B/C/D/E|
|[STEPPER](../../src/core/PeripheralManagerStepper.cpp)|步进电机|42|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[运动与事件](acceptance.md#stepper) B/C/D/E|
|[ENCODER](../../src/core/PeripheralManagerEncoder.cpp)|旋转编码器|43|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[运动与事件](acceptance.md#encoder) B/C/E|
|[ONE_WIRE](../../src/core/PeripheralManager.cpp)|单总线引脚准备|44|1-Wire|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[单线与时钟](acceptance.md#one_wire) B/C/E|
|[RF](../../src/peripherals/drivers/RFLearnDriver.cpp)|射频 OOK 学习与收发|48|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[遥控与识别](acceptance.md#rf) B/C/D/E|
|[RADAR](../../src/core/PeripheralManagerRadar.cpp)|雷达存在感应|49|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|低|L2|[运动与事件](acceptance.md#radar) B/C/E|
|[NEOPIXEL](../../include/peripherals/NeoPixelTransport.h)|可寻址灯带|45|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[灯光与字符显示](acceptance.md#neopixel) B/C/D/E|
|[TM1637](../../src/peripherals/SevenSegmentDriver.cpp)|四位数码管|47|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[灯光与字符显示](acceptance.md#tm1637) B/C/D/E|
|[DS1302](../../src/peripherals/drivers/DS1302Driver.cpp)|实时时钟|50|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[单线与时钟](acceptance.md#ds1302) B/C/D/E|
|[LCD1602](../../src/peripherals/drivers/LCD1602Driver.cpp)|字符屏（含 20×4 映射）|52|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[灯光与字符显示](acceptance.md#lcd1602) B/C/D/E|
|[IR](../../src/peripherals/drivers/IRRemoteDriver.cpp)|红外接收|53|GPIO|esp32 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[遥控与识别](acceptance.md#ir) B/C/E|
|[MFRC522](../../src/peripherals/drivers/RFIDDriver.cpp)|射频卡读取|54|SPI|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[遥控与识别](acceptance.md#mfrc522) B/C/D/E|
|[PCF8574](../../src/peripherals/IoExpanderProvider.cpp)|数字 IO 扩展|55|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[扩展端口](acceptance.md#pcf8574) B/C/D/E|
|[MCP23017](../../src/peripherals/MCP23017Provider.cpp)|数字 IO 扩展|55|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[扩展端口](acceptance.md#mcp23017) B/C/D/E|
|[PCA9557](../../src/peripherals/OsptekPca9557.cpp)|数字 IO 扩展|55|I2C|S3 OSPTek 专用|[OSPTek](links/esp32s3-F16R8-osptek-touch-lcd-4-pro.json)|PASS|—|—|—|高|L2|[扩展端口](acceptance.md#pca9557) B/C/D/E|
|[PCA9685](../../include/peripherals/PCA9685Provider.h)|多通道 PWM|57|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[扩展端口](acceptance.md#pca9685) B/C/D/E|
|[MODBUS_RTU](../../src/protocols/ModbusHandler.cpp)|Modbus RTU 主站|51|UART/RS485|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[总线与存储](acceptance.md#modbus_rtu) B/C/D/E|
|[SSD1306](../../src/peripherals/LCDManager.cpp)|单色 OLED|36|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[灯光与字符显示](acceptance.md#ssd1306) B/C/D/E|
|[SH1106](../../src/peripherals/LCDManager.cpp)|单色 OLED|36|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[灯光与字符显示](acceptance.md#sh1106) B/C/D/E|
|[ST7789](../../src/screen/SpiTftDisplayBackend.cpp)|SPI 彩屏|56|SPI|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[彩屏](acceptance.md#st7789) B/C/D/E|
|[ILI9341](../../src/screen/SpiTftDisplayBackend.cpp)|SPI 彩屏|56|SPI|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[彩屏](acceptance.md#ili9341) B/C/D/E|
|[ST7796](../../src/screen/SpiTftDisplayBackend.cpp)|ST7796S SPI 彩屏 320×480|56|SPI|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[彩屏](acceptance.md#st7796) B/C/D/E|
|[RGB](../../src/screen/RgbDisplayBackend.cpp)|并行彩屏 480×480（含 ST7701S 初始化）|56|RGB|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[彩屏](acceptance.md#rgb) B/C/D/E|
|[RGB800](../../src/screen/RgbDisplayBackend.cpp)|直连 DE 彩屏 800×480|56|RGB|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|高|L2|[彩屏](acceptance.md#rgb800) B/C/D/E|
|[JD9165](../../src/screen/JcDisplayBackend.cpp)|JC1060P470C 新面板候选|56|MIPI DSI|P4 JC 离线探针|—|PASS|—|—|—|高|L2|[彩屏](acceptance.md#jd9165) B/C/D/E|
|[FT6336](../../src/screen/Ft6336TouchBackend.cpp)|FT6336U 电容触摸|56|I2C|S3 OSPTek 专用|[OSPTek](links/esp32s3-F16R8-osptek-touch-lcd-4-pro.json)|PASS|—|—|—|中|L2|[触摸](acceptance.md#ft6336) B/C/D/E|
|[GT911](../../src/screen/Gt911TouchBackend.cpp)|电容触摸|56|I2C|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[触摸](acceptance.md#gt911) B/C/D/E|
|[CST816D](../../src/screen/Cst816dTouchBackend.cpp)|SPI 彩屏配套单点触摸|56|I2C|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[触摸](acceptance.md#cst816d) B/C/D/E|
|[XPT2046](../../src/screen/Xpt2046TouchBackend.cpp)|电阻触摸|56|SPI|esp32s3|[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[触摸](acceptance.md#xpt2046) B/C/D/E|
|[ES8311](../../src/peripherals/AudioEs8311.cpp)|板载音频编解码|板载|I2S/I2C|S3 OSPTek 专用|[OSPTek](links/esp32s3-F16R8-osptek-touch-lcd-4-pro.json)|PASS|—|—|—|高|L2|[音视频](acceptance.md#es8311) B/C/D/E|
|[GC2145](../../include/peripherals/drivers/P4CameraDriver.h)|幻尔 P4+C5 摄像头|39|MIPI CSI|P4 幻尔实验|—|PASS|—|—|—|高|L2|[音视频](acceptance.md#gc2145) B/C/D/E|
|[DHT11](../../src/peripherals/SensorDriver.cpp)|温湿度|38|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[温度与距离](acceptance.md#dht11) B/C/E|
|[DHT22](../../src/peripherals/SensorDriver.cpp)|温湿度|38|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[温度与距离](acceptance.md#dht22) B/C/E|
|[DS18B20](../../src/peripherals/SensorDriver.cpp)|数字温度|38|1-Wire|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[温度与距离](acceptance.md#ds18b20) B/C/E|
|[ULTRASONIC](../../src/peripherals/SensorDriver.cpp)|超声波测距|38|GPIO|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[温度与距离](acceptance.md#ultrasonic) B/C/D/E|
|[CURRENT](../../src/peripherals/SensorDriver.cpp)|模拟电流|38|ADC|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[模拟测量](acceptance.md#current) B/C/E|
|[VOLTAGE](../../src/peripherals/SensorDriver.cpp)|分压采样|38|ADC|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[模拟测量](acceptance.md#voltage) B/C/E|
|[NTC](../../src/peripherals/SensorDriver.cpp)|热敏电阻|38|ADC|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[模拟测量](acceptance.md#ntc) B/C/E|
|[CURRENT_LOOP](../../src/peripherals/SensorDriver.cpp)|电流环|38|ADC|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[模拟测量](acceptance.md#current_loop) B/C/E|
|[SHT30](../../src/peripherals/drivers/SHT31Driver.cpp)|温湿度|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#sht30) B/C/E|
|[SHT31](../../src/peripherals/drivers/SHT31Driver.cpp)|温湿度|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#sht31) B/C/E|
|[MPU6050](../../src/peripherals/drivers/MPU6050Driver.cpp)|惯性测量|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#mpu6050) B/C/E|
|[INA226](../../src/peripherals/drivers/INA226Driver.cpp)|电流功率|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#ina226) B/C/E|
|[BMP280](../../src/peripherals/drivers/BMP280Driver.cpp)|气压温度|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#bmp280) B/C/E|
|[BH1750](../../src/peripherals/drivers/BH1750Driver.cpp)|光照度|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#bh1750) B/C/E|
|[AHT20](../../src/peripherals/drivers/AHT20Driver.cpp)|温湿度|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#aht20) B/C/E|
|[ADS1115](../../src/peripherals/drivers/ADS1115Driver.cpp)|外置 ADC|38|I2C|esp32 / esp32c3 / esp32c6 / esp32s3|[esp32-F8R8](links/esp32-F8R8-generic.json)<br>[esp32s3-F16R8](links/esp32s3-F16R8-generic.json)|PASS|—|—|—|中|L2|[I2C 传感](acceptance.md#ads1115) B/C/E|

## 接口与测试入口

宏省略 FASTBEE_ENABLE_ 前缀。— 表示无独立开关或不适用，采样间隔仅取生产元数据最小值，不代表推荐轮询周期。地址是固件约束，不能据此识别实物。

|驱动与测试|宏|运行时功能|默认地址 / 可用地址|最短 ms|通道与单位|资源|
|---|---|---|---|---:|---|---|
|[UART](../../test/unit/test_uart_port_lifecycle.py)|—|—|—|待核|帧/字节|RX/TX、端口、缓冲区|
|[I2C](../../test/unit/test_i2c_bus_manager.py)|—|—|—|待核|事务|SDA/SCL、频率、地址租约|
|[SPI](../../test/unit/test_generic_spi_lifecycle.py)|—|—|—|待核|事务|SCK/MOSI/MISO、片选、租约|
|[GPIO_IN](../../test/unit/test_digital_input_latency.py)|—|—|—|待核|电平|输入与拉阻|
|[GPIO_OUT](../../test/unit/test_managed_pin_io.py)|—|—|—|待核|电平|输出脚、安全初值|
|[GPIO_IRQ](../../test/unit/test_peripheral_interrupt_budget.py)|—|—|—|待核|边沿/次|ISR、去抖|
|[ADC](../../test/unit/test_checked_adc.py)|—|—|—|待核|原码/电压|ADC 通道、衰减、校准|
|[DAC](../../test/unit/test_dac_action.py)|—|—|—|待核|输出码|原生 DAC 引脚|
|[PWM](../../test/unit/test_ledc_resource_lifecycle.py)|—|—|—|待核|频率 Hz、占空比|LEDC 通道及共享定时器|
|[SD](../../test/unit/test_sd_spi_lifecycle.py)|—|—|—|待核|容量/字节|总线、CS、挂载、句柄|
|[SERVO](../../test/unit/test_motion_ordinary.py)|—|—|—|待核|角度 °、脉宽 µs|LEDC、行程、独立电源|
|[STEPPER](../../test/unit/test_stepper_managed_lifecycle.py)|—|—|—|待核|步数|脉冲脚、方向、调度|
|[ENCODER](../../test/unit/test_encoder_checked_lifecycle.py)|—|—|—|待核|计数|A/B 相、计数资源|
|[ONE_WIRE](../../test/unit/test_one_wire_pin.py)|—|—|—|待核|初始化仅配置引脚，采集见 DS18B20|数据线、外部上拉|
|[RF](../../test/unit/test_rf_receiver_lifecycle.py)|RF_LEARN|rfLearn|—|待核|码字|收发脚、脉冲缓冲|
|[RADAR](../../test/unit/test_radar_input_lifecycle.py)|—|—|—|待核|存在状态|输入脚、去抖|
|[NEOPIXEL](../../test/unit/test_neopixel_transport.py)|NEOPIXEL|neopixel|—|待核|RGB|时序、像素缓存、供电|
|[TM1637](../../test/unit/test_display_ordinary.py)|SEVEN_SEGMENT|sevenSegment|—|待核|段码|CLK/DIO|
|[DS1302](../../test/unit/test_ds1302_datetime.py)|DS1302|ds1302|—|待核|日期、时间|CE/IO/SCLK|
|[LCD1602](../../test/unit/test_lcd1602_driver.py)|LCD1602|lcd1602|须显式指定 / 0x20…0x27/0x38…0x3F|待核|字符|PCF 转接、地址|
|[IR](../../test/unit/test_ir_receiver_lifecycle.py)|IR_REMOTE|irRemote|—|待核|码字|接收脚、解码缓冲|
|[MFRC522](../../test/unit/test_rfid_spi_lifecycle.py)|RFID|rfid|—|待核|UID|CS/RST、共享总线|
|[PCF8574](../../test/unit/test_io_expander.py)|IO_EXPANDER|ioExpander|待验证 / 0x20…0x27|待核|端口位|地址、引脚掩码、初始化电平|
|[MCP23017](../../test/unit/test_mcp23017_provider.py)|IO_EXPANDER|ioExpander|待验证 / 0x20…0x27|待核|端口位|地址、引脚掩码、初始化电平|
|[PCA9557](../../test/unit/test_osptek_io_provider.py)|IO_EXPANDER|ioExpander|0x19|待核|端口位|地址、引脚掩码、初始化电平|
|[PCA9685](../../test/unit/test_pca9685_session.py)|IO_EXPANDER|ioExpander|待验证 / 0x40…0x77，排除 0x70|待核|16 路 PWM|地址、OE、共享频率|
|[MODBUS_RTU](../../test/unit/test_modbus_register_mapping.py)|MODBUS|modbus|—|待核|寄存器、线圈|串口、站号、方向与超时|
|[SSD1306](../../test/unit/test_oled_i2c_ownership.py)|LCD|lcd|0x3C|待核|像素|单例、地址、帧缓存|
|[SH1106](../../test/unit/test_oled_i2c_ownership.py)|LCD|lcd|0x3C|待核|像素|单例、地址、帧缓存|
|[ST7789](../../test/unit/test_tft_spi_lifecycle.py)|SCREEN_UI|screenPanel|—|待核|RGB565|片选、背光、条带缓冲|
|[ILI9341](../../test/unit/test_tft_spi_lifecycle.py)|SCREEN_UI|screenPanel|—|待核|RGB565|片选、背光、条带缓冲|
|[ST7796](../../test/unit/test_spi_touch_extensions.py)|SCREEN_UI + ST7796|screenPanel|—|待核|RGB565 / BGR 面板|模式 0、1–12 MHz、片选、背光、条带|
|[RGB](../../test/unit/test_rgb_display_backend.py)|SCREEN_UI|screenPanel|—|待核|RGB565|像素时钟、PSRAM、DMA、背光|
|[RGB800](../../test/unit/test_rgb800_backend.py)|SCREEN_UI + RGB_800X480|screenPanel|—|待核|RGB565|20 路信号、18 MHz、PSRAM 单帧 768000 B、DMA、无扩展芯片|
|[JD9165](../../test/unit/test_jc_display.py)|SCREEN_UI|screenPanel|—|待核|RGB565|LDO3、双通道、DMA PSRAM、复位、LEDC|
|[FT6336](../../test/unit/test_osptek_panel.py)|SCREEN_UI|screenPanel|0x38|待核|坐标 px|地址、复位、面板方向|
|[GT911](../../test/unit/test_gt911_backend.py)|SCREEN_UI|screenPanel|待验证 / 0x5D/0x14|待核|坐标 px|地址、INT、复位|
|[CST816D](../../test/unit/test_spi_touch_extensions.py)|SCREEN_UI + CST816D|screenPanel|0x15|待核|坐标 px|地址、芯片 ID、复位、休眠、失联取消|
|[XPT2046](../../test/unit/test_xpt2046_backend.py)|SCREEN_UI|screenPanel|—|待核|坐标 px|片选、校准、共享总线|
|[ES8311](../../test/unit/test_osptek_audio.py)|AUDIO|audio|0x18|待核|PCM 16 kHz|DMA、PA、PCA9557、采录授权|
|[GC2145](../../test/unit/test_camera.py)|CAMERA|camera|—|待核|视频帧、可选检测事件|固定槽、V4L2、帧缓存、编码器|
|[DHT11](../../test/unit/test_dht_waveform.py)|SENSOR_DRIVER|—|—|待核|温度 °C、湿度 %|数据线、上拉、时序|
|[DHT22](../../test/unit/test_dht_waveform.py)|SENSOR_DRIVER|—|—|待核|温度 °C、湿度 %|数据线、上拉、时序|
|[DS18B20](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER + DS18B20|ds18b20|—|待核|温度 °C|数据线、上拉、时序|
|[ULTRASONIC](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER|—|—|待核|距离 cm|TRIG/ECHO、回波电平|
|[CURRENT](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER|—|—|待核|电流 A|衰减、校准、分压或分流|
|[VOLTAGE](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER|—|—|待核|电压 V|衰减、校准、分压或分流|
|[NTC](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER|—|—|待核|温度 °C|衰减、校准、分压或分流|
|[CURRENT_LOOP](../../test/unit/test_legacy_sensor_quality.py)|SENSOR_DRIVER|—|—|待核|电流 mA、量程映射|衰减、校准、分压或分流|
|[SHT30](../../test/unit/test_driver_reliability.py)|SENSOR_DRIVER|i2cSensors|0x44 / 0x44/0x45|500|temperature °C、humidity %|总线租约、地址与转换间隔|
|[SHT31](../../test/unit/test_driver_reliability.py)|SENSOR_DRIVER|i2cSensors|0x44 / 0x44/0x45|500|temperature °C、humidity %|总线租约、地址与转换间隔|
|[MPU6050](../../test/unit/test_sensor_backend.py)|I2C_SENSORS|i2cSensors|0x68 / 0x68…0x69|100|accelX m/s²、accelY m/s²、accelZ m/s²、gyroX rad/s、gyroY rad/s、gyroZ rad/s、temperature °C|总线租约、地址与转换间隔|
|[INA226](../../test/unit/test_sensor_backend.py)|I2C_SENSORS|i2cSensors|0x40 / 0x40…0x4f|100|voltage V、current A、power W|总线租约、地址与转换间隔|
|[BMP280](../../test/unit/test_sensor_backend.py)|I2C_SENSORS|i2cSensors|0x76 / 0x76…0x77|500|temperature °C、pressure hPa、altitude m|总线租约、地址与转换间隔|
|[BH1750](../../test/unit/test_driver_reliability.py)|SENSOR_DRIVER|i2cSensors|0x23 / 0x23/0x5c|500|illuminance lx|总线租约、地址与转换间隔|
|[AHT20](../../test/unit/test_driver_reliability.py)|SENSOR_DRIVER|i2cSensors|0x38|1000|temperature °C、humidity %|总线租约、地址与转换间隔|
|[ADS1115](../../test/unit/test_ads1115_driver.py)|I2C_SENSORS|i2cSensors|0x48 / 0x48…0x4b|100|voltage V、rawCode count、voltage_mux0 V、voltage_mux1 V、voltage_mux2 V、voltage_mux3 V、voltage_mux4 V、voltage_mux5 V、voltage_mux6 V、voltage_mux7 V|总线租约、地址与转换间隔|

## 风险与缺口

风险反映误输出、失效或资源影响，不是已发现缺陷的数量。高风险范围为 GPIO_OUT、DAC、PWM、SD、SERVO、STEPPER、RF、NEOPIXEL、PCF8574、MCP23017、PCA9557、PCA9685、MODBUS_RTU、RGB、RGB800、JD9165、ES8311、GC2145。库存依采购表核对，不把缺少实测等同于缺货。无独立文档引用 0 项，未收录逐驱动数据手册核验 57 项。详情见 JSON 的 gaps。逐驱动静态 RAM、动态 RAM、Flash 和推荐周期缺少隔离测量时为 null。

I²C 驱动的通道与地址来自 [元数据](../../include/core/SensorDriverMetadata.h)。已核对 [API](../../src/network/handlers/PeripheralCatalogRoutes.cpp) 与 [Web](../../web-src/modules/runtime/peripherals.js) 的 driverDescriptors 路径。完整 MQTT、规则、屏幕、MCP 业务准入需单独执行，不能由字段存在推定。未取得实物证据的组合不进入默认推荐。

documentation 字段以 FastBee-doc 为根，仅记录相关页面。缺少对应 v2 页面索引的型号为 。可运行 node scripts/driver-inventory.js --check-docs <FastBee-doc 根目录> 复核路径。详见[采购映射](purchase.md)。

## 平台服务及能力边界

[WIFI](../../src/network/WiFiManager.cpp) · [W5500](../../src/network/EthernetAdapter.cpp) · [EC801E_CN](../../src/network/CellularAdapter.cpp) · [BLE](../../src/network/BLEProvisioner.cpp) · [LittleFS](../../src/systems/ConfigStorage.cpp) · [NVS](../../src/core/VoiceBindingStore.h) · [MOTOR](../../src/core/MotorControlService.cpp) · [VOICE](../../src/core/AudioService.cpp) · [SCREEN](../../src/screen/ScreenRuntime.cpp) · [CAMERA](../../include/core/CameraService.h)

平台服务单独跟踪。BLE 默认裁剪。LittleFS 和 NVS 是配置与持久化依赖。电机命令复用 Modbus、运动控制服务与行程保护。板载 ES8311 由音频服务独占，启停检查总线、功放、DMA 与采录允许状态。RGB 需复核持续刷新、背光及共享触摸资源。GC2145 路径还需实测帧格式、缓冲归还、H.264 与可选检测并发。上述检查不能由主机结果替代。

仅用通用 GPIO 或 ADC 接入的按键、门磁、人体感应、低压继电器、霍尔和光敏部件不另计型号驱动。ONE_WIRE 类型仅做引脚准备；DS18B20 负责实际采样。RS232/RS485 是串口电气适配，不能直连。CAN/TWAI、JTAG、SWD、原生触摸 GPIO、独立 EEPROM、HX711、BME280、INA219、DS1307、DS3231 在本目录未发现独立可配置驱动。LCD2004 依据 LCD1602 行列配置，不等于所有转接板均兼容。
