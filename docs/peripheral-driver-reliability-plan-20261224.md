# 外设驱动可靠性专项 · 2026-12-24

> **历史证据说明** 本文标注“原路径”的 2 处引用指向本地生成的记录。当前检出未附对应原件，保留原名称和相对路径供追溯。复核历史结论时需取得相应批次的原始记录。

固件 ai-assistant 18c86c4、Doc vitepress 3724bcd、Admin mcp f9e0092。启动时分别有 309、113、113 个状态项，均保留。Node 26.15.1、penv Python 3.11.9。首次输入摘要见 artifacts/driver-reliability/20261224-01/inputs.csv。锁由 24f-build-esp32s3-F16R0 持有，COM5/8/9/11 仅枚举，未开口。

|编号与责任人|优先级/难度/风险|前置条件及范围|状态|证据及恢复|
|---|---|---|---|---|
|A/E inventory|P1 高 高|类型、注册、显示音视频与裁剪|DONE|53 项已登记，逐项证据见生成表|
|B/C/D/F drivers|P0 高 高|资源释放、数据完整性、动作保护|PARTIAL|完成下表修复，逐型号硬件及动态资源待验|
|G/H 主会话|P1 高 高|业务组合、离线浏览器、三仓契约|PARTIAL|离线通过，实际平台链路未验|
|I purchase|P1 中 中|核对分母、供电资料和库存|DONE|分批采购表|
|J 主会话|P1 高 高|输入冻结后抽编及独立复核|DONE|S3 前后测及独立复审完成|
|现场验收|P0 高 高|目标授权、接线和人工观测|NOT_RUN|逐案授权，长期窗口本轮跳过|

恢复时重查三仓状态、锁持有者和证据输入摘要。保留失败日志，用新目录只续跑缺项。

## 驱动验收规范

新增类型与工厂驱动须同步登记 ID、型号、适用芯片和档案、编译裁剪、运行时开关、资源占用、总线共享规则、超时、错误码和停用路径。新建、编辑、导入和启动遵循同一准入规则。通过既有管理器仲裁，引脚、任务、内存、租约和定时器须在失败和退出时安全释放。单设备缺失不得拖垮其他实例或启动。读数携带质量和时间，执行器检查极性、行程、幅度、互锁与停止保护。禁止按地址猜型号、按成功回执猜实物动作或自动重放未知输出。

同步 Web、API、文档、硬件档案与 MCP。每个驱动提供正常、边界、异常、重入与并发冲突用例，不适用项写明原因。Mock 仅供主机使用。CI 校验登记、收据、覆盖基线与故障用例。日常选择代表性目标；发布前按仓库准入范围构建全部适用环境。每次记录源文件摘要、工具版本、命令、退出码、目标、负载、结果与未测原因。未达到 L3 不得宣称实物兼容。操作实机遵守[安全分级与接线手册](driver-reliability/hil.md)。

## 检查点

- 16:23 前完成三个仓库状态核查、[驱动清单及支持矩阵](driver-reliability/inventory.md)、共享总线多轮冲突、温湿度异常读数、LCD1602 地址与舵机范围修正。固件变更待实际回归，不能由代码推断通过。
- 16:31 复核。外部会话先后持有 S3、P4、COM9 等仓库锁。P4 16:26:44 主仓快照后有并行输入变化，含本专项两个 HTTP 文件。不可将该窗口计入本专项。独立基准 fastbee-dr24 由 before.json 固化，后测只同步审查过的专项生产文件。各套件须核对实际开始时摘要，不能混用 stage2.json 与旧版 tests.json。
- Doc 导出绑定已应用设备、草案和选择快照，拒绝未知/失败/回滚步骤。四组 117 项测试和类型检查通过。Admin JDK 21 两组 21 项离线测试通过。VitePress 隔离构建成功，后补外设索引的中英文源文件另做渲染和链接检查。doc-links.log 中首次脚本误要求每页必须带链接；修正为仅检查实际链接，doc-links2.log 十页共 126 个链接通过。
- [采购方案](driver-reliability/purchase.md)和 11 页工作簿完成，按库存待确认计算。实物、平台导入与长期窗口未执行。

## 12 月 26 日缺陷修复与复验索引

下表按共同根因合并。编号用于复测追踪，严重程度表示潜在影响，未在台架制造故障。通过状态以末尾运行记录为准。

|编号|根因及处理|复验入口与实物缺口|
|---|---|---|
|P0-1|舵机角度、脉宽和原始占空比的边界不一致。按周期与分辨率取脉宽区间内的整数，拒绝仅有一档的配置，零值保留停波语义，未知位置不推断角度|stepper_managed_lifecycle 的 motion_servo_range，覆盖 1 至 16 位和四档频率。示波器及空载机械限位待验|
|P0-2|电流环断线或短路经校准后仍可能变成可比较数值。保留诊断与原始值，故障值用 NAN，GPIO 状态未知|peripheral_manager_analog 的 loop_fault、calibrated_loop_fault、loop_clamp。待用标准源核对阈值|
|P1-1|DHT 读取缺乏有效期和实例一致性保护，首次建立时还持锁休眠。检查配置与时间，非阻塞调用在稳定期内返回不可用|dht_http_read 和 legacy_sensor_quality。物理读仍有协议时延，待测并发延迟|
|P1-2|传感器分配失败或换型时可能丢失原实例。先保留节点再切换，失败返回无效，拒绝模拟量计算溢出|legacy_sensor_quality 的 node_failure、dht_replacement_failure、adc_overflow。待实机内存压力验证|
|P1-3|AHT20 短帧及 CRC、初始化 NACK 处理不完整。校验完整数据并归还租约，覆盖 SHT30/31 与 BH1750|driver_reliability 的七组主机场景。仅返回六字节的适配器需重新核对|
|P1-4|LCD1602 地址不明确且与共享总线冲突。使用显式地址并检查占用，旧地址零保留为无效配置，禁止猜测|lcd1602_driver、i2c_client_retirement、peripheral_resource_planner。核背包型号和实际地址|
|P1-5|OLED 初始化失败后身份占用阻止其他实例重入。清理失败状态并预留地址|oled_i2c_ownership 的 lease_retry、pin_retry。待双设备接线复测|
|P1-6|INA226 分流参数不合法会影响换算。保存与固件准入检查同步|需用已知分流电阻及参考仪表核对实际精度|
|P1-7|助手导出可能沿用旧选择或失败步骤。绑定当前设备、草案、选择，并测试多表操作中途未确认时的回滚|Doc hardwareScheme 与 Admin HardwareConfigurationPlannerTest。平台实写未执行|
|P2-1|主机入口按文件路径导入时部分帮助模块不可见，C++ 测试替身的宏干扰标准库|统一 unittest 模块搜索路径并修复夹具调用。保留首次报错日志|
|P3-1|设备手册索引缺少板载型号边界|中英文外设索引说明 ES8311、GC2145 的档案限制。链接检查仅证明页面存在|

现场停止条件仍按 [HIL 操作手册](driver-reliability/hil.md)。仅有模型或地址相同不得放行。旧类型 44 的 DHT11 兼容分支不能作为自动识别依据。资料、采样间隔和逐驱动动态内存没有可核实来源的字段保持未确认。

## 12 月 26 日验证结果与恢复点

本轮证据根目录为 artifacts/driver-reliability/20261226-01，前测、Native、Doc 和 Admin 在同级 20261224-01。主仓 status、隔离 iso.status 按任务分别记录退出码。原有失败记录保留。两条排队的旧补丁命令在修正生效后因原文不再匹配而停止，最终复核全部 20 个专项文件均匹配 after.json 和 mock2.json。

|范围|本轮结果|证据及限定|
|---|---|---|
|主仓定向|153 和 85 项均通过|retry.log、focused.log。第二轮含独立复审后新增的 DHT 首读和舵机单档断言。两轮有交集|
|隔离模拟|697 项全部通过|npm run test:drivers:mock，mock2.json、mock2.log。FFmpeg 7.1 两项解码通过。unittest.log 仅提取至 unittest 汇总行，标准输出另见原日志。首次缺 Native ArduinoJson、Playwright、样例和夹具，补齐后复跑。规则图单独复跑见 graph.log|
|离线 UI|106 项通过|web.log，test:offline-ui 过滤 WEB-GENERIC-、WEB-PANEL- 和 AI maintenance。期间另有屏幕脚本和设计器测试变化，结果只适用 iso.json。未访问设备|
|门禁与 HIL|清单负例通过，Node 16、Python 4 全通过|gate.log、trace.log、coverage.log、links.log。53/53 文档路径存在。Native 2528 项是 24 日阶段结果，未作为最终固件证明|
|三仓|Doc 117 项、类型检查、Admin 21 项通过|24 日 doc-hardware-evidence.log、doc-final.log、doc-links2.log、maven.log。最后索引改动单独检查，未重跑整站|
|实物和业务|NOT_RUN|未取得目标身份、接线、操作授权和人工反馈。按 HIL 手册逐项建立 L3 后再验证平台业务及连续稳定性|

### 资源对照

在 fastbee-dr24 使用相同依赖运行 pio run -e esp32s3-F16R8。比较 before.json 和 after.json，仅同步本专项 20 个生产输入，后测完成再次核验摘要。独立复核闭环见 P0-1 和 P1-1。12 月 24 日修改 DHT 接口时曾影响并行 P4 编译。修正后该会话另一次构建通过，不计入本次准入。

|字节|前测|后测|变化|后测余量|
|---|---:|---:|---:|---:|
|Flash 应用分区|4201367|4201511|+144|3138521|
|静态 RAM|104824|104824|0|222856|

查看 before.log、after.log、对应 .size 与 .csv，以及 elf.json。后测应用 SHA-256 为 32C0D1FB4ED477B2FBB12D806EE427796581FBACF328D087746BEB144DF8D667。静态余量不代表运行堆、最大连续块或任务栈。仅编译一个代表环境，不含其他容量、P4、部署及正式发布验证。

[覆盖矩阵](driver-reliability/inventory.md)中 36 项为 L2，另 17 项有模拟但缺适用目标链接凭证，保持 L0。16 项高风险分类不是 16 个已复现缺陷。缺少逐项数据表核验、校准、动态成本、长期负载和全部故障组合，不能作全量发布承诺。新增独立用例至少 38 项，按驱动 7、旧传感器 4、OLED 4、模拟量 3、HIL 16+4 计，不把扩展原用例的断言另计。

恢复时先检查当前分支和工作区，核对输入摘要后执行 npm run test:drivers。若输入变化，须重新采集对应收据。自动审批拒绝递归清理，本轮 fastbee-dr24、fastbee-dr26 及两份 Doc 构建输出保留在本机，均不用于发布。

## 12 月 26 日第二轮 · 17 项链接缺口

本轮仅离线。沿用上一轮 53 项中的 17 项缺口，同时保留并行登记的 JC1060P470C JD9165。采购预算按原 53 项快照，不能用采购覆盖率表示当前验证比例。根目录 artifacts/driver-reliability/20261226-02，原始失败与前测仍在同级旧目录。

### 复核步骤

1. 在仓库锁保护下分工作区串行操作。通用镜像使用 fastbee-dr27 的 snapshot.json 输入映射，执行 pio run -e esp32-F8R8 -j 6 和 pio run -e esp32s3-F16R8 -j 6，保留各自 firmware.bin、firmware.elf 和同名日志，结束时重新比较摘要。通用构建不套用板载音频及触摸档案。
2. OSPTek 旧环境引用了本机不存在的 Python。独立工作区 fastbee-dr28 复制同一生产源码、冻结的 RGB SDK 和本机可用的 PlatformIO Python 环境，使用 scripts/build-screen-variant.ps1 -Candidate osptek4pro-r262702。不得修改原冻结 SDK、升级库、替换目标或将实验应用作为发布包。
3. 用 node scripts/driver-inventory-elf.js 目标 ELF路径 工具链nm路径 [OSPTek构建JSON] 检查。ELF 须位于以目标命名的目录，旁边放同次 firmware.bin。工具从同目录调用 objdump、c++filt 和 readelf。检查芯片号、入口、应用描述符中的完整 ELF SHA-256、函数所在代码段和非零长度。消除 LTO 后缀后再解析符号。ST7789 与 ILI9341 要分别定位专属命令。四个传感器换算须分别定位公式。ONE_WIRE 需要初始化分派和独立释放分支，不能由 DS18B20 采样推断。
4. 生成候选的命令为 node scripts/driver-inventory-elf.js --receipt 目标 ELF路径 工具链nm路径 输入JSON 状态文件 日期 "实际构建命令" [OSPTek构建JSON]。输入 JSON 是构建前的相对路径到原始 SHA-256 的映射。状态文件须有唯一的 目标=0 及 stable-目标=0，后者只在构建后完整比对通过时生成。专用板以 osptek-touch-lcd-4-pro 代替状态键的目标部分。人工核对 report 后按 receipt.log 存放，使用两空格 JSON、末尾一个换行。将 receipt 录入 inventory-evidence.json，再更新 inventory-baseline.json，执行 node scripts/driver-inventory.js --write 和 npm run test:drivers。任一目标退化均单独报错。
5. 使用 node scripts/driver-inventory-elf.js --p4-disabled 旧收据目录 RISC-V工具链nm路径 作负对照。20261224T083359734200Z 的 esp32p4-F16R32 离线固件仅有 SDK 探测函数，camera=false，见 p4-disabled.json。该旧文件只作负对照，不能晋级。未执行任何设备操作。禁止启用合成额度绕过 include/core/FeatureFlags.h 的板级准入。

### 编译结果

|应用范围|链接 / 本次核对|Flash 占用 / 分区字节|静态 RAM 字节|原缺口中的新增证明|
|---|---:|---:|---:|---|
|esp32-F8R8 通用|44/44|3610630 / 3801088|77368|DAC、GPIO_IRQ、ONE_WIRE、RF、SD、ULTRASONIC、CURRENT、VOLTAGE、CURRENT_LOOP|
|esp32s3-F16R8 通用|48/48|4206651 / 7340032|104720|ST7789、ILI9341、RGB、XPT2046，另有八项与上一行重合的缺口|
|esp32s3-F16R8 OSPTek 4 Pro|3/3 专用项|4888139 / 7340032|73076|PCA9557、FT6336、ES8311|

经典 ESP32 应用分区余 190458 字节，需关注容量。静态 RAM 不能代替运行堆和任务栈。两档 S3 镜像不互换。三行去重后有 52 项链接证明。原 17 项缺口补齐 16 项。GC2145 仍缺实测资源及板级准入，P4 关闭相机的固件及独立采集诊断程序均不能充当应用链接证明。同期新登记的 JD9165 维持实验状态。

两份通用镜像使用同一个冻结工作区。OSPTek 档案使用独立 SDK 和专用编译宏，通过构建收据校验，并比对 854 文件的冻结输入摘要和专项生产输入。通用构建查看同名 .log、.csv 及 status。首次专用构建查看 osptek4pro-r262702-build.json、同名日志和 osptek.status。原始 ELF 和应用在本轮证据目录同名环境子目录及 osptek/esp32s3-F16R8 下。最终专用板证据在 audio/esp32s3-F16R8 下。只供复验，不作为烧录候选。

自动化回归覆盖错芯片、错摘要、可重定位目标、弱调试符号、零长度、越界地址、名称相近的替身、同文件不同公式、缺失释放分支、专用板混用和单目标退化。TFT 夹具在实际生产后端的 SPI 发送缓冲内检查 ST7789 的 B2 porch 及 ILI9341 的 EF、CF 初始化字节，并检查另一型号序列未混入。测试结果详见本轮证据目录 tft.log。

### 复验与输入变化

- 首次 699 项模拟回归出现 1 个超时和 1 个失败。相机本地 UDP 心跳超时未能再次复现，未调整 5 秒超时。Windows 上 Modbus 恢复测试在覆盖刚退出的 recovery.exe 时链接器报拒绝访问。改用两个独立故障注入程序，继续要求正常程序退出码为 0、故障程序退出码为 2 且命中指定断言。原始记录为 mock.log。两项单独复验见 resume.log。更新后的 TFT 和 Modbus 夹具随 mock2.log 全量重跑 699 项均通过，未跳过，输入为 regression.json。
- 在此期间并行任务修改了 AudioService 的录音与唤醒切换。首次专用构建 Flash 4887523 字节，已被替代。使用 refresh-audio.py 保留原 SDK、编译选项和其他生产文件，更新 AudioService.cpp 与 AudioService.h，并重验 IRAM、应用分区、源摘要、网络依赖、入口和 ELF 摘要。增量构建成功，见 audio/build.log、audio/inputs.json、audio/profile.json。三项音频测试复跑通过，见 audio-tests.json 和 audio-tests.log。ES8311 使用复验收据，其余驱动仍使用各自匹配的全量日志。
- 所有结论限于冻结输入和收据中明确列出的文件。并行修改的其他业务逻辑不在本轮整机验证范围内。模拟成功不等于实物、业务闭环或长期验证通过。

### 本轮验收

最终登记 54 项，L2 共 52 项（96.3%），L0 为 GC2145、JD9165。上一轮 53 项中已取得应用链接证据 52 项。全量模拟 699 项通过后，另有 ES8311 相关音频切换改动和 JD9165 的 P4 平台条件变更。因此主机验证分三份收据，分别采用完整回归中未受影响的 52 项、音频复验和 JD9165 定向复验（jc.log、jc.json）。额外复验不重复累加到用例总数中。

在无 artifacts 的独立副本中执行 npm run test:drivers，通过矩阵校验、链接负例和 16 项离线 HIL 测试，见 clean4.log。核对副本与主仓的清单脚本和收据输入摘要后回填文档。主仓 node scripts/driver-inventory.js --check 同时核对本机原始收据，结果见 matrix.log。FastBee-doc 文档路径检查 54/54，见 links.log。已取消两条尚在等锁、使用旧输入的门禁命令。未改动其他任务的进程或构建锁。

链接清单保留在 [links](driver-reliability/links/)，驱动基线按目标和板级档案分别检查。保留 fastbee-dr27 的通用构建、fastbee-dr28 的离线专用 SDK 与增量构建、fastbee-dr29 的无日志复验副本供本机复核，均为忽略目录。未烧录、访问实机、上传或发布。

## 2026-12-26 第三轮 · GC2145 与 JD9165 离线验证

本轮只核验 P4 编译、链接与主机行为。证据根目录为 `artifacts/driver-reliability/20261226-03/`。冻结目录各自持有仓库构建锁。两种板卡都沿用 `esp32p4-F16R32`，板级档案、协处理器、修订组与探针结果分开记录。未连接串口、访问设备、烧录、发布或同步下载资源。

### 验证口径

- [验证矩阵](driver-reliability/inventory.md) 的 `targetCompiled` 表示对应芯片上真实驱动代码已编译并进入最终 ELF。既有 `compiled` 和 `gaps.noLink` 保留应用镜像核验口径。P4 探针单列在 `verification.offlineProbe`，只在相同驱动的正常、故障模拟均有收据时计到 L2。P4 档案保持 UNVERIFIED，驱动状态仍为 EXPERIMENTAL。临时 ELF、板级资源预算、运行时启用和物理反馈各自独立。
- [ELF 取证](../scripts/idf/p4_driver_proof.py) 在临时目录删除前检查 32 位小端 RISC-V 可执行文件，记录有实际文件内容的加载段和非空定义。仅采信落在分配区和可执行加载段内的函数。初始化表另按只读数据核对。[导入校验](../scripts/driver-inventory-p4.js) 在精简前先检查完整收据，再次验证精简结果。加载段差值包含配置变化带入的依赖，不当作驱动独占 Flash 或运行堆。
- 首版主机日志 `scope.log` 对应单独复跑的 6 项，使用 `PYTHONPATH=test/unit`，标准错误保存 unittest 结果，标准输出另存。首次 77 项回归因新增 C++ 夹具漏引 `<initializer_list>` 有 1 项编译失败，修复后全部通过。保留 `host.log`、`host2.log`，其中第二份合并输出的末尾含解码统计，未用来签发收据。

### 自动化复验

1. 安装仓库锁定的主机和浏览器测试依赖。用 `FASTBEE_PYTHON` 选择 Python 3.11，配置 g++、ArduinoJson、Chromium、`FASTBEE_CAMERA_FFMPEG` 和 U8g2 的 clib 目录（或 `FASTBEE_U8G2_CLIB`）。运行 `npm run test:drivers:p4`。该入口自带锁。若依赖缺失导致跳过，不得认定相应路径通过。
2. 首版 `suite2.log` 的 81 项全部通过，无跳过，`suite2-inputs.json` 与 `suite2-after.json` 一致。相机包含 CSI/ISP 所有权、RGB565LE 空帧与长度异常、非法索引、I/O 失败、无效描述符防重关、检测裁剪、UDP 回环与 FFmpeg 解码。屏幕包含 61 个逐命令失败点、资源释放与重入、四种旋转逐像素核对、触摸争用与背光。JC 五页 20 卡片冷启动渲染图见 `render/`。这些图只代表主机像素输出。
3. IDF 探针须持有 `scripts/firmware-build-lock.ps1` 的锁，使用 `scripts/idf/requirements.txt` 指定的 Python 环境、ESP-IDF 5.5.4、Arduino 3.3.8、RISC-V 14.2.0+20260121、已有补丁的库目录和本地组件缓存。以下命令中的 `$bsp` 仅指幻尔 P4C5 厂商资料根目录，`$libs` 为核验过版本的库源码目录。本轮复用了 `.pio/libdeps/esp32s3-F16R8` 下的源码，目标芯片由 IDF 配置为 esp32p4。

```powershell
python scripts/idf/probe_jc1060.py --revision 301 --libraries $libs --display --audio
python scripts/idf/probe_p4_application.py $bsp --libraries $libs --component-link --driver-evidence --revision 103
python scripts/idf/probe_p4_application.py $bsp --libraries $libs --camera-syntax --driver-evidence --revision 103
python scripts/idf/probe_camera.py esp32c5 --bsp-root $bsp --person-link
```

每个探针独立核对退出码和输入摘要。JC 的共享脚本在冻结后增加了幻尔专用选项，已按 Python 语法树核对 JC 调用的 12 个共享定义一致，见 `jc-shared.json`。初次覆盖检查的副本缺少顶层 Native 入口，补全后 `coverage2.log` 核对 66 个文件、69 个组、2531 个用例和 57 个关键契约。这是登记检查，未据此宣称运行了 2531 项测试。

首版行人检测采用独立探针。适配器、模型版本、组件哈希和可加载段内的 PICO_S8_V1 模型字节核对通过，`person.log` 中 ELF 摘要以 `54502378ec0e` 开头。构建前后 2041 个输入一致。没有在相机业务应用中启用模型或执行推理。

### 并行改动后的复验

首版 54 项快照构建期间，主仓增加了 ST7796、CST816D、RGB800，还修改了相机私有 DMA 缓冲、ISP 约束、JC 引脚保护和音频资源释放。旧版的脚本、SDK、日志、失败项与新结果分开保留。上文的 `scope.log`、`jc.log`、`gc.log`、`gc103.log` 和 `person.log` 仅用于解释首版过程。最终验收以新快照和 [矩阵收据](driver-reliability/inventory-evidence.json) 为准。

- 新版 [组件探针](../scripts/idf/probe_camera.py) 补齐私有采集内存的申请、释放接口。幻尔按记录的 v1.3 假设，最小修订组 100、DIO 40 MHz、C5、RESET 50、CSI 和 ISP，默认 RGB565 640×480 15 fps。核对 `refresh-gc103.log`，193 个应用单元参与构建，共检查 452 个编译单元。强制保留组件入口时，ELF `ab8de01d4bc2` 有 16 项关键定义，包括 RGB565LE 驱动 start、next、release、幻尔 CSI openSlot、closeSlot 和 GC2145 的 MIPI 注册。保持同一 SDK 和 libmain.a，仅移除强制引用，ELF `ede1473e660c` 仅命中 6 项必要定义。相机组件与应用主循环没有运行绑定。
- `current-gc/syntax103.log` 同档案覆盖 193 个应用单元与单独实例化检测适配器的 main_person.cpp。模拟预算只用在 `-fsyntax-only`。逐项核查编译命令，应用对象、归档和 ELF 均未生成。行人模型另按 IDF 通用 P4 默认配置检验，不把模型探针的修订组、时钟、分区或容量套到幻尔 v1.3 上。
- `current-host/suite.log` 首次 82 项出现 UDP 注册用例两个子场景的竞态。生产轮询可能在发送时直接读到回包。测试夹具改在第一次轮询前记录接收次数，不改生产代码、超时或断言。定向 7 项通过，`current-host/retry/suite.log` 复验 82 项全过，前后 2321 项输入一致。并行样例目录迁移后又用 `current-paths/suite.log` 跑过 82 项，无跳过，五页渲染结果见 `current-paths/frames/`。最终 P4 收据绑定其中 8 个必要测试方法，另含无效持久化配置不能释放板级引脚、UDP 注册。
- `current-mock/unittest.log` 运行 666 项时出现 4 个错误。副本缺少 Native ArduinoJson、ADS1115 样例，另有多文件编译超时。按组复跑并分别留存，未从失败日志截取成功行。有效日志为 `current-batches/group0…3.log`（92、172、158、66 项）、`current-resume/others.log`（65 项）、`current-paths/sensor.log`（46 项）及 P4 套件。group4 和 group5 的失败记录保留。新版传感器测试单独设置编译时间预算，行为测试保持 15 秒。通过数量按驱动去重，不把分组和完整回归叠加。

### 2026-12-26 冻结版本的离线结果

两项均取得目标芯片编译和正常、故障模拟证据，按驱动范围计 L2。两个 P4 档案使用不同的协处理器和 SDK 配置，不合并成本或实验结论。修订号是离线构建假设。

|档案及对照|ELF SHA-256 前缀|各 PT_LOAD 的 p_filesz 合计|可重复检查的结果|
|---|---|---:|---|
|[GC2145](driver-reliability/links/p4-GC2145.json) 幻尔 P4+C5，移除组件强制引用|`ede1473e660c`|7,430,096 B|保留 SDK 的 GC2145 探测与 MIPI 注册，未找到 FastBee 相机驱动|
|幻尔，同一归档保留组件入口|`ab8de01d4bc2`|7,768,840 B|差值 338,744 B。核对 RGB565LE、CSI、H.264 与国标端点。相机业务开关为关|
|[JD9165](driver-reliability/links/p4-JD9165.json) JC1060 P4+C6，显示和音频均关闭|`ed31adeebdb2`|7,419,398 B|修订号假设 301，无面板实现或初始化表|
|JC1060，仅显示|`38629a6b0d40`|7,992,286 B|差值 572,888 B。显示创建、初始化、送像素、退出，GT911、DSI/DBI/DPI 和 61 × 17 B 初始化表均可定位|
|JC1060，显示加本地音频|`dc453a9bf526`|8,234,876 B|相对仅显示增加 242,590 B。ES8311 参与链接，在线语音关闭|

JC 三组来自同一批 193 个应用单元。原始记录 `current-jc/jc.log` 和 `fastbee-pjd/artifacts/jc1060/20261226T121025982021Z/receipt.json` 依次为显示加音频、仅显示、两者关闭。面板相关定义数为 26、26、0。精简清单选取三组必需的 13、13、4 项定义，含应用入口。两组显示的 DSI 目标文件相同，三个 SDK 配置相同，编译命令清单互异。GC2145 独立检测模型 ELF 为 `67c9907aac93`，构建前后 854 项输入一致。原始组件与语法探针目录分别为 `fastbee-pf/artifacts/driver-probes/20261226T132534405642Z/` 和 `fastbee-psyn/artifacts/driver-probes/20261226T131204559716Z/`。

最终执行 `npm run test:drivers:mock`，`current-all/unittest.log` 中 766 项均通过，无跳过，前后 2,201 项输入一致。按去重后的必要方法登记，55 项驱动采用其中 119 个方法，两个 P4 驱动单独采用 `current-paths/suite.log` 的 8 个方法。定向套件通过 82 项，包含迁移后的 [JC1060 样例](examples/pending/jc1060p470c/) 和五页主机渲染。两轮测试范围重叠，不累加数量。

### 本轮矩阵验收

本轮将文末三项 S3 触控屏登记纳入新基线。共 57 项，目标芯片编译 57 项，正常与故障主机模拟 57 项，L2 共 57 项。55 项有应用 ELF 和镜像交叉证据，另外 2 项为上述 P4 离线证据。覆盖按驱动去重，不能外推到每种芯片、容量或组合。

- 经典 ESP32 的 `esp32-F8R8` 复用本轮 `artifacts/driver86-classic/` 的成功构建，重新核对前后快照和 42 个证明输入，从原 ELF 与应用镜像独立提取 44 项，和原清单一致。见 `current-build/classic-rechecked.json`。
- 通用 `esp32s3-F16R8` 重新构建，51 项均定位，应用 4,216,816 B。见 `current-build/esp32s3-F16R8-proof.json`。OSPTek 同容量专板保留独立 SDK 和网络依赖，应用 4,891,824 B，复核 RGB 中断路径所在 IRAM，单独定位 PCA9557、FT6336、ES8311。见 `current-osptek/profile.json` 和 `current-osptek/proof.json`。专板只验应用链接，不替代完整固件验收。
- 主仓锁被其他任务使用，未干预。隔离副本持锁执行 `npm run test:drivers`，矩阵、链接反例、范围隔离和 16 项离线 HIL 测试通过。主仓 `node scripts/driver-inventory.js --check` 通过，见 `review/drivers.log` 和 `review/main-check.log`。补齐副本漏复制的浏览器套件后，`review/coverage2.log` 登记 66 文件、69 组、2,532 个用例和 58 个关键契约，`review/doc.log` 核对 FastBee-doc 引用 57/57。旧收据与基线归档在 `previous/`。
- L3～L5 均为 0。P4 未生成可发布镜像，未确认实物修订、上电时序、SDIO、图像采集与编码、推理、面板色序、触摸、功耗或运行内存。未操作设备，未验收业务闭环和长稳。若输入变化，按触及的档案重验。

### P4 证据导入与复核

以上 IDF 命令各自结束后保存真实退出码。JC 状态文件使用 `jc`，幻尔使用 `gc103`、`syntax103`、`person`、`stable-person`。每行写一个 `键=退出码`。最后一项来自独立模型构建前后输入比较。将该模型的 `person-inputs.json`、`person-after.json` 和 `person.log` 放在幻尔状态文件同目录。探针目录须同时包含原始 `inputs.json` 和 `receipt.json`。每次新建目录，保留原始失败记录。

```powershell
node scripts/driver-inventory-p4.js GC2145 $gcStatus $date $gcCommand $componentDir $syntaxDir
node scripts/driver-inventory-p4.js JD9165 $jcStatus $date $jcCommand $jcDir
```

`$date` 用实际执行日期 YYYY-MM-DD，命令参数记录本轮实际调用。导入器检查状态、目标、依赖锁、编译宏、源文件和加载段，输出待复核的 `receipt` 与 `proof`。复核后把后者以 UTF-8、两空格缩进、LF 结尾存入收据的 `log` 路径，把前者合入 [inventory-evidence.json](driver-reliability/inventory-evidence.json)。原始日志保存在本机。重新运行 `node scripts/driver-inventory.js --write`，再持锁执行 `npm run test:drivers`。该入口会校验基线、检查反例并执行离线 HIL 模拟。它不会运行 IDF 构建或接入设备。

## 触控屏补充登记

[两级资源计划第 8 节](two-level-resource-optimization-plan-20261226.md)补充以下 3 项。上文数量和比例保留原验证时点。三个候选均复用 `SCREEN_DISPLAY` 和 `screenPanel`，仅通用 S3 屏幕构建可选，OSPTek 固定板和 P4 专项不计入。各自从 `UNVERIFIED` 开始，原 SPI、RGB 或 GT911 的收据不能授予新增型号等级。未确认采购、实机、业务闭环和长稳。

|登记项与条件|实现、来源与验证重点|主机及目标证据|
|---|---|---|
|CST816D，`FASTBEE_ENABLE_CST816D`|[触摸实现](../src/screen/Cst816dTouchBackend.cpp)配 SPI 屏，核对[芯片资料](https://files.waveshare.com/wiki/common/CST816D_datasheet_En_V1.3.pdf)及[寄存器参考](https://github.com/max22-/cst816d/blob/main/src/cst816d.cpp)。I²C 0x15 需核对 0xA7 读值 0xB6。先仲裁地址，再管理复位与休眠。配 ST7789 或 ILI9341 时显示 SPI 至少 4 MHz。检验按下、移动、抬起、失联取消及退出重入|[test_cst816d_protocol_and_recovery](../test/unit/test_spi_touch_extensions.py)，最终 ELF 核对 `Cst816dTouchBackend::begin`|
|ST7796，`FASTBEE_ENABLE_ST7796`|[SPI 后端](../src/screen/SpiTftDisplayBackend.cpp)限定[ST7796S](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf)原生 320×480、RGB565、BGR 面板、模式 0。无触摸 1～12 MHz，带触摸 8～12 MHz。核对首末像素、方向、共享 SPI、片选与背光收尾。面板初始化差异另验|[test_st7796_windows_and_cleanup](../test/unit/test_spi_touch_extensions.py)，最终 ELF 查 `initializeSt7796` 或对应初始化语句在调用者中的有效代码地址|
|RGB800，`FASTBEE_ENABLE_RGB_800X480`，另需 PSRAM|[RGB 后端](../src/screen/RgbDisplayBackend.cpp)仅接受指定的 800×480 直连 DE 时序，参见[ESP-IDF 5.5.4 示例](https://github.com/espressif/esp-idf/blob/v5.5.4/examples/peripherals/lcd/rgb_panel/main/rgb_lcd_example_main.c#L24-L37)。18 MHz，20 路信号，单帧 768,000 B，另验连续块、内部 RAM 和 DMA。四向按实物复核色序、触摸和撕裂|[test_direct_rgb_profile_rotation_pressure_and_reuse](../test/unit/test_rgb800_backend.py)，须在最终 ELF 的 `RgbDisplayBackend::begin` 找到直连分支的源行和代码地址，仅共享函数符号不计入|

[微雪 S3 7 英寸](https://docs.waveshare.com/ESP32-S3-Touch-LCD-7)使用 CH422G 的 EXIO2、EXIO1 控制背光和触摸复位。[7C-BOX](https://docs.waveshare.net/ESP32-S3-Touch-LCD-7C-BOX/)另需扩展引脚管理面板复位、背光及 VCOM，且容量为 F32R16。直连档案不能替代这两种板级控制。未核对修订、引脚和时序前禁止套用。

新增登记可用 `node scripts/driver-inventory-test.js --catalog` 检查无收据时的资格和负例。该检查不生成验证等级。按上文流程从完整日志、稳定输入摘要和最终应用收集新收据，复核后执行 `node scripts/driver-inventory.js --write` 和 `npm run test:drivers`。旧收据若与当前输入不一致，保留原始记录并按范围复验，不替换旧摘要或下调基线。

## 2026-12-26 第四轮 · 57 项 L3～L5 开台准备

只执行离线准备，不连接设备。证据目录为 `artifacts/driver-reliability/20261226-04/`。本轮不修改固件、设备配置或已批准的收据。沿用上一轮 55 项有应用链接与 2 项 P4 离线探针的结论。未新增 L3、L4、L5 通过记录。

### 到货后按台架逐项核对

- [57 项验收卡](driver-reliability/acceptance.md)来自[逐驱动案例](../scripts/driver-hil-cases.json)，共 13 组台架。卡片逐项列出主件、构建范围、资源、激励、独立观测、故障、业务、长稳及收尾。35 项需单独的 D 动作许可，包含 18 项高风险驱动。余下 22 项仍需分别核准 B 读取、C 配置和 E 故障。用 `node scripts/driver-hil-plan.js --write` 更新验收卡。新增驱动必须同步登记采购映射、案例和对应的测试入口。
- 按[手册](driver-reliability/hil.md)先盘点已持有样品和量具。先做基础 I/O、总线及采样，再做显示、通信和低压隔离输出，最后才安排运动、多板和专板组合。不能仅凭芯片名称决定端口、引脚或镜像。GC2145、JD9165 在有真实应用证据和对应硬件档案前保持阻断。
- `forms/` 按 L3、L4、L5 分目录存放 171 份空表和一份长稳空表。每次从空表新建独立记录。首次运行只允许 A。所有现场步骤和故障分别取得授权、备份和人工协助后才执行。现场报告用[逐步证据预检](../scripts/driver-hil-evidence.js)与[长稳数值检查](driver-reliability/soak.md)。不能用成功入队、回读、画面刷新或模拟测量替代独立物理确认。
- 原矩阵按目标、板级范围和构建配置归组，若只提交布尔检查项和缺失的本地日志，存在混用同构建不同样品证据的风险。本轮加入独立复核包、逐步范围摘要、匹配应用及连续阶段检查。L5 必须重算对应数值文件。工具不会自签收据或改等级，仍须由审核人确认原始凭证、实物和权限。

### 采购准备

[采购明细](driver-reliability/purchase.md)、[工作簿](driver-reliability/purchase.xlsx)和 [CSV](driver-reliability/purchase.csv)统一按 57 项驱动去重。68 种物料均待盘点，确认缺口 0 项。建议先盘点 A 的 17 种，按 B 的 48 种累计方案分批补缺。B 的补齐情景为 49 件，约 1,468.90～4,232.90 元，候选覆盖 42 项。C 仍有 7 项须另核专板或既有探头。预算假设已有适配主板、可借用相应仪表，未计运税及 6 项暂缓物料。

12 项公开标价中，[H02 杜邦线](https://linpro.dfrobot.com.cn/goods-3535.html)、[H07 显示屏](https://linpro.dfrobot.com.cn/goods-2688.html)、[H60 USB 转 TTL](https://mall.dfrobot.com.cn/goods-1119.html)可见商品页标价，另 9 项只依据检索快照。50 项为预算估算，须询价。详见 `purchase/price-review.md`。本次没有下单或联系商家。

### 交付前离线复核

- 持锁隔离副本仅跑新增用例 `node --test test/unit/test_driver_hil_evidence.cjs test/unit/test_driver_hil_soak.cjs`，83 项通过，0 跳过，见 `front01/cases.log`。主机生成 57 份 L5 表，模拟 ADC 演示和独立重读均通过，见 `front01/kit.log`、`demo.log`、`replay.log` 和 `status`。演示的 8、24、72 小时时间戳来自合成数据，未连续运行 104 小时。前后输入清单一致。
- [采购校验器](../scripts/driver-purchase.py)复核三份文件及 11 个工作表。独立采购回归 3 项通过，含 7 个错误变体，见 `front01/purchase.log`。采购准备阶段另有相近的反例核对，不重复计数。
- 后续变更先运行 `node scripts/driver-inventory.js --write` 和验收卡生成命令，同步复核所有视图。CI 的 `npm run test:drivers` 已接入离线 HIL 检查，Python 采购测试由主机测试发现。本轮公共回归与构建留待主协调统一安排，不能将此处定向结果写为公共回归、实物、业务或长期稳定通过。

## 2026-12-26 第五轮 · 复审故障恢复与验收证据

本轮交付方案、脚本、用例和采购表，已做人工静态复审，**待主协调统一测试**。未重新编译、连接设备、写入或采集。原[验证矩阵](driver-reliability/inventory.md)中的 L2 记录保留，55 项有应用链接证据，GC2145、JD9165 各自只有 P4 离线探针。在取得匹配应用和接入许可前，两项均保持阻断。全部 57 项的实物、业务和长期稳定验收仍为 `NOT_RUN`。

### 三个等级的复审结果

|范围|发现的缺口|新的判定与待验反例|
|---|---|---|
|L3 独立实测|容差和参考点可能在测量后修改，受理凭证可能被重复使用|[v2 表单](driver-reliability/hil.md)采集前登记身份、原配置、判据、参考点和许可。分别核受理与实测。检查超次、结果不明、重放、越权输出、超差和回退不一致。|
|L4 业务与故障|解除故障前的缓存、其他实例或旧会话可能被误判为恢复|[57 张卡](driver-reliability/acceptance.md)逐项明确故障、隔离和解除后的验证。记录独立前后事件、旁路失败及恢复耗时。覆盖精确到期、迟到 1 ms、恢复后再中断、无效值冒零和采样跨重启。|
|L5 长稳|新会话可能复用旧材料，摘要计数可能掩盖缺样或业务停滞|[长稳预检](driver-reliability/soak.md)比对三段观察和独立故障窗口，核监测进程、时钟、D6、业务事件时间、队列和来源。阻止采集后修改协议、队列、采样、菜单和恢复时限。|
|登记与复核|不同阶段或不同用途重复使用同一个摘要|按 L3、L4、L5 顺序验同一份已审材料和匹配应用，复算预检及 L5 原始数值文件，要求独立审核记录。脚本不能判断实物动作、授权单和原始日志的真伪。|

生成材料在 `artifacts/driver-reliability/20261226-05/`。归档 `fastbee-hil-forms-v2.zip` 按驱动提供 L3、L4、L5 共 171 张空表，另含长稳模板、索引和说明。旧版记录与第四轮模拟输出单独保留，不得将旧结果套用到本次输入。仅生成卡片和表单不构成测试通过。

### 减少重复采购

[采购清单](driver-reliability/purchase.md)和[预算工作簿](driver-reliability/purchase.xlsx)分别计入自有、已借入和套件随附数量，分开显示确认缺口与待确认上限。H51 共用屏和触控，H54 只在 H53 同版套件确含触控并留有依据时抵扣。68 种均待盘点，6 种暂缓。B 方案覆盖 42 项，全部补齐估算 1,468.90～4,232.90 元。假设 H04、H64、H22、H67 可无偿借用，剩余 45 件估算 1,033.90～2,482.90 元。另需借用 H30 逻辑分析仪或等效设备，未计运税，未采购。沿用第四轮价格来源，实际询价另核。

### 本批统一测试范围

待主协调按冻结输入持锁执行 `npm run test:drivers`（含卡片一致性、只读模拟、证据和长稳反例）、Python 主机发现 `test_driver_hil*.py`、`python -B scripts/driver-purchase.py`、覆盖登记、文本和链接复核。额外演示仅使用全新目录和 ADC 模拟夹具，核对预检报告及 `NOT_RUN` 边界。旧收据若因其他专项变更失效，先核对输入差异并按影响复验。

## 第六轮离线复验

2026-12-26 23:33（北京时间）主协调仍在收集输入，统一测试未启动。此次只核对现有日志、脚本及输入摘要，未启动测试、编译或设备操作。历史 [57 项矩阵](driver-reliability/inventory.md)的 L2 保留在原输入范围。**当前工作区 57 项均待重新核验，L3、L4、L5 均为 `NOT_RUN`。**

05 会话 23:03 的 99 项通过仅覆盖旧版。07 会话 26j 的 `gate1/drivers.log` 显示命令在收据输入校验时退出 1，后续测试没有执行。该快照和本版不同。下表另取主仓 23:33 的文件，按登记表的路径排序、LF 正规化及 SHA-256 规则分别计算。7 组都包含已变化的 `include/core/FeatureFlags.h`。差异文件数以 05 当时的 296 项文件清单为参照，包含这一公共头文件。

|登记范围|驱动数|差异文件数|登记摘要前缀|本轮输入前缀|本轮需要的证据|
|---|---:|---:|---|---|---|
|主机常规|55|9|f0749fb8|4bf6ce0c|含显示后端和触摸夹具的新完整日志|
|主机 P4|2|2|7f8e51fd|1f0477d2|相机、JC 场景及共享 SPI 后端|
|ESP32 F8R8 通用|44|1|cfa51b52|1ed1b1b8|同输入应用和 ELF|
|S3 F16R8 通用|51|4|81ffa0bb|861e3b68|重核 RGB、SPI、ScreenRuntime 和应用|
|S3 F16R8 OSPTek|3|2|cb836c35|efe9bc39|核专板配置、ScreenRuntime 与独立镜像|
|P4+C5 GC2145|1|1|cecaf959|b391cc2c|相机组件 ELF 和对照|
|P4+C6 JD9165|1|4|dda8177a|eb396711|JC 临时应用及显示、音频差分|

各组驱动有重叠，不累加。输入变化不等于功能失败。原登记、基线和探针文件未改动。完整清单与逐项映射见本地 `artifacts/driver-reliability/20261226-06/receipt-inputs.json` 和 `matrix.json`，仅描述这次采样，主协调冻结时重新取数。

### 本轮修复及统一测试顺序

- 收据入口一次列出全部摘要失配的日志。主机收据拒收多次运行拼接、明细计数与成功或跳过汇总不符的日志。保留单独有效方法的准入规则。
- L5 在采集前拒绝必然超过 25,000 条的样本密度或业务静默约束，部分出队不允许抹去旧任务的滞留时间。见[长稳说明](driver-reliability/soak.md)。
- 六张采购联动分表按物料编号复核金额、确认缺口、剩余数量和状态。说明中的电气、接线及资料链接需与 CSV 一致。
- `npm run test:drivers` 按顺序短路。如首步阻断，主协调可在同一冻结输入上持锁单独执行尚未运行的 `node scripts/driver-inventory-test.js`、`npm run test:hardware:offline`，并由主机回归发现 `test_driver_hil*.py`。保留各自退出码和日志，不把后两项成功视为总门禁通过。收据按实际差异复验并审核后再生成新等级。

## 第七轮收据复验

2026-12-26 23:40，当前批次收尾，统一验收待主协调安排。本轮未运行测试或构建。已生成 `artifacts/driver-reliability/20261226-07/recheck-plan.json`。7 组均为 `RETEST_REQUIRED`，覆盖 57 项。逐驱动列明主机方法及收据归属，不累加交叉覆盖。原 [验证矩阵](driver-reliability/inventory.md) 保留登记等级和审批记录，不据此判定现版通过。L3～L5 继续为 `NOT_RUN`。

- 主协调冻结前后分别用 `node scripts/driver-inventory.js --recheck-plan` 保存只读计划。`registeredInputSha256` 与 `observedInputSha256` 使用旧收据路径集，`requiredInputSha256` 包含新增依赖。`rawSha256` 是本次列明文件的原始摘要，不能替代全部构建输入、工具链记录或实跑日志。即使摘要相同也只是 `REVIEW_REQUIRED`。
- 主机两组需分别覆盖 55 和 2 项。GC2145 新增 PsRtp 及 UDP、注册和会话等 9 个协议头文件，P4 主机组由 46 个输入增至 55 个。快照合并时同路径摘要冲突须停止。P4 的两份 ELF 探针与主机模拟仍独立。
- 应用三组新候选沿用原 `--receipt` 入口。由同次持锁的构建过程在前后输入一致、退出成功时写入状态文件。除原有 `<键>=0` 和 `stable-<键>=0`，再各写一次 `inputs-<键>=原始输入JSON的SHA256`、`elf-<键>=firmware.elf的SHA256`、`bin-<键>=firmware.bin的SHA256`。使用小写十六进制，键取目标名，OSPTek 取 `osptek-touch-lcd-4-pro`。缺失绑定只可检查产物，禁止事后补写旧状态。原已批准的历史文件不回填。
- 总门禁遇过期收据时，`node scripts/driver-inventory-test.js --controls` 可单独覆盖主机、应用及历史 P4 材料的反例，`npm run test:hardware:offline` 负责离线 HIL。默认完整入口仍核验全部收据和基线。两条独立结果均不替代总门禁。

### 12 月 27 日第七轮统一验收结果

本轮 [57 项驱动矩阵](driver-reliability/inventory.md)已使用同批离线证据更新。主机模拟一次运行 766 项，按驱动归属核对 55 项常规与 2 项 P4 的 127 个必需方法。首次收据检查因状态记录换行编码失败，已按原退出码和输入重新解析，不拼接测试日志。

| 目标范围 | 材料 | 本轮结论 |
| --- | --- | --- |
| 通用 ESP32 F8R8、S3 F16R8 | 实际应用 ELF 及镜像、输入与符号 | 分别 44、51 项，重合项按驱动去重 |
| OSPTek 4 Pro r2627 | 专板档案、应用及独立链接清单 | 3 项，未写入设备。旧版启动异常保留 |
| P4+C5 GC2145 | 修订假设 103，启用和禁用组件对照、语法与独立模型链接 | 仅离线探针，未采集或推理 |
| P4+C6 JD9165 | 修订假设 301，显示加音频、仅显示、两者关闭 | 仅临时应用探针，未确认实屏首帧 |

合计 55 项有应用链接，2 项有独立探针，57 项达到离线 L2。未修改 `inventory-baseline.json`。2026-12-27 12:29 生成矩阵后持锁执行一次 `npm run test:drivers`，退出 0，含 175 项离线 HIL 测试全部通过。主机、链接和探针范围不相加。57 项的实物、业务与长稳均为 `NOT_RUN`。

本机核验目录为 `artifacts/coordination-20261226-2233/acceptance-20261227-0814/`。原始命令与输入、旧收据和本轮摘要见 `review-drivers/`，分组材料见 `driver-host.log`、`build-*-driver.log`、`review-gc.log` 和 `review-jc.log`，总门禁见 `drivers-final.result.json`。按 13 类台架整理的实物缺口在 `review-11/field-gaps.md`。涉及动作的 35 项仍需按场次核对授权、目标和独立观测证据。

### 12 月 29 日合流输入的七组离线复验

[驱动矩阵](driver-reliability/inventory.md)及[七组收据](driver-reliability/inventory-evidence.json)按各组实际输入登记。会话 B 完成两组主机、三组应用和两个 P4 临时探针，A 核对每组输入、日志与五份链接清单，接收八份文件，沿用原基线。ESP32 F8R8 链接 44 项，S3 F16R8 链接 51 项，专板 3 项，合计去重 55 类。另有两类只到离线探针，合计 57 类达到 L2。

本机交接凭据为 `artifacts/driver-reliability/dr00-2242/d3849f07039c793a48e6/gate-pass.json`，摘要前缀 `7be686bf0f92`。隔离候选的驱动检查退出 0，其中离线 HIL 用例 175 项全过。各组收据已回到待人工复核状态，不再缺少绑定。实物、业务及长期稳定的通过数均为 0。

### 12 月 30 日专板与采集代码合流后的七组复验

输入 `39d23ff2f204` 对应的[七组收据](driver-reliability/inventory-evidence.json)已全部更新。补齐两份 ADS1115 样例及锁定的离线浏览器和脚本依赖后，主机复验实际运行 128 个方法，含一个额外成对故障回归。ESP32 F8R8、S3 F16R8 的双链收据均已核对，链接取证使用同次 PIO 应用及 ELF，分别覆盖 44、51 项。OSPTek 专板另有 3 项。GC2145、JD9165 保留为离线探针，未纳入通用发布。

候选验证（原路径 `../artifacts/coordination-20261226-2233/split-20261227-2256/A-2306/after-r8-2041/driver-selection.json`）的 175 项离线 HIL 全部通过。主仓复核（原路径 `../artifacts/coordination-20261226-2233/split-20261227-2256/A-2306/after-r8-2041/driver-main/review.json`）确认 7 组无缺失绑定，保留原基线。两个主机组共用一份本机日志，独立复核时需同时保留该日志和 `links/`内的五份记录。去重后 55 类完成实编，2 类只有探针，57 类达到 L2，L3 至 L5 均未确认。
