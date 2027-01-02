# 在线烧录与硬件 AI 初始化成功率验收

本文定义“在线烧录 → 启动 → 配网 → AI 配对 → 配置草案 → 应用回读 → 业务 observed”的成功率口径。构建、离线浏览器、单次 API 成功和历史报告均不等于真实首次成功率。

## 统计口径

每次 `run` 必须从同一发布候选的全新出厂状态开始，固定设备身份、硬件档案及 revision、固件/Web/后端摘要和预期业务。不得在一轮中修改代码或重新部署后，仍把该轮算作首次成功。

- `firstPass`：无开发者干预、未改用备用通道、最终满足端到端证据的 run 比例。同一 run 内自动 UNKNOWN 只读恢复仍属首次成功；AP 回退成功不计入首次成功分子。
- `eventualPass`：最终满足端到端证据的全部 run 比例；开发者修代码、重部署或 AP 回退后的成功只计入此项及对应降级指标。
- `fallbackUsed`：使用 AP 回退的 run 数量及其端到端成功数，与首次成功分开报告。
- `stages`：分别报告 `flash/boot/provision/pair/plan/preflight/apply/readback/observed` 的 `success/attempted`，不能用一个阶段代替整个链路。
- 端到端成功要求所有阶段成功，且 APPLY `persisted=true`、独立 READBACK 阶段 `readback=true`、业务 `observed=true`。`accepted`、按钮响应、配对码生成和串口写入均不等于完成。
- `physicalConfirmed` 是独立的现场实物证据，不从 `observed` 推导；没有有效 `observed` 却声称 `physicalConfirmed=true` 的输入直接拒绝。
- 样本不足时只报告 `x/n` 和 `NOT_RUN`，不显示推断百分比，不宣称达标。

## 建议验收目标

- 总计至少 30 次全新端到端 run，首次成功率目标 `≥90%`。
- 每个代表组合至少 10 次，组合首次成功率目标 `≥80%`。
- 首轮组合：C3 DHT11+OLED、S3 ECM50 只读采集、触控屏 SHT30。其他组合仅按实际证据增加，一台 S3 的结果不能外推到其他芯片、Flash/PSRAM 或子设备。
- 串口主路径和 AP 回退分别记录；错误 WiFi、串口占用、hello 超时和 UNKNOWN 恢复单独覆盖，但不通过删除失败 run 改善比例。

## 非秘密输入与报告

原始输入只包含 `runId/profileId/revision/developerIntervention/stages`、阶段状态、安全错误码和时间，以及候选摘要。禁止 WiFi 密码、配对码、token、模型 Key、设备账号、自由文本日志或其他秘密字段。

```bash
node scripts/report-onboarding-funnel.js \
  --input=artifacts/onboarding-success-YYYYMMDD/runs.json \
  --output=artifacts/onboarding-success-YYYYMMDD/summary.json
```

统计器拒绝未知阶段、重复 runId 阶段、空分母、未知字段、非法错误码和伪造实物证据。`test/fixtures/onboarding-funnel/runs.example.json` 仅为 `SYNTHETIC_EXAMPLE`，不得作为真实成功率证据。

每轮验收目录还需保存候选固件/Web/后端摘要、原始非秘密 runs、逐阶段证据及未执行项。真实线上选择、浏览器下载、网页烧录、串口配网、AP 回退、登录、AI handoff、配置回读和业务 observed 分别记录；未执行的项目保持 `NOT_RUN`。

## 2026-11-26 本轮实施与验收记录

- C3 OLED 黑屏已定位为初始化及传感器更新后未实际绘制；已补回归用例并完成修复。OLED 定向测试 28/28、Native 2513/2513、主机单元测试 4892 项通过（2 项跳过），`esp32c3-F4R0` 构建通过。目标 COM4 仅更新应用分区且读回摘要一致，原网络和配置保留，用户已目视确认 OLED 点亮。该修复属于开发者干预，不计入首次成功样本。
- 在线烧录的串口权限申请已移到动态加载烧录程序之前；新增延迟加载用例修复前 RED、修复后 GREEN。真实 Chrome 已取得 `isTrusted=true` 且点击时用户激活有效，不再出现用户手势错误。用户实际选择 COM4 后，首次写入出现串口中止，恢复后确认原应用未变；重试完整写入 4,194,304 字节并自动复位，网页 `flash=PASS`。读回应用区与 OLED 修复镜像一致；启动后的 NVS、LittleFS 配置和启动参数变化不作为整片一致证据。
- 九环境 OLED 修复合并固件已同步到 FastBee-doc 的 FIM 目录，清单与 9 个环境校验通过；当时的 C3 在线镜像已逐字节确认包含 OLED 修复应用。后续 DHT HTTP 修复的九环境合并固件也已重新同步并通过同一清单校验；线上 C3 镜像已与本地 `all-latest` 逐字节摘要核对一致。配网超时修复候选是另一摘要，尚未发布。
- 串口 hello 已返回真实 `ready` 和目标 deviceId。两次 WiFi 试连分别返回 `auth_failed` 与 DHCP 阶段 `TIMEOUT`，串口 `provision=FAIL`。随后仅回写 COM4 先前完整备份的 LittleFS 配置区并保留修复应用，设备恢复原地址上线，记 `fallbackUsed=true`，不计首次配网成功。
- CA 测试账号登录、后台 AI 设备列表及目标 C3 选择成功。随后由用户手动输入配对码完成兑换，在线 AI 已能读取 C3 实际的 DHT11、OLED 和停用 LED 配置，`pair=PASS`。`get_device_status`、`get_device_capabilities`、`list_peripherals` 和 `read_peripheral` 工具链均已执行；一次模型回复出现 `AI_PROVIDER_UNAVAILABLE`，后续外设查询已成功，不能据此判定持续设备离线。
- DHT11 曾返回 `READING_UNAVAILABLE`，但 OLED 已能显示温湿度。定位为 HTTP 路由缺少 `ONE_WIRE` 专用读取分支且未携带采样元数据，并非传感器或路由器故障。已复用 `SensorDriver` 补齐温度、湿度、`valueValid`、`sampledAtMs`、`ageMs` 和 `maxAgeMs`，回归片段 RED→GREEN，Native 2513/2513 与 C3 构建通过，应用分区写入及读回校验成功。真实 API 当前返回温度 13.2°C、湿度 68%，`valueValid=true`，业务 `observed=PASS`；另有一个独立的 `test_sensor_publication` harness 进程崩溃，未据此宣称全部主机套件通过。
- 初始化向导已改为“进度卡片 + 统一操作工作区”，新增顶部“设备已烧录，直接串口配网”入口，单击进入第 2 步并打开串口选择；不需要配网时可单击“已联网，跳过配网”进入第 3 步；AP 回退显示安全错误码并可返回。串口协议在关闭端口时先 `open()` 再检查读写流，修复 `SERIAL_UNAVAILABLE`。上述修改通过类型检查、导航 12/12、串口/交接 29/29、初始化与独立配网浏览器 31 项通过（27 项无 JS 条件跳过）；发布载荷校验通过。
- 硬件配置面板的 `MCP_INVALID_RESPONSE` 已通过页面内诊断抓到真实 HTTP 401 空正文，根因是 30 分钟配对会话过期后，前端把非 2xx 的空/非 JSON 正文误映射为协议响应错误。固件 Web 源码已改为保留 HTTP 状态语义，浏览器用例修复前复现 `MCP_INVALID_RESPONSE` 和过期会话残留，修复后与既有会话用例共 2 项通过；文档站 vendor 已按同步脚本更新，对应 Node 用例同样 RED→GREEN。真实 `list_hardware_profiles` 和后续草案、预检、应用、回读仍待有效配对会话验证，不能由该修复推导通过。
- 串口配网第二次失败的页面错误为 `PROVISION_TIMEOUT`。代码复核确认固件在 `WL_CONNECTED` 但 DHCP 未取到 IP 时提前返回，绕过自身超时；同时开机连接已有 45 秒下限，配网仍用默认 20 秒，而浏览器截止为 45 秒。已将固件配网窗口与开机路径对齐为至少 45 秒、DHCP 等待纳入同一有界检查，浏览器默认截止调整为 60 秒以接收最终帧。新增用例均在修复前失败；修复后 Native 2514/2514、文档站串口配网 8/8、文档站主题及设备 AI 394/394、云端硬件档案与规划器 13/13、AI MCP 浏览器 38/38 通过。候选合并镜像已写入 COM4，整片独立读回后应用区与候选逐字节一致；NVS 和 LittleFS 因启动写入而与出厂镜像不同，未把整片摘要不一致误判为应用失败。真实串口重试又暴露成功帧顺序问题：日志已出现 `STA connected` 和有效 IP，串口服务却因 APSTA 已连接不再满足请求准入而提前返回 `TIMEOUT`。已将 APSTA 场景加入 harness（修复前 RED、修复后 GREEN），优先发送 CONNECTED 状态，Native 2514/2514 通过。应用分区更新及写入校验已通过。为继续其他验证，已从本轮完整备份恢复原启动环境并保留修复应用，设备原地址恢复可达（受保护接口返回 401），记 `fallbackUsed=true`。自动交接仍为 `NOT_RUN`，不能据此宣称首次配网已恢复。
- FastBee-Arduino 最终九环境固件及 LittleFS 构建、产物校验全部通过，包含 DHCP 与串口成功帧修复；FIM 九镜像同步和 WP-95 校验通过。这是构建证据，不代表九种硬件均已实机验收。
- 后端 JDK 21 全 reactor `mvn clean verify` 为 `BUILD SUCCESS`。FastBee-doc 类型检查及构建通过；内容测试 544/545 通过，唯一失败为既有视频监控文档 `docEditor` 元数据。完整 Chromium 为 187 通过、2 失败、3 跳过，失败位于既有 Ask AI 加载提示和协议手册锚点 URL；本次烧录与初始化向导定向套件为 31 通过、1 跳过。上述既有失败均与串口修复无关，不能据此宣称文档站全量通过。文档站命令使用本机 Node.js 20.11.0，低于项目要求的 22.12，结果不代替合规工具链验收。
- 2026-11-26 最终候选使用 Node.js 22.12.0 完成 FastBee-doc 类型检查和正式构建，发布载荷 89 文件校验通过；中英文独立串口配网页均已生成，源 FIM 目录与最终 `dist/device/fim` 的九环境清单分别通过 WP-95 校验。Nginx 门禁 23/23、视觉门禁 125 通过（5 跳过）；SEO 仍被同一批既有业务文档 `docEditor` 元数据阻断。全量 Chromium 为 283 通过、1 失败、110 跳过，唯一失败是既有协议手册锚点 URL；本次初始化与独立配网定向用例为 31 通过、27 个无 JS 条件跳过。StorageGuard 脚本在本机不存在，未能执行其状态检查；已只读确认构建目标盘剩余空间约 41 GiB。
- 新版四菜单、独立串口配网页和跳过配网已在线生效；线上 manifest 含 9 个正式环境，C3 合并固件已实际下载，SHA-256 与本地 `dist/firmware/all-latest/fastbee-esp32c3-F4R0.bin` 完全一致（`65695ed22b852ba2857caaa40fc47c1c71b6e3af047fcab10b5c8e6e24a81919`）。生产页面与下载证据已留存，其他环境的实际下载及硬件烧录仍按各自证据验收。
- 真实自动 AI 交接的失败根因已定位为设备实际加载 `ai.js?v=20261122-0156-360ed6e1`，该文件不含 handoff 实现，而非配对码或云端拒绝。完成全 Flash 备份、MAC/芯片/分区/app0 预检后，仅更新 `www/` 并保留 12 个非 Web 文件；`artifacts/onboarding-success-20261126/c3-handoff-web-r1/write-report.json` 记录 `written=true`、`verified=true`、`applicationWritten=false`，bootloader、NVS、otadata 和现场配置保留。新加载 `ai.js?v=20261126-1838-8ea48389` 包含交接实现，配对码登记后设备页明确显示“已发送”并切断 opener；向导探针收到目标 origin/deviceId 的合法消息，状态进入“已连接”，自动 handoff 和 pair 记 `PASS`。
- 真实 `list_hardware_profiles` 随后返回 `Unknown tool: invalid_tool_name`。现有 `docker/java/license-server.jar` 的嵌套 MCP 模块不含硬件档案实现，而当前完整 `target` 单 jar 已包含；硬件档案与规划器定向测试 13/13 通过，部署副本已同步且两个必需 class 复核存在。用户完成生产后端部署后，真实档案读取已恢复，可列出 DHT11、SSD1306、SHT30 和 Modbus 驱动。
- 首次真实 `plan_hardware_configuration` 返回 `INVALID_ARGUMENT`，定位为 FastBee-doc 前端把 `slots/defaultBindings` 附加字段发给后端，而后端 `BOARD_FIELDS` 仅接受 `profileId/revision/confirmed/bindings`。新增契约断言后，离线用例修复前明确收到 `defaultBindings/slots` 并失败；前端已改为自定义板返回空 `bindings`、档案板映射 `defaultBindings` 到 `bindings`。Node.js 22.12 正式构建及发布载荷 89 文件通过，定向契约用例修复后为 1 通过、1 个无 JS 条件跳过；线上前端部署与真实规划复测仍为 `NOT_RUN`，不能提前记 APPLY 成功。
- 字段修复上线后，真实请求继续暴露两个独立问题：`selectIntent` 切换类型时累积旧意图，以及 `DeviceReuseContextService` 向外设列表传入超限 `limit=200`。意图已改为单条目替换，回归 5/5 且正式构建完成；分页已改为 100，新增 `DeviceReuseContextServiceTest` 后相关后端测试 14/14 通过。`clean package` 已验证嵌套 class 与修复源码一致，部署 jar SHA-256 为 `1e4a131376531aaff21d17a6f496d70c5d81b3d555bfc841941b381a37155c1a`。前端单意图版本和后端新版本均需部署后才能复测，真实 APPLY 仍为 `NOT_RUN`。
- 后续真实规划还复现 `PIN_CONFLICT`：已有同名外设不能复用原引脚。规划器已改为只豁免 `existingItemPins` 中属于当前实例的引脚，其他占用仍拒绝；新增同名更新回归后，相关后端测试 15/15 通过。最新部署 jar SHA-256 为 `3f88f87f6516e7d501bb626cb58b6dc41c3a33181ec267ffeb52e619daa018ef`，且已核对嵌套 `HardwareConfigurationPlanner.class` 与当前构建一致。生产部署及真实 APPLY 尚待完成。
- 首轮全新首次配网已实际执行：线上同款 C3 合并固件写入及哈希校验通过，串口返回真实 `ready` 和 `connecting`，最终为 `auth_failed`，故 `flash=PASS`、`boot=PASS`、`provision=FAIL`，不计首次成功。现场扫描仅见一个 WPA2 同名 AP，备份中的凭据未脱敏且格式正确；恢复完整现场镜像后 `verify-flash` 通过，原地址健康检查恢复 200，证明原配置可用。该恢复属于 `fallbackUsed=true`，不与失败 run 拼接为成功。
- 第二轮仅把烧录后请求延迟从 5 秒改为 20 秒，结果仍为 `auth_failed`，排除单纯启动延迟。第三轮仅在临时镜像中把默认 AP 信道从 1 改为现场信道 11，结果变为 `TIMEOUT`，仍未取得有效 IP，不能证明信道是根因，也未据此加入 APSTA 候选扫描或重试逻辑。三种实机结果均保留，首次串口配网根因仍未闭环，不能宣称已修复。第三轮后再次恢复完整现场镜像并通过 `verify-flash` 和原地址健康检查 200。
- 本轮没有形成符合上述口径的固定候选全新 run；30 次真实首次成功率验收仍为 `NOT_RUN`，当前不能给出真实首次成功率百分比。
- 2026-11-27 会话到期续测中，向导仍显示“已连接”，但实际工具调用返回 `MCP_UNAUTHENTICATED`，说明页面连接状态与真实鉴权状态存在同步缺口。自动交接续期未建立新会话；多次自动化手动配对均返回配对码无效，其中已确认异步剪贴板写入失败、自动化字段错填及旧窗口引用不可靠。随后改用全新在线助手页面和设备页持有的直接窗口引用，在当前页面内完成配对码交接，页面进入“连接正常”，`get_device_capabilities` 成功，`pair=PASS`；这证明云端配对服务可用，但旧向导状态同步与续期交接仍需改进。
- 真实规划最初以假定实例 `oled_1` 请求并返回 `PIN_CONFLICT`；独立读取当前外设后确认实际 OLED ID 为 `oled`，DHT11 为 `dht11_1`，停用 LED 使用 GPIO8。改用真实 ID 后进入推荐阶段并返回 `INVALID_ARGUMENT / AI_INVALID_REQUEST`。根因是 `HardwareProfileService` 向推荐服务传入类型化 `List<Item>`，而推荐入口只接受 `List<Map>`，导致所有成功规划都在内部类型边界失败。新增真实推荐入口回归后，测试在修复前以同一错误失败；最小修改为推荐入口直接接受既有类型化 `Item`，外部 JSON 契约不变。相关推荐、硬件档案、规划器和复用上下文测试共 19/19 通过；随后完整 Java 21 reactor `mvn clean verify` 的 9 个模块均 `SUCCESS`。新部署 Jar 已同步到 `D:/project/gitlab/fastbee-admin/docker/java/license-server.jar`，SHA-256 为 `91645e0a2636894afdaabe27b8f0f7018b2c39cb6e68b9f69a1d1d3ae91d8023`，嵌套 `AiConfigurationRecommendationService.class` 与本次构建 class 逐字节一致；生产部署和真实草案复测仍待完成。
- 当前 C3 本地 API 两次独立读取均返回 HTTP 200、`valueValid=true`：温度均为 13.0°C，湿度分别为 71% 和 68%，`sampledAtMs` 持续前进且 `ageMs=36`。这证明现有配置的业务 `observed=PASS`，但不代表新草案已 APPLY；OLED 本轮新的 `physicalConfirmed` 仍不单独推导。
- 用户已明确当前只连接一台 ESP32-C3（DHT11 GPIO10、SSD1306 GPIO5/6），本轮其他硬件组合标记为不适用并跳过，不再要求额外设备。
- 类型修复 Jar 准备完成后再次以有效在线会话调用真实 `plan_hardware_configuration`，生产环境仍返回 `INVALID_ARGUMENT / AI_INVALID_REQUEST`，与部署前行为一致。仓库检查未发现既有远程部署入口或可用部署授权，因此本次不能确认修复已经上线，真实 `preview/preflight/APPLY/readback` 继续标记 `NOT_RUN` 并按要求跳过该外部阻塞；不得以本地 19/19 测试或完整构建成功代替生产验收。
- 用户报告完成部署后，生产规划仍返回相同的 `INVALID_ARGUMENT / AI_INVALID_REQUEST`；但本地以真实 `HardwareProfileService + AiConfigurationRecommendationService` 组成的完整调用链已能生成草案，说明生产后端并未运行到本次类型修复。另确认 DHT11 档案把实际 `ONE_WIRE=44` 错写为通用类型 38：新增断言修复前得到 38、修正后得到 44，完整链路和相关测试共 20/20 通过。包含该契约修正的新 Jar 需要重新构建和部署，上一版 Jar 不再作为最终候选。随后完整 Java 21 reactor `mvn clean verify` 的 9 个模块均 `SUCCESS`，最终部署 Jar 已同步到 `D:/project/gitlab/fastbee-admin/docker/java/license-server.jar`，SHA-256 为 `2984bf894b1bce2757b09c8618174ed6fd188315bd7ee07a1b8968daf0903551`；嵌套修复 class 与 DHT11 档案均与本次构建输入逐字节一致。生产部署及后续真实 APPLY 仍待完成。
- 针对“会话已失效但页面仍显示已连接”，新增硬件工具 401 浏览器回归并在修复前稳定复现。`callHardwareTool` 现已在鉴权失败时关闭硬件面板、回到配对页、显示登录过期并调用既有 `runtime.logout()` 清除失效会话。Node.js 22.12 类型检查和 lint 通过；首次 300 秒命令超时后，完整不限时 `pnpm docs:build` 成功，发布载荷 89 文件校验通过。正式产物上的完整 `device-assistant` 浏览器套件为 39 通过、39 个无 JS 条件跳过；相关 Node、Nginx 和跨仓契约回归也通过。文档站部署后，过期会话的线上页面已不再显示“已连接”，目标 UI 行为复核通过；其他线上流程仍按各自证据验收。
- 更换现场网络后，目标 C3 的旧 IP 不可达。串口配网出现 `HELLO_TIMEOUT`，日志和启动代码共同确认：配置以 STA 启动时 `FastBeeFramework` 只在“启动配置为 AP”时创建串口服务，设备后续回退 AP 却没有服务，因此请求未进入 WiFi 写入阶段。新增 STA 回退场景回归，修复前因 AP 条件失败、修复后通过；串口服务现对存在网络管理器的配置统一初始化，实际请求准入仍由 AP/APSTA 未连接状态限制。继续实测发现 `allowed()` 同时排除纯 STA 未连接状态，导致启动服务后仍无法接收换网请求；已补该精确场景 harness 并 RED→GREEN，现允许 STA/AP/APSTA 在未连接时配网，已连接状态仍拒绝。随后直接配网返回 `invalid_state`，确认 `NetworkManager::beginWifiProvisioning` 的准入也未包含纯 STA 未连接；同步补齐网络层与镜像用例后通过，现为 Native 2515/2515。首次固件构建在 LTO 链接阶段超过命令上限，随后仅续跑 C3 构建，真实写入与新 SSID 配网结果另记。
- 2026-11-27 已通过当前 Chrome 从线上地址逐一实际下载全部 9 个合并固件，均返回 HTTP 200，文件大小和浏览器计算的 SHA-256 与本地 `dist/firmware/all-latest/manifest.json` 完全一致。证据为 `artifacts/onboarding-success-20261127/fim-download-verification.json`；这只是全部发布环境的下载完整性证据，其他芯片和硬件组合的烧录、配网、AI 配置及实物验收仍为 `NOT_RUN`。

### 2026-11-27 C3 断点续验记录

- 本轮从既有断点继续，没有重新烧录或重复配网。重新计算当前 `dist/firmware/esp32c3-F4R0/firmware.bin` 的 SHA-256 为 `abf72f5201636eda37554ddc0579b68c0163eb74ca14d4382278279bd566ac1e`。既有最终写入日志 `artifacts/onboarding-success-20261127/c3-serial-sta-fallback/race-fix-write-verify.log` 记录 COM4、目标 MAC、3331760 字节应用区写入以及 `Verification successful (digest matched)`；LittleFS 和现场配置保留。
- 串口终态竞态的最终根因是 WiFi 已关联但 `NetworkManager` 尚未完成保存时，`SerialProvisioningService` 错误输出大写 `TIMEOUT` 并停止。`test/unit/cpp/serial_provisioning_harness.cpp` 已按 RED→GREEN 覆盖，最终完整 Native 为 2515/2515；这些是本轮接续的已完成事项，没有重复执行。最终干净重启后的真实结果为 `state=connected`、目标 deviceId 和现场地址，证据为 `artifacts/onboarding-success-20261127/c3-serial-sta-fallback/provision-result.json`；随后独立发现命中目标 MAC，HTTP 401 证明受保护设备可达。该续验不并入固定候选 30 次首次成功率样本。
- 双标签页 Playwright 已按真实入口先登录设备根页、切换 `AppState.changePage('ai')`、展开“连接配置”，再保持独立设备页连接器 `paired/running/backgroundAllowed=true`。生产 `plan_hardware_configuration` 已不再返回此前的 `INVALID_ARGUMENT / AI_INVALID_REQUEST`，并返回真实 draftId；`artifacts/onboarding-success-20261127/c3-ai-apply-r5/plan.json` 保存了与指定 board、OLED `oled`、DHT11 `dht11_1` 和唯一 `sample_and_display` 意图完全一致的请求。结果只有 `peripherals` 两项和 `periphExec` 一项，DHT11 `type=44`，没有 LED、GPIO8 输出或其他分节，证明生产类型边界和 DHT11 档案修复已实际生效。
- 生产页面随后暴露独立前端缺口：硬件面板规划后直接预览，没有先调用 `validate_configuration_draft`，而预览只接受已通过设备预检的 `READY` 草案。FastBee-doc 已在 `hardwareProfilePanel.ts` 补上同一受信工具预检，不新增写入通道；现有单元测试修改前以 `1 !== 2` 失败、修改后 5/5 通过，Node.js 22.12 类型检查与正式构建通过，发布载荷 89 文件校验通过。定向浏览器复跑为 2 通过、2 个无 JS 条件跳过，覆盖硬件配置向导和键盘确认；误展开的完整套件为 282 通过、3 失败、111 跳过，其中键盘用例的页面加载超时在定向复跑中恢复，剩余协议锚点和泰文页面加载超时未修复，不宣称全量浏览器通过。该修复尚未部署，生产无干预预览仍不能判通过。
- 为定位后续设备边界，验收脚本额外执行了同一真实 `validate_configuration_draft`，明确记录为开发者干预，不计首次成功。设备真实 `/api/mcp/config/preflight` 返回 HTTP 409、`PREFLIGHT_FAILED / MIGRATION_MEMORY_PRESSURE`，见 `artifacts/onboarding-success-20261127/c3-ai-apply-r8/device-preflight-response.json` 和 `validation.json`。因此规范差异预览未生成，预览差异核对、真实卡片“确认应用草案”、云端“确认执行”、APPLY、operationId 和 `get_configuration_operation` 全部保持 `NOT_RUN`；没有自动重试写入、回滚、重烧或规避资源准入。
- 阻塞后另行完成纯只读续验，证据位于 `artifacts/onboarding-success-20261127/c3-readonly-r1/`。独立 `get_device_config_section` 回读 `peripherals` 和 `periphExec`，全局 revision 均为 `7c83e4679deda126a0f0341a8d1e0aeacda0fdcd7007cd3dd3981cba31877261`；原 DHT11/OLED 配置仍在，停用 LED 未改动，`periphExec.rules=[]`，说明新规则未持久化。等待 12 秒后 `read_peripheral(dht11_1)` 返回 `valueValid=true`、温度 20.4°C、湿度 56%RH、`sampledAtMs=3433035`、`ageMs=36`；前后 `get_device_capabilities` 均成功且连接器保持运行。这只是**原配置** `readback=true/observed=true`，新草案仍为 `accepted=false/persisted=false/readback=false/observed=false`，且均未进入 APPLY；新 OLED 画面没有用户目视确认，`physicalConfirmed=false/NOT_RUN`。

- 继续追踪 `MIGRATION_MEMORY_PRESSURE` 后，轻量探针确认目标 MAC 不变，正常 Web/AI 运行态 DRAM 仅约 32.5 KB、最大块约 14.8 KB；完整系统信息请求期间更低。一次既有用户重启接口恢复后，MAC 和全局 revision 均保留，但登录页加载期间仍只有约 27.8 KB，因此没有反复重启。证据为 `c3-memory-diagnostic-r1/`、`c3-memory-diagnostic-r3/` 和 `c3-restart-recovery-r1/`。
- 为保留既有 32 KB 迁移安全预留，`ManagedConfigApplyService` 现复用 `PeriphExecManager` 的既有内存降级接口，在迁移图校验期间暂时释放常驻执行 worker 栈，结束后恢复；用户规则和功能启用项不变，挂起失败仍按原准入失败关闭。新增源码契约先 RED、后 GREEN，相关套件 40/40、完整 Native 2515/2515、C3 应用/LittleFS/产物校验通过。新应用为 3331888 字节，SHA-256 `65f69b6cd5bae8c08ea0f1060ea6f1047f9af2ffb9580e4260db66748a3b7ddc`，构建证据为 `c3-worker-budget-build.json`；这不代替实机预检/APPLY 结果。

- 新应用的首次写入流程在 460800 波特率完整 Flash 备份约 1.3% 处发生串口数据长度错误，目标 MAC 已核对，应用写入尚未开始；部分备份和失败日志均保留。随后仅从备份失败步骤改用 115200 波特率和新备份文件续跑，不重复旧构建或抹除失败证据。该阶段结果以 `c3-worker-budget-flash-r1/` 的最终写入、校验日志为准。

- 实机续测表明仅释放 worker 仍不足，安全串口日志把失败精确定位到外设候选 `2-0.bin` 的首个 JSON 内存池分配阶段；另有 MQTT 运行态断开/恢复干预，确认原连接本就不存在且客户端已恢复，预检仍未通过，未把 MQTT 当成根因。随后以 36,500 字节初始 DRAM 和相同外设候选建立分配器用例：默认 256 槽池无法保留 32 KB，64 槽池通过；C3 目标因此固定 `ARDUINOJSON_POOL_CAPACITY=64`，其他芯片不变。临时 `MIGRATIONDBG` 日志已删除，最终实机结果另以 r13 及后续证据为准。

- 64 槽固件的直接只读预检仍返回 `MIGRATION_MEMORY_PRESSURE`，64 槽与 MQTT 运行态释放的组合也未通过；MQTT 已恢复，未继续调整池大小或安全阈值。云端 r13–r17 另出现有界配对初始化/规划超时，均保存安全错误且没有 APPLY，不能误记为固件预检成功或设备写入。
- 最终实现改为 `PeripheralManager::prepareConfigurationImportFile` 逐外设流式解析：不再构造完整外设候选 JSON 文档，每条仍复用 `parsePersistedPeripheral`、字段保持检查、关系检查和资源规划器。契约 40/40、分配器用例、Native 2515/2515、C3 应用/LittleFS/产物校验通过。候选应用 3334848 字节，SHA-256 `75010fd8af476d362e398a52dfd38c67c90579c538192a1e54475c966af831af`，见 `c3-streaming-peripheral-build.json`。
- 流式候选在 COM4 恢复后已核对目标 USB 序列号/MAC，3334848 字节应用区写入成功，`verify-flash` 为 `Verification successful (digest matched)`，现场 LittleFS/NVS 未写入。随后设备进入 AP 回退，原地址不可达；串口恢复收到真实 `ready`，但网络试连终态为 `failed/ssid_not_found`。电脑同期 WLAN 扫描也没有该现场 SSID，因此不是密码错误。当前真实预检、预览、APPLY、operation、新草案回读/observed 和 OLED `physicalConfirmed` 均为 `NOT_RUN`；必须先恢复现场无线覆盖，再从直接只读预检继续，不需要重新构建或烧录候选应用。证据为 `c3-streaming-peripheral-flash-r2/` 与 `c3-serial-recovery-r1.json`。

- 现场网络缺失后的有界恢复监测继续运行约 600 秒，仍未观察到目标设备上线，终态为 `TIMEOUT`，证据为 `c3-network-recovery-monitor.json`。自动监测已停止，不以等待代替外部依赖恢复。

- 2026-11-29 用户明确授权改用新现场 WiFi。目标 C3 经串口返回 `connected`、正确 deviceId 和地址 `192.168.1.33`；电脑加入同一网络后实测 HTTP 200，双方位于同一 `192.168.1.0/24` 子网。证据为 `c3-wifi-change-result.json` 与 `c3-host-network-r1/`，不含 WiFi 密码。流式固件的直接预检 r4 仍返回 `MIGRATION_MEMORY_PRESSURE`，故继续增加非秘密阶段诊断；不得把联网成功当作预检通过。

### 2026-11-29 C3 内存预检修复与生产阻塞

- 用户指定的新现场 WiFi 已完成真实串口切换，返回 `state=connected`、目标 deviceId 和 `192.168.1.33`；证据为 `c3-wifi-change-result.json`，不记录密码。后续只操作 COM4 且每次写入前重新核对目标 MAC `14:63:93:90:2F:64`，未扩展到其他设备。
- 外设迁移预检的内存根因已分层定位并修复：`PreflightResult` 延后到全部条目解析后分配；移除单条目也预占 4 个 `PeripheralConfig` 的容量；进入文件校验后释放整个原始请求 JSON，而不只清空 operations；远程选择目录转成 sources 后立即释放。另一个独立驻留问题是系统状态页将 C3 实际 16 槽外设池硬编码为 32 槽，引用了一套不同的 8 KB 静态池；改为编译配置后，最终固件静态 DRAM 比修复前减少 8,240 字节。32 KB 迁移安全预留始终未降低。
- 上述生命周期和池诊断修改均有本次 RED→GREEN 证据；最终无临时诊断字段版本完整 Native 为 2515/2515。`esp32c3-F4R0` 应用、LittleFS 和产物校验通过，应用为 3,335,424 字节，SHA-256 `924bc4c9fc72ef91d84d15cffb7f5c6872098c172ebf350492a5f2a0cb86e96e`。`c3-critical-fix-flash/write.log` 与 `verify.log` 记录仅写 `0x10000` 应用区并 `Verification successful (digest matched)`，保留 LittleFS/NVS；摘要见 `c3-final-firmware-summary.json`。
- 独立复核额外发现两个 APPLY 阻断问题：重建候选误用从 0 开始的序号而非 `fileId`，以及释放暂存候选时误删非同节候选。现已按 `selected[i].fileId` 重建，仅清空暂存 JSON、保留其他候选并恢复删除顺序；新增契约先 RED、后 GREEN，相关测试 41/41，修复后的完整 Native 仍为 2515/2515。最终实机 `c3-direct-preflight-r23/` 完整预检 HTTP 200；`c3-direct-preflight-r24/` 对混合请求中的非法非暂存身份修改返回 HTTP 400 `MIGRATION_IDENTITY_MUST_BE_PRESERVED`，证明该候选未被静默丢弃。`c3-final-existing-observed.json` 另确认该最终固件下原 DHT11 仍持续有效采样，`sampledAtMs` 从 289229 前进到 301371；这不代表新草案已应用。尚未执行真实 APPLY，槽位重建仍待云端解除阻塞后的端到端验证。
- 使用修正后的 DHT11 字段进行直接真实预检，完整请求只有 OLED、DHT11 和一条 10 秒采集显示规则，不含 LED 或 GPIO8。`c3-direct-preflight-r23/response.json` 返回 HTTP 200、`allowed=true`、`operations=2`、`peripheralCount=2`、`ruleCount=1`、`persisted=false`。这证明设备预检通过，不是配置已写入。
- 生产规划器仍给 DHT11 `type=44` 输出不属于其持久化模型的 `sensorType/sampleInterval`。后端档案已移除这两个字段，周期仍由触发器表达；新增断言修复前 RED、修复后规划器 7/7，通过 JDK 21 完整 MCP 模块测试共 300 项（296 通过、4 个条件跳过、0 失败）。新单 Jar 已构建并同步本地部署副本，SHA-256 `968d4b8768faf1d0a5220b6f5f626e4c0f3f4bec82df229200e1c300b67fa606`，嵌套 DHT11 档案已复核；证据为 `c3-backend-dht11-profile-fix.json`。生产部署未执行，不能由本地 Jar 推断线上生效。
- 真实双标签页 `c3-ai-apply-r19/` 和 `c3-ai-apply-r20/` 均完成现场配对、连接器在线、capabilities/baseRevision 加载和指定确定性规划。生产返回仍含旧 DHT11 字段，云端 validate 为 `allowed=false/state=EDITING`；自动 validate 仍缺失，脚本调用标记 `injectedByAcceptanceScript=true`。因此规范 preview、真实卡片确认、云端确认执行、APPLY、operationId 和新草案独立回读均未执行，未绕过 humanConfirmed，也未自动重试写入或回滚。
- 阻塞后的当前配置只读证据见 `c3-ai-apply-r20/`：全局 revision 保持 `6a6c59aa91f5221aa38dcec518a543237551ed6f4bd31d21cedec5cc6ac48634`，`periphExec.rules=[]`，新草案未持久化。原 DHT11 两次读取均 `valueValid=true`，温度/湿度分别为 27°C/42%RH 与 25°C/62%RH，`sampledAtMs` 从 646641 前进到 658984，`ageMs` 为 36/37。该 observed 只属于原配置；新草案 `accepted/persisted/readback/observed` 全部保持 false，OLED `physicalConfirmed=false/NOT_RUN`。FastBee-doc 自动 validate 本地修复仍未部署，生产无干预流程不得判通过。

- 用户完成首轮后端和文档部署后，`c3-ai-apply-r25/` 的真实生产结果已确认：DHT11 `params={}`，页面自行完成 validate（`injectedByAcceptanceScript=false`）且 `allowed=true`，preview 成功生成。但 `canonicalDiff` 的完整外设快照仍包含停用 LED/GPIO8，脚本按约束在 APPLY 前停止，没有点击确认或写入。为区分保留项与真实变更，后端 preview 已新增基于当前只读快照的逐项差异和 revision 复核；未变化 LED 不再进入差异，原始 APPLY 快照不变，避免误删。新增测试先以两项 RED 复现，随后通过；完整 MCP 模块 302 项中 298 通过、4 个条件跳过、0 失败。新 Jar SHA-256 为 `c819421df8cb6a53e406fc5cd898bea68a46901699dcda22a6bedf038baf647f`，嵌套 class 与本次构建一致，证据为 `c3-preview-baseline-fix.json`。该版本尚待再次生产部署，APPLY/operation/新草案 observed 均保持 NOT_RUN。

- 最新基线预览部署后的 `c3-ai-apply-r26/` 已只剩 `periphExec` 差异，不含 LED/GPIO8。`c3-ai-apply-r27/` 与 r28 进一步发现真实卡片点击后没有云端确认弹窗；复核确认硬件直达路径从未创建 `DeviceAssistantSession`，`onApplyDraft` 在 `session=null` 时静默返回。新增“硬件直达草案无需先发送模型消息”的浏览器用例已在修复前 RED；`onApplyDraft` 现先复用既有 `ensureSession()`，并移除旧 `!session` 提前返回，仍须通过同一云端弹窗确认，未改变 humanConfirmed。Node.js 22.12 类型检查、正式构建、89 文件载荷校验均通过；新增浏览器用例修复后 1 通过、1 个无 JS 条件跳过。最终主机 unit 为 4896 项通过、2 跳过、0 失败，contracts 已在同一最终固件输入上完成。生产部署和真实 APPLY 仍待执行，不能由按钮恢复可见推断成功。

### 2026-11-30 C3 真实 APPLY 与安全激活续验

- `artifacts/onboarding-success-20261127/c3-ai-apply-r30/` 保存了最终真实双标签页结果。生产页面自行完成 `validate_configuration_draft`，`injectedByAcceptanceScript=false`，`allowed=true`；`preview_configuration_draft` 的 `canonicalDiff` 只有 `periphExec`，没有 LED、GPIO8 或其他无关分节。draftId 为 `f9866e5d-914d-4e15-a603-6fe7dc4c33d7`，operationId 为 `090d2e21-242d-4b8c-8d89-aa42f83266ea`，deviceOperationId 为 `mcp-df996dcae4661db8a5f87ac8`。
- 本次通过真实草案卡片“确认应用草案”和云端“确认执行”弹窗执行，没有绕过 `humanConfirmed`。APPLY 与 `get_configuration_operation` 均为 `SUCCEEDED`，`peripherals` 和 `periphExec` 两步的 `accepted/persisted/readback=true`，`pendingRestart=true`。独立回读确认 DHT11 `type=44`、OLED `oled`、原停用 LED 均保留；新规则 `sample_dht11_1` 的其余字段一致，但 `enabled=false`，所以 r30 计划级 `readback=false`，不能用 operation 的 readback 覆盖这个差异。r30 两次 DHT11 读取有效且采样时间前进，只属于传感器 observed，不证明新规则已激活或 OLED 已有新画面。
- `c3-post-apply-r31/` 记录了一次且仅一次 `POST /api/system/restart`（表单 `delay=1`）的实际调用响应 `success=true`。恢复后独立读取的 deviceId、MAC `14:63:93:90:2F:64`、芯片 `ESP32-C3` 和地址均匹配。重启后规则仍为停用，随后在真实“外设执行”页面点击一次“启用”，`/api/periph-exec/enable` 返回 HTTP 200、`success=true`，页面刷新和设备规则列表均为 `enabled=true`。这是额外的人工安全激活，不属于 AI APPLY 自动完成。
- 激活后的重新配对尚未完成。恢复阶段先遇到页面初始化时序问题，保留所有失败记录；随后真实登录接口连续返回 HTTP 503，明确错误为登录任务需要 `largest>=6400/free>=18688`，实际 largest 为 9716，free 分别为 18580、18540 和 18256。去掉 Web 资源预加载、直接调用同一登录 API 仍为 503。没有降低准入阈值、反复重启或重试配置写入。因此激活后的 `get_configuration_operation`、两个分节独立回读、DHT11 observed、规则 `lastTriggerTime/triggerCount` 增长均为 `NOT_RUN`；OLED 在阻塞记录时仍为 `physicalConfirmed=false/NOT_RUN`；随后用户于 2026-11-30 04:32 +08:00 现场明确确认设备已经显示温湿度，当前物理状态更新为 `physicalConfirmed=true/USER_CONFIRMED`，证据为 `c3-post-apply-r31/physical-confirmation.json`。该确认不回写历史失败，也不替代激活后的 MCP 回读、采样时间和规则计数证据。
- 上述 503 之后另以 `c3-log-recovery-r32/serial.log` 抓取 COM4 日志，并使用同一真实登录 API 做脱敏恢复探测。设备在活跃 Web 会话结束和资源恢复后返回 HTTP 200；日志中的 `LOGIN_METRICS`、后续 `free8=32128/blk8=16372` 及 `MemGuard ... NORMAL` 证明登录任务已运行且内存恢复。直接原因是暂时性 DRAM 低于登录准入线，具体历史分配 owner 无法从恢复后的日志反推，不做猜测。日志另保留 pending report queue full、MQTT reconnect deferred 等警告，不据此宣称长期稳定。
- 最终 `c3-post-apply-r33/` 使用全新现场配对完成独立恢复，没有再次 APPLY、重启或修改配置。`get_configuration_operation`、两个 `get_device_config_section`、`read_peripheral` 和 `get_device_capabilities` 全部成功。独立回读显示规则 `enabled=true`、10 秒周期和两个 DHT11 读取动作及 OLED 动作均与计划一致，LED 仍停用且未改变。规则 `triggerCount` 从 564 增至 566，`lastTriggerTime` 从 6837469 增至 6871818；两次 DHT11 均 `valueValid=true`、温湿度非零且采样时间前进，最终分别为 24.9°C、62%RH、`sampledAtMs=6879339`。因此当前 `accepted/persisted/readback/observed/physicalConfirmed` 全部为 true，其中 observed 由本次传感器和规则运行证据支持，physicalConfirmed 来自用户现场确认。

- 为防止后续修改破坏该链路，新增 `WEB-PANEL-007`：真实规则启用按钮必须调用 enable、刷新为已启用、保留采集/显示动作和运行字段，并且不得调用“执行一次”。该用例修复离线 mock 前以按钮仍显示“启用”RED，补齐后 GREEN；`32-periph-exec-remote.spec.ts` 全套 3/3 通过。`test_periph_exec_interval_contract.py` 7/7 通过，锁定规则详情的 `lastTriggerTime/triggerCount` 序列化。fastbee-admin 的 C3 规划与预览定向测试 11/11、部署文档契约 16/16 通过，覆盖 DHT11/OLED 引脚、显示模板、默认停用、无 LED 差异及原 APPLY 快照保留。
- 最终主机回归的 static 为 22/22；contracts 的 build/offline-matrix/configuration 均为本次 `exitCode=0`。首次完整链只在 unit 阶段达到 30 分钟工具上限且无断言失败，随后仅从 unit 续跑，最终 `Ran 4897 tests ... OK (skipped=2)`，日志为 `final-host-unit-r2.log`。fastbee-admin 夹具补齐真实预览快照后，完整 MCP verify 为 491 项、0 失败、0 错误、0 跳过。
- 用户随后进一步现场确认：设备通过 MQTT 连接物联网平台后可显示温湿度，平台按 10 分钟更新。该结果以 `c3-post-apply-r31/platform-confirmation.json` 记录为 `USER_CONFIRMED`；本次没有抓取 MQTT 报文或 broker 日志，不能把用户确认改写成这类证据。FastBee-doc 最终 typecheck/build/test 已通过并由用户报告部署完成。

## 2026-12-12 三仓库初始化流程离线复核

本轮基于 FastBee-Arduino `5c588f03`、FastBee-doc `748dbcc4`、fastbee-admin `a505522` 及各自工作区改动。本地证据保存在 Arduino 的 `artifacts/onboarding-20261212-065112/`，其中 `inputs.sha256` 记录收尾时相关文件的内容摘要。未改动物联网平台和 F16R8 本地对话开关。

- 初始化向导支持离线重新配对。状态面板单列注册信息、心跳和采样时间，超过 120 秒的资源数据不再作为当前读数。手动刷新最多抽查前 4 路符合条件的输入，不消费串口数据。
- 混合 PDF 按缺失页补做 OCR，标明低置信度。表格按工作表、行和列追溯来源。地址基准、倍率或依赖不明确时要求补充，结果未知时只读查询。配置变化后重新采集并生成导入包。
- 用合成身份和版本配合六组公开配置验证 JSON。C6 RGB、COM15、COM16、COM4、COM8/9 和 Waveshare 六路继电器样例分别生成 0、11、3、2、2、6 个物模型，均通过本地校验。C6 样例缺少平台映射，须确认仅导出设备配置。同一规则多目标的 `led_d1` 仅生成一次。

| 检查 | 结果 | 日志 |
| --- | --- | --- |
| Arduino 静态检查、导出单测、MCP 离线浏览器 | 22、25、83 项通过 | `static.log`、`bundle2.log`、`browser2.log` |
| ESP32-S3 F16R8 Web 资源构建 | 359.5 KB，限额 388.8 KB | `web2.log` |
| MCP 定向 Maven verify | 单元 35、集成 106 项通过，工具目录满足原 32,768 字节上限 | `verify.log` |
| 文档 worker | 106 项通过，2 条依赖弃用警告 | `worker3.log` |
| FastBee-doc 类型检查、隔离构建、Node 回归 | 类型检查及构建通过，Node 191 项通过，跳过 0 项。构建后补充了中英文操作说明 | `type2.log`、`builddoc2.log`、`doc5.log` |
| FastBee-doc Chromium 模拟流程 | 77 项首轮通过 71 项，6 项超时。保持原超时限制，分两轮重跑分别通过 5 项、1 项 | `e2.log`、`e3.log`、`e4.log` |

本次 OCR 测试使用模拟识别结果。真实 OCR 环境、在线模型和设备写入回读、实物反馈、平台导入发布、MQTT 闭环及新一轮 30 次真实初始化均为 `NOT_RUN`。历史现场记录仅适用于原版本。

## 当前证据边界

统计器及离线流程属于本地验证。上述 30 次真实 run、每个组合至少 10 次和长期稳定验收均为 `NOT_RUN`，因此当前不能给出真实首次成功率百分比，也不能宣称在线初始化全矩阵通过。

## 屏幕设计扩展验收

分别记录固件、Web、MCP、Doc 的修订和功能声明。用 `test/fixtures/screen/ai-design-v1.json` 验证四页方案、缺少来源、规则停用、版本漂移和取消。原生候选测试见 `test/unit/cpp/screen_candidate_harness.cpp`。模拟通过不能代替实机验证。

只在授权板卡上逐项记录预览、人工确认、设备保存、配置回读、显示和触摸证据。实际控制另行授权。显示未启用或引用有变化时，先完成第一阶段，再读取新的屏幕来源与运行状态。
