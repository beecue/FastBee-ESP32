'use strict';

// Review annotations only. Type numbers and I2C descriptors come from production headers.
const drivers = [];
const pm = (name = '') => 'src/core/PeripheralManager' + name + '.cpp';
const per = name => 'src/peripherals/' + name + '.cpp';
const screen = name => 'src/screen/' + name + 'Backend.cpp';
function add(id, name, category, bus, types, source, test, resources, channels, risk, flags = '', feature = '', profile = '') {
    drivers.push({ id, name, category, bus, types: types ? types.split(' ') : [], source,
        test: test ? 'test/unit/test_' + test + '.py' : null, resources, channels, risk,
        macros: flags ? flags.split(' ').map(x => 'FASTBEE_ENABLE_' + x) : [], feature, profile });
}

add('UART','串口','通信','UART','UART',pm('UART'),'uart_port_lifecycle','RX/TX、端口、缓冲区','帧/字节','中');
add('I2C','主机总线','通信','I2C','I2C','src/core/I2CBusManager.cpp','i2c_bus_manager','SDA/SCL、频率、地址租约','事务','中');
add('SPI','同步串行总线','通信','SPI','SPI',pm('SPI'),'generic_spi_lifecycle','SCK/MOSI/MISO、片选、租约','事务','中');
add('GPIO_IN','数字输入与上下拉','输入','GPIO','GPIO_DIGITAL_INPUT GPIO_DIGITAL_INPUT_PULLUP GPIO_DIGITAL_INPUT_PULLDOWN',pm('Gpio'),'digital_input_latency','输入与拉阻','电平','低');
add('GPIO_OUT','数字输出','执行器','GPIO','GPIO_DIGITAL_OUTPUT',pm('Gpio'),'managed_pin_io','输出脚、安全初值','电平','高');
add('GPIO_IRQ','边沿中断','输入','GPIO','GPIO_INTERRUPT_RISING GPIO_INTERRUPT_FALLING GPIO_INTERRUPT_CHANGE',pm(),'peripheral_interrupt_budget','ISR、去抖','边沿/次','中');
add('ADC','模数转换','输入','ADC','ADC GPIO_ANALOG_INPUT',pm('Analog'),'checked_adc','ADC 通道、衰减、校准','原码/电压','中');
add('DAC','数模转换','执行器','DAC','DAC',pm('Gpio'),'dac_action','原生 DAC 引脚','输出码','高','','','esp32');
add('PWM','LEDC 波形输出','执行器','PWM','GPIO_PWM_OUTPUT GPIO_ANALOG_OUTPUT',pm('Pwm'),'ledc_resource_lifecycle','LEDC 通道及共享定时器','频率 Hz、占空比','高');
add('SD','microSD（类型名 SDIO，实际 SDSPI）','存储','SPI','SDIO',per('SDCardManager'),'sd_spi_lifecycle','总线、CS、挂载、句柄','容量/字节','高');
add('SERVO','PWM 舵机','执行器','PWM','PWM_SERVO',pm('ServoControl'),'motion_ordinary','LEDC、行程、独立电源','角度 °、脉宽 µs','高');
add('STEPPER','步进电机','执行器','GPIO','STEPPER_MOTOR',pm('Stepper'),'stepper_managed_lifecycle','脉冲脚、方向、调度','步数','高');
add('ENCODER','旋转编码器','输入','GPIO','ENCODER',pm('Encoder'),'encoder_checked_lifecycle','A/B 相、计数资源','计数','中');
add('ONE_WIRE','单总线引脚准备','通信','1-Wire','ONE_WIRE',pm(),'one_wire_pin','数据线、外部上拉','初始化仅配置引脚，采集见 DS18B20','中');
add('RF','射频 OOK 学习与收发','通信','GPIO','RF_MODULE',per('drivers/RFLearnDriver'),'rf_receiver_lifecycle','收发脚、脉冲缓冲','码字','高','RF_LEARN','rfLearn');
add('RADAR','雷达存在感应','输入','GPIO','RADAR_SENSOR',pm('Radar'),'radar_input_lifecycle','输入脚、去抖','存在状态','低');
add('NEOPIXEL','可寻址灯带','执行器','GPIO','NEO_PIXEL','include/peripherals/NeoPixelTransport.h','neopixel_transport','时序、像素缓存、供电','RGB','高','NEOPIXEL','neopixel');
add('TM1637','四位数码管','显示','GPIO','SEVEN_SEGMENT_TM1637',per('SevenSegmentDriver'),'display_ordinary','CLK/DIO','段码','中','SEVEN_SEGMENT','sevenSegment');
add('DS1302','实时时钟','时钟','GPIO','DS1302_RTC',per('drivers/DS1302Driver'),'ds1302_datetime','CE/IO/SCLK','日期、时间','中','DS1302','ds1302');
add('LCD1602','字符屏（含 20×4 映射）','显示','I2C','LCD1602',per('drivers/LCD1602Driver'),'lcd1602_driver','PCF 转接、地址','字符','中','LCD1602','lcd1602');
add('IR','红外接收','输入','GPIO','IR_RECEIVER',per('drivers/IRRemoteDriver'),'ir_receiver_lifecycle','接收脚、解码缓冲','码字','中','IR_REMOTE','irRemote');
add('MFRC522','射频卡读取','输入','SPI','RFID_MFRC522',per('drivers/RFIDDriver'),'rfid_spi_lifecycle','CS/RST、共享总线','UID','中','RFID','rfid');
for (const [id, file, test] of [['PCF8574','IoExpanderProvider','io_expander'],['MCP23017','MCP23017Provider','mcp23017_provider'],['PCA9557','OsptekPca9557','osptek_io_provider']])
    add(id,'数字 IO 扩展','扩展','I2C','IO_EXPANDER',per(file),test,'地址、引脚掩码、初始化电平','端口位','高','IO_EXPANDER','ioExpander',id==='PCA9557'?'osptek':'');
add('PCA9685','多通道 PWM','扩展','I2C','PCA9685_PWM','include/peripherals/PCA9685Provider.h','pca9685_session','地址、OE、共享频率','16 路 PWM','高','IO_EXPANDER','ioExpander');
add('MODBUS_RTU','Modbus RTU 主站','协议','UART/RS485','MODBUS_DEVICE','src/protocols/ModbusHandler.cpp','modbus_register_mapping','串口、站号、方向与超时','寄存器、线圈','高','MODBUS','modbus');
for (const id of ['SSD1306','SH1106'])
    add(id,'单色 OLED','显示','I2C','LCD',per('LCDManager'),'oled_i2c_ownership','单例、地址、帧缓存','像素','中','LCD','lcd');
for (const id of ['ST7789','ILI9341'])
    add(id,'SPI 彩屏','显示','SPI','SCREEN_DISPLAY',screen('SpiTftDisplay'),'tft_spi_lifecycle','片选、背光、条带缓冲','RGB565','中','SCREEN_UI','screenPanel');
add('ST7796','ST7796S SPI 彩屏 320×480','显示','SPI','SCREEN_DISPLAY',screen('SpiTftDisplay'),'spi_touch_extensions','模式 0、1–12 MHz、片选、背光、条带','RGB565 / BGR 面板','中','SCREEN_UI ST7796','screenPanel','esp32s3');
add('RGB','并行彩屏 480×480（含 ST7701S 初始化）','显示','RGB','SCREEN_DISPLAY',screen('RgbDisplay'),'rgb_display_backend','像素时钟、PSRAM、DMA、背光','RGB565','高','SCREEN_UI','screenPanel','esp32s3');
add('RGB800','直连 DE 彩屏 800×480','显示','RGB','SCREEN_DISPLAY',screen('RgbDisplay'),'rgb800_backend','20 路信号、18 MHz、PSRAM 单帧 768000 B、DMA、无扩展芯片','RGB565','高','SCREEN_UI RGB_800X480','screenPanel','esp32s3');
add('JD9165','JC1060P470C 新面板候选','显示','MIPI DSI','SCREEN_DISPLAY',screen('JcDisplay'),'jc_display','LDO3、双通道、DMA PSRAM、复位、LEDC','RGB565','高','SCREEN_UI','screenPanel','jc1060');
add('FT6336','FT6336U 电容触摸','触摸','I2C','SCREEN_DISPLAY',screen('Ft6336Touch'),'osptek_panel','地址、复位、面板方向','坐标 px','中','SCREEN_UI','screenPanel','osptek');
add('GT911','电容触摸','触摸','I2C','SCREEN_DISPLAY',screen('Gt911Touch'),'gt911_backend','地址、INT、复位','坐标 px','中','SCREEN_UI','screenPanel');
add('CST816D','SPI 彩屏配套单点触摸','触摸','I2C','SCREEN_DISPLAY',screen('Cst816dTouch'),'spi_touch_extensions','地址、芯片 ID、复位、休眠、失联取消','坐标 px','中','SCREEN_UI CST816D','screenPanel','esp32s3');
add('XPT2046','电阻触摸','触摸','SPI','SCREEN_DISPLAY',screen('Xpt2046Touch'),'xpt2046_backend','片选、校准、共享总线','坐标 px','中','SCREEN_UI','screenPanel','esp32s3');
add('ES8311','板载音频编解码','音频','I2S/I2C','','src/peripherals/AudioEs8311.cpp','osptek_audio','DMA、PA、PCA9557、采录授权','PCM 16 kHz','高','AUDIO','audio','osptek');
add('GC2145','幻尔 P4+C5 摄像头','视觉','MIPI CSI','CAMERA','include/peripherals/drivers/P4CameraDriver.h','camera','固定槽、V4L2、帧缓存、编码器','视频帧、可选检测事件','高','CAMERA','camera','hiwonder');
for (const [id,name,bus,channels,test] of [
    ['DHT11','温湿度','GPIO','温度 °C、湿度 %','dht_waveform'],
    ['DHT22','温湿度','GPIO','温度 °C、湿度 %','dht_waveform'],
    ['DS18B20','数字温度','1-Wire','温度 °C','legacy_sensor_quality'],
    ['ULTRASONIC','超声波测距','GPIO','距离 cm','legacy_sensor_quality'],
    ['CURRENT','模拟电流','ADC','电流 A','legacy_sensor_quality'],
    ['VOLTAGE','分压采样','ADC','电压 V','legacy_sensor_quality'],
    ['NTC','热敏电阻','ADC','温度 °C','legacy_sensor_quality'],
    ['CURRENT_LOOP','电流环','ADC','电流 mA、量程映射','legacy_sensor_quality']
]) add(id,name,'传感器',bus,'SENSOR_GENERIC',per('SensorDriver'),test,
    bus==='ADC'?'衰减、校准、分压或分流':id==='ULTRASONIC'?'TRIG/ECHO、回波电平':'数据线、上拉、时序',
    channels,'中',id==='DS18B20'?'SENSOR_DRIVER DS18B20':'SENSOR_DRIVER',id==='DS18B20'?'ds18b20':'');

const sensors = { SHT30:'温湿度', SHT31:'温湿度', MPU6050:'惯性测量', INA226:'电流功率',
    BMP280:'气压温度', BH1750:'光照度', AHT20:'温湿度', ADS1115:'外置 ADC' };
for (const [id,name] of Object.entries(sensors))
    add(id,name,'传感器','I2C','SENSOR_GENERIC',per('drivers/'+(id==='SHT30'?'SHT31':id)+'Driver'),
        id==='ADS1115'?'ads1115_driver':['SHT30','SHT31','BH1750','AHT20'].includes(id)?'driver_reliability':'sensor_backend',
        '总线租约、地址与转换间隔',null,'中',['SHT30','SHT31','BH1750','AHT20'].includes(id)?'SENSOR_DRIVER':'I2C_SENSORS','i2cSensors');

// Paths are relative to FastBee-doc/docs/device/v2. A reference does not
// certify the page or stand in for a board-specific electrical datasheet.
const pages = {
    ES8311:'index',GC2145:'index',
    UART:'examples/12-uart-communication',I2C:'system/peripheral-management',SPI:'system/peripheral-management',
    GPIO_IN:'gpio-input',GPIO_OUT:'gpio-output',GPIO_IRQ:'examples/09-external-interrupt',
    ADC:'adc-input',DAC:'adc-lifecycle',PWM:'pwm-output',SD:'storage-sd-card',SERVO:'servo',
    STEPPER:'stepper-motor',ENCODER:'encoder',ONE_WIRE:'sensor-ds18b20',RF:'rf-module',
    RADAR:'examples/50-radar-sensor',NEOPIXEL:'neopixel',TM1637:'display-tm1637',DS1302:'examples/17-ds1302-rtc',
    LCD1602:'display-lcd1602',IR:'ir-remote',MFRC522:'rfid-mfrc522',PCF8574:'io-expander-pcf8574',
    MCP23017:'io-expander-pcf8574',PCA9557:'io-expander-pcf8574',PCA9685:'peripheral-configuration-guide',
    MODBUS_RTU:'protocols/modbus-rtu',SSD1306:'oled-usage-guide',SH1106:'oled-usage-guide',
    ST7789:'system/screen-panel',ILI9341:'system/screen-panel',RGB:'system/screen-panel',JD9165:'system/screen-panel',
    ST7796:'system/screen-panel',RGB800:'system/screen-panel',CST816D:'system/screen-panel',
    FT6336:'system/screen-panel',GT911:'system/screen-panel',XPT2046:'system/screen-panel',
    DHT11:'sensor-dht',DHT22:'sensor-dht',DS18B20:'sensor-ds18b20',ULTRASONIC:'sensor-ultrasonic',
    CURRENT:'sensor-current',VOLTAGE:'sensor-voltage',NTC:'sensor-ntc',CURRENT_LOOP:'adc-input',
    SHT30:'sensor-sht31',SHT31:'sensor-sht31',MPU6050:'sensor-mpu6050',INA226:'sensor-ina226',
    BMP280:'sensor-bmp280',BH1750:'sensor-bh1750',AHT20:'sensor-aht20',ADS1115:'sensor-guide-complete'
};
for (const d of drivers) {
    const route = pages[d.id];
    d.documentation = route ? 'docs/device/v2/'+(route.includes('/')?'':'peripherals/')+route+'.md' : null;
}
module.exports = { drivers, sensors };
