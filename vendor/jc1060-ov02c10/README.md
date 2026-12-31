# OV02C10 单帧模式

此处仅保留一份传感器寄存器表和原始 Apache-2.0 许可，文件未修改。原始版权归 Espressif Systems (Shanghai) CO LTD。来源为 [Copper and Code 对晶彩厂商示例的归档](https://github.com/Copper-And-Code/copper-and-code-mcu-boards/tree/5903ffccdedc77cbd2b80f81cf637f1f75ec99ec/modules/esp_camera/cac_camera/ov02c10)。表文件 SHA-256 为 `205e442701083fe22b4e1679e921fc36a070d90b629f10645ecb1e2314f17e22`。

归档中 ov02c10.c 的第一项格式描述引用此数组，声明外部 24 MHz、单数据通道、400 Mbps、RAW10、1288 × 728、GBRG。表内静态变量名和旧注释与该描述冲突，故只在 JC V3 专板的本机拍摄路径使用，禁止据此推断其他模组或开放通用流。上板前须核对身份，上板后须验证完整画面与方向。

## 识别与本机拍照

首次正常绘屏且触摸就绪时，只读一次型号并输出 `JC_V3_OV02C10_ID`。先访问 7 位地址 `0x36`，只有传输失败且释放成功才尝试另一个 SID 地址 `0x10`。总线忙、释放失败或型号不符时停止。核对 `0x300A～0x300C` 的完整值，只接受[模组资料记录](../../docs/jc1060p470c-integration-plan-20261226.md)中的 `0x560203` 和 [Linux OV02C10 驱动](https://github.com/torvalds/linux/blob/master/drivers/media/i2c/ov02c10.c#L19-L20)中的 `0x560243`。启动识别不配置传感器，不采集图像。

在实屏点按拍照卡，看到确认提示后再次点按。两次点按需间隔至少 350 毫秒，并在 5 秒内完成。拍照前重新核对型号，配置、启停均使用本次匹配的地址。成功后只在本机预览，可点按清除，8 秒后自动清除。失败时屏幕显示失败环节，串口记录 `JC_V3_STILL_ERROR`，不输出图像。启动识别通过不能代替完整画面、方向、取消和重复拍照验收。
