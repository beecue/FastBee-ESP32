# FastBee-ESP32 屏幕表单、LittleFS 与设计器运行效率优化执行计划

> **历史证据说明** 本文标注“原路径”的 179 处引用指向本地生成的记录。当前检出未附对应原件，保留原名称和相对路径供追溯。复核历史结论时需取得相应批次的原始记录。

**v1.5 · C1、D1、D2 离线通过，D3 回收待验 · 2026-12-28**　专项 05。执行和验收记录见第 8 节。COM12 独立处理，本计划不含设备操作、发布或提交授权。

**2026-12-31 后续记录**　[触屏设计器按需加载和 F8R8 挂载复核](screen-visual-designer-upgrade-plan-20261224.md) 记录了首开五项与配色脚本的分项预算。本文第 8 节的五项统计仍对应当时版本，不能直接当作拆分后的总量。

## 1. 审核摘要

第一批的表单保存、局部刷新及离页安全已在主协调隔离副本通过定向验收。05-c2 覆盖旧版 05-c，英文提示复用 04 的整句翻译，05-d 不再合入。04 已解决中文首页预算问题，详见第 8.7 节。第 8.8 节记录新发现的表单重开和控件缺失问题。**22:39 核对**　05-e 七件已回迁，六组定向检查通过。当时 S3 F16R8 推荐版 gzip 超原 G4 上限 1,234 B。W12 降至 374,871 B，低于原线 372 B。C1、JC 拖拽和曲线重绘的分批复验见第 8.11～8.15 节。

| 项目 | 建议决策 | 开始条件 | 完成或跳过条件 |
|---|---|---|---|
| A1 表单保存与回填 | 05-e 六组通过并回迁 | 仅在表单、档案或构建依赖变更时复查 | 已覆盖缺项拒绝、局部刷新、历史配置与异步失效，资源按第 8.6～8.10 节跟踪 |
| A2 RGB 与专板精确裁剪 | 有条件实施 | 最终共享资源仍有缺口，或有证据表明无关控件造成明显开销 | 已满足目标则停止。无法确定板型、能力或旧配置行为时保留原分支 |
| B 文件分配边界 | 复用 06 测量，按缺口选文件 | 最终 gzip、共享额度或实际 LittleFS 余量仍未达标 | 对应指标达标即停止，跨边界估算不计作实测 |
| C 高频拖拽 | C1 已复验，C2 暂不按帧合并 | 最终代码仍存在重复计算或重复写入 | 相同输入产生相同操作结果，热点减少且不突破预算 |
| D 页面生命周期与历史数据 | D1、D2 离线通过，D3 缓存回收待验 | 已有覆盖不足或观察到多次重绘、残留请求、缓存增长 | 无异常则保留现有实现，不增加常驻缓存、定时器或请求层 |

**本轮边界**　A1、C1、D1、D2 分批验收。A2、B、其余 C 项和 D3 保留原触发条件。各项独立归因和回退，复用 06、07 已完成的裁剪、迁移与监听治理。

## 2. 事实基线及去重

### 2.1 版本边界

- 本次核对截至 **北京时间 18:50**。主仓 `ai-assistant`，HEAD `18c86c4f68` 加工作区改动。仅凭提交号不能确认输入一致。参见主协调验收报告（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/summary.md`）及06 交接（原路径 `../artifacts/coordination-20261226-2233/06.md`）。
- **上轮正式结果。** 08:14 批次 `9940d8db0e5a`，五个代表环境双链构建通过，原 G4 均为 `HOLD`。S3 两档 Web 有增长，F16R0 另有应用增长。C3 F4R0、经典 ESP32 F4R0 和 F8R8 的阻塞在应用侧。压缩 Web 不能代替应用减重。原驱动总门禁、三驱动对照见[两级资源计划第 8.9.4 节](two-level-resource-optimization-plan-20261226.md#894-追加复核及统一验收进度)，不重复实施。
- **07 已合入。** 9 项输入清单（原路径 `../artifacts/flash-07/20261227-133228/inputs-07.json`）在主仓和 06 验收副本均逐项匹配。已完成无屏预检裁剪、公共配置预检调整、屏幕固定样式迁移、按钮与画布复用，以及拖拽、框选、排序的监听注册与释放。保留新增用例，不重放补丁。
- **06 与 00 分开记录。** 06 运行原 R02，05 未改动其副本或队列。按主协调 14:55 分工（原路径 `../artifacts/coordination-20261226-2233/README.md`），00 在隔离副本合入 02、04、05，按输入变化统一复验。下表使用 06 冻结版 i 的已结束步骤，不含 05 本批差量。最终常规矩阵、应用及实际文件系统余量待独立收据。

### 2.2 当前可复核的 06 数据

06 于 15:48:16 冻结原 R02 输入（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/freeze.json`），共 979 项构建输入、1,287 项测试及比较输入。`sizes-i` 与 `trial-i` 的推荐版使用 `25f84ab75b9b`，四开使用 `44f4a4c31902`。以下单位均为 B。常规 Web 绝对预算退出 0，负数表示低于原 G4 gzip 上限。

| 环境 | 原 G4 gzip 上限 | 08:14 归档 gzip | 06 冻结 i gzip | 与门槛差额 | 原 LittleFS 最低余量 | 08:14 实际余量 |
|---|---:|---:|---:|---:|---:|---:|
| 通用 S3 F16R0 | 370,622 | 377,725 | 370,552 | −70 | 1,445,888 | 1,437,696 |
| 通用 S3 F16R8 | 375,243 | 382,643 | 373,954 | −1,289 | 1,437,696 | 1,425,408 |

- 两档各自的五个屏幕文件合计从 56,300 降至 **56,166 / 56,320**，净减 134，余 154。几何脚本 −198，面板主脚本 −57，CSS +121。要按五项合计判定。MCP 懒加载组已降至 15,678，不能把它的余量分给共享资源。
- 四开指 `wifiMap`、`sensorTrends`、`engineeringPreview` 和 `wifiCsi`。候选 f 四开（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-f/combined.log`）曾超共享预算，退出 1。候选 g 四开（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-g/combined.log`）gzip 为 379,379 B，比 f 减少 816 B，绝对预算检查退出 0。候选 h（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-h/combined.log`）再减 172 B，仍退出 0。冻结版 i 四开（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-i/combined.log`）为 379,013 B，绝对预算检查退出 0。若非 gzip 文件仍为 6,188 B，按 379,013 + 6,188 − 56,166 − 15,678 推算共享 313,357 / 313,744 B，约余 **387 B**。估算值不能代替合流后的预算门禁。
- 候选 e 的两个常规档曾分别超 1,888 / 531 B，HTML 直接调用（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-e/html.log`）曾因 `device-ota.html` 清单差异退出 1。候选 f 的表单预算（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-f/form.result.json`）、31 项主机检查（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-f/tests.log`）及发布契约（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-f/release.log`）退出 0，含 HTML 浏览器等价性和私有属性检查。`web-form-budget-harness.js` 未覆盖本批新增场景。
- 候选 g 相对 f 的常规 gzip 分别减少 831 / 800 B。原表单夹具（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-g/form.result.json`）和发布契约（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-g/release.log`）退出 0。31 项主机检查（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-g/tests.log`）有 1 项失败，定位至 `pages/fragments/peripheral-io.html` 缩进等价性，由 06 处理。保留原失败与实际续验，不将 06 的旧 `refill` 记到 A1。
- 候选 h 常规两档再减 275 / 160 B。31 项检查（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-h/tests.log`）全部通过，包括 HTML 浏览器等价性、私有属性和 DOM 生命周期。原表单（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-h/form.result.json`）与发布契约（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-h/release.result.json`）退出 0。06 在 `peripherals.js` 追加遥控裁剪标记，改动位置与 05-b 分开。合流时保留标记并重算文件摘要。
- 冻结版 i 的原表单夹具（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-i/form.result.json`）、31 项主机检查（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-i/tests.log`）和发布契约（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-i/release.result.json`）均退出 0。R0、R8 分别比 h 再减 176、181 B。按原队列（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/events.log`）区分两档 Web 预算与十档整版验收。
- 本地证据为 F16R0 原报告（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/esp32s3-F16R0-resources.json`）、F16R8 原报告（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/esp32s3-F16R8-resources.json`）、F16R0 候选（原路径 `../artifacts/ai-screen-r02-20261227-1330/trial-i/r0.json`）、F16R8 候选（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-i/base-bytes.json`）、差异明细（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-i/delta.json`）和四开明细（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-i/combined-bytes.json`）。`artifacts/` 仅供本机追溯。

### 2.3 合流复核

先读取 06 最终冻结清单和已完成步骤，逐项核对环境、硬件档案、宏、工具链、测试输入、资源清单及退出码。候选变更后重算上表，记录与原 G4 的差额及与最终冻结版的改动净额。若最终输入与候选不同，只用候选解释历史。原门槛未满足的项目保留为待办，不能通过换基线、换构建链、扩大分区、借用其他组预算或关闭用户功能消除。

## 3. A 组　RGB 与专板表单

### A1　核对保存完整性和编辑连续性

**第一批依据。** [外设编辑入口](../web-src/modules/runtime/peripherals.js)已有 `_periphFormSession` 和 `pendingSave`，用来保护迟到的模块加载和最后一次点击。[表单回填和保存](../web-src/modules/runtime/peripheral-save.js)已有 `driverOptions` 与 `touchOptions` 匹配。以下记录修改前的风险和验收目标，静态识别的缺口已在隔离副本处理，实际行为及证据见第 8.4 节。

| 检查点 | 核对步骤与预期 | 缺口成立时的最小改动 |
|---|---|---|
| A1.1 缺失字段 | 选择合法 RGB 档案，分别移除 D0、D15、DE、VSYNC、HSYNC、PCLK 控件，加入空值、非整数、越界及冲突值。应保留草稿、定位问题，不能发出保存请求。正常 GPIO 0 按具体板卡规则判定 | `savePeripheralConfig` 当前遍历现有控件，后续仅作 `pin < 0` 不能识别 `undefined`。复用现有键名和范围校验，按档案核对 16 路数据和 4 路控制引脚完整性。隐藏固定值从已匹配档案读取，普通缺失值不得合成为 0 |
| A1.2 回填与局部刷新 | 在允许提示音的档案填入合法非默认时长和自定义时序，修改背光引脚、切换兼容触摸，再回读字段及提交载荷。重复打开另一实例不得继承上个实例参数 | 背光输入会走 `_updateDisplayFields()`，无参数回填有 `params?.[key] ?? 30` 路径。将背光显隐限定在现有背光区域，触摸只更新依赖项。默认值仅用于新建、缺省恢复或明确切换档案 |
| A1.3 档案切换 | 同一逻辑 ID 下依次切换 ST7701、直连 RGB800、SPI、再切回。验证时序、控制器、SPI 频率、引脚和触摸约束。未知或不兼容的历史型号要提示并保留原配置 | 沿用 `_prepareDisplay(saved)` 和已有 `dataset.direct` 重建路径。区分显式非法值和切换产生的失效默认值。禁止把不支持的历史组合静默替换为列表第一项 |
| A1.4 异步回调 | 打开后立即关闭或切换外设，延迟返回旧表单模块和描述符。旧请求不得改写新表单或触发保存 | 沿用会话与 `pendingSave` 校验。表单变化后撤销过期预检，不新增会话类或全局状态 |

### A2　精确裁剪只影响已确认不适用的代码

1. **按现有能力决定可发布内容。** 对照 [FeatureFlags.h](../include/core/FeatureFlags.h)、[驱动目录](../src/network/handlers/PeripheralCatalogRoutes.cpp)和[板级参数约束](../include/core/PeripheralConfig.h)。使用 [Web 构建上下文](../scripts/web-profile.js)解析后的环境与宏。沿用 [build-web-modules.js](../scripts/build-web-modules.js) 和 [selectScreenTouchSource](../scripts/web-private-properties.js)。RGB800、JC DSI 和 XPT2046 已有选择逻辑，先补漏，不重建规则。
2. **按运行时目录决定能否编辑。** 只有当前选中 RGB 且目录提供匹配驱动时才需要创建 RGB 控件。若控件尚未准备好，禁止提交。切回 SPI 释放或禁用不适用字段，避免旧值串入载荷。延迟创建只减少浏览器开销，只有发布资源确实变小才计入 Flash 收益。
3. **只拆有实际收益的专板片段。** 首选固定接线、专用时钟选项、静态提示等。始终保留不匹配拒绝、旧配置识别、导入提示和回退路径。若通用包仍须兼容专板，或同名环境的镜像与资源无法可靠区分，取消该项裁剪。不得按屏幕英寸、地址或 `F16R8` 名称猜板型。
4. **核对压缩产物。** 保持有压缩和无压缩路径选择一致，保留现有标记数量检查、私有名冲突检查和 `capabilityFingerprint`。不缩写 API、DOM、导入导出键、存储字段及 MCP 对外参数。不手改 `data/www`、清单或 Service Worker，不加新的运行时开关。

| 目标 | 应保留的边界 | 本项可以考虑的裁剪 |
|---|---|---|
| 经典 ESP32、C3、C6 的无屏构建 | 既有外设目录、配置识别和只读拒绝。面板关闭不能单独证明所有显示外设都不存在 | 五项设计器资源已有能力裁剪。只有固件目录和实际档案均不提供相应 RGB 时才移除其表单生成与专用交互 |
| 通用 S3 F8R0 / F16R0 | 保留按宏开放的 SPI、ST7796、CST816D 和旧配置。通用 ST7701 仍可能出现在目录并声明需要 PSRAM | 保留现有 RGB800 排除规则。不能凭 R0 删除整个 ST7701 描述或把资源不足改为可用 |
| 通用 S3 F8R8 / F16R8 | RGB800 同时核对屏幕 UI、通用 S3、PSRAM、驱动宏、目录与档案，直连无 SPI 命令总线 | 明确排除 OSPTek 专用板型后，才评估去掉固定接线和专用提示 |
| OSPTek 4 Pro | 复核专板宏、ST7701S、PCA9557、FT6336U 与无触摸选项、允许的 12 / 16 / 21 MHz 及固定引脚 | 保持通用 RGB800 不进入专板。不得复用通用 S3 表单的通过结论 |
| P4 F16R32 / F32R32 | 按各自板级档案单列。只有对应 JC 宏组合进入 DSI 候选，继续只读、不可保存。其他 P4 不继承 JC 结论 | 不从 S3 推导支持。仅复查已有离线契约，两个 P4 环境仍不纳入常规十档 |

**A 组退出条件。** 源码、压缩版和裁剪版均能拒绝缺失或冲突配置，合法组合的回填、提交载荷、保存后回读及 MCP 归一化一致。无法验证某档兼容时保留原实现。此组不改变 [固件参数校验](../src/core/PeripheralManagerValidation.cpp) 或 [MCP 工具边界](../src/core/AiMcpToolBridge.cpp)。

## 4. B 组　LittleFS 分配与 Web 预算

### B1　先确认缺的是哪一种资源

| 指标 | 判据 | 常见误判 |
|---|---|---|
| 原 G4 | 同环境、同构建链分别比较应用长度、gzip 总和、静态 DRAM、LittleFS 剩余及分区。以[原门槛](firmware-onboarding-ai-execution-plan-20261223.md)与本批核算脚本（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/resources.py`）为准 | 应用变小不能冲抵 Web 增长。固定大小的合并镜像不能用于衡量单项增量 |
| 发布和共享预算 | [资源报告](../scripts/web-asset-report.js)对无 gzip 的文件计原始长度。[Web 门禁](../scripts/web-quality-gate.js)单独核对总量、启动组、各懒加载组、共享组、单文件、文件数、DOM | 仅缩小屏幕组无法解决共享组超限。移动函数时必须同时计算源、目标两端 |
| LittleFS | 按同一分区的实际镜像核对 [web_snapshot](../scripts/idf/resource_snapshot.py) 的已分配块和剩余字节，确认配置目录等非 Web 输入相同 | gzip 减少几百字节不一定回收一个块。也不能把镜像文件长度当作已使用量 |

### B2　按冻结版 i 重新排序

下表对普通非内联文件按项目的 4,096 B 块及数据索引开销估算。1、2、3 个数据块约能容纳 4,096、8,188、12,276 B。目录元数据和打包配置会影响最终分配。**“需减”表示接近较低块数的理论最少字节，不能作为已节约容量。**

| gzip 文件 | F16R0 / F16R8 | 较低边界 | 需减 | 处理建议 |
|---|---:|---:|---:|---|
| `peripheral-save.js` | 11,647 / 11,928 | 已低于 12,276 | 0 | 不重复迁移。距该估算边界还有 629 / 348 B，重点看 A1 合流后是否反跨边界 |
| `screen-panel-geometry.js` | 12,522 / 12,522 | 12,276 | 246 | 首选 C1 的重复写入和几何计算去重。不删除旋转、对齐、多选或错误恢复 |
| `screen-panel.html` | 4,433 / 4,433 | 4,096 | 337 | 看现有模板及静态标记能否安全简化。保留 ID、表单语义、焦点、窄屏和无障碍标签，不搬到 JS 规避计数 |
| `periph-exec-modbus.js` | 4,068 / 4,068 | 已低于 4,096 | 0 | 06 候选 f 已跨过估算边界，剩余 28 B。复用其成果，实际分配看打包结果 |
| `device-ota.js` | 4,328 / 4,328 | 4,096 | 232 | 仅观察。未经单独评审不调整升级链路或删除校验、确认与错误提示 |

**选择规则。** 若只剩共享预算缺口，优先看 A2 和 06 的公共资源改动。若仅差分配块，先选最接近边界且不涉及敏感行为的一项。06 冻结版两档 gzip 均在原门槛内，不能仅凭理论差额触发 B2。若 05 合流后跨越文件边界，先核实实际块数和剩余容量，再根据差量决定是否收敛。

**B 组交付。** 每档记录原基线、06 最终输入和审核后候选的应用、静态 DRAM、单槽余量、逐文件 gzip、共享余量、屏幕余量和 LittleFS 实际使用块数。保留能解释净收益的文件差异，按环境分别判定。若跨文件移动后总量反增或影响加载顺序、离线可用性，退回该移动。

## 5. C 组　高频拖拽与交互

### C1　先消除单次移动里的重复工作

入口为 [几何编辑器](../web-src/modules/runtime/screen-panel-geometry.js) 的 `_spPointerDown / _spPointerMove / _spPointerUp` 和 [面板视图](../web-src/modules/runtime/screen-panel.js) 的 `_spApplyCardRect / _spMutate`。

| 代码观察 | 审核后建议动作 | 不能改变的行为 |
|---|---|---|
| 多选合法移动先循环更新整组选中卡片，再单独更新主卡片 | 优先保证每次合法移动每个选中卡片只写一次位置。保留主卡片对齐提示、尺寸框和校验状态的更新 | 整组平移统一成功或拒绝，任一锁定、碰撞或越界时保留上次合法位置 |
| `h.clone(p.display)` 对四个数值走通用深复制 | 仅对 `rotateRect` 产生的数值矩形使用局部浅副本，保留不可变起点，按起点算本次位移 | 配置、剪贴板、模板及撤销快照仍使用原深复制，不能共享可变引用 |
| 每次移动分别为 x、y 旋转其他卡片，又扫描全部卡片 DOM 并逐一 `find` | 先在同一次移动内只算一次其他卡片的旋转结果。若实测仍热点明显，可在按下时保存本次选区的元素引用和参考边缘 | 只保存到现有 `model.pointer`。容器换页、缩放、旋转、布局变化或节点失效时重新计算或取消。不要长期缓存屏幕坐标 |
| 网格吸附下连续多个事件得到相同矩形 | 使用现有 `same()` 跳过重复的位置写入 | 禁止提前跳过指针归属、拖动阈值、辅助线变化、无效状态恢复或末次合法性判断 |

复用 `_spCanPlace`、`_spBatchFits`、旋转正逆变换及 `minimumCardSize`。保留编辑器推荐尺寸、模型合法下限、模板排版规则之间的差异。不得为了去重降低 8 px 边距或改变小屏既有卡片的可编辑性。一次有效操作只在结束时进入一次 `_spMutate`，移动过程不写草稿、不触发保存、不新增设备请求。

### C2　按帧合并仅作后备

若 C1 后仍有可重复的长帧或同一帧大量重复写入，才评估 `requestAnimationFrame`。只合并画布移动，保留最新指针坐标，最多一个待处理帧。松手须撤销排队帧并同步处理最后坐标，不能丢失最后合法停点或把非法落点提交。取消、失去捕获、窗口失焦、离页和页面销毁都清理帧引用。复用 07 的 `_spTrackPointer` 与 `cleanup`，不再挂第二套全局监听。

首轮不改框选和排序语义。保留鼠标与触控的移动阈值、触控排序手柄、等比与反向缩放、自由像素模式、键盘操作及预览只读。若末帧、撤销或取消行为不一致，或脚本增长无法被实际收益抵消，撤回 C2，保留已单独验证的 C1。

## 6. D 组　浏览器运行时与长期稳定性

原有 8 秒状态轮询、隐藏页避让、请求去重、加载代次 `loadId`、历史请求对象校验、20 步撤销、160 ms 草稿防抖和设备身份隔离继续沿用。入口见[面板生命周期](../web-src/modules/runtime/screen-panel.js)、[模型和曲线](../web-src/modules/runtime/screen-panel-model.js)及[既有请求治理](../web-src/js/request-governor.js)。

| 风险及证据性质 | 建议先观察 | 仅在确认问题后调整 | 验收结果要求 |
|---|---|---|---|
| D1 离页取消，定向用例通过 | 拖动有历史曲线的卡片时切页，记录 `_spStopStatePolling → _spCancelInteraction → _spPointerUp → _spRenderAll` 是否又进入 `_spLoadVisibleHistories` | 在已有离页清理路径抑制非必要的重绘和重新请求。保留同页取消时的视觉回退，以及离页草稿刷新 | 离开后无新增历史请求；旧响应不再改 DOM 或新设备状态；返回只恢复一份轮询 |
| D2 不同历史源的请求结束后会各自尝试全画布渲染 | 同页多个折线源同时返回、延迟返回、失败、切换来源，分别统计请求和 `_spRenderSurface` 调用 | 仅合并同帧的渲染通知。渲染前重新核对当前页、设备、加载代次、交互状态与引用。不同来源的成功、失败和新鲜度独立 | 同一帧的有效回调最多触发一次合并重绘，不能拖拽中重建画布。不得用 0 替代缺失或过期读数 |
| D3 同设备反复替换数据源后缓存可能累积，未确认泄漏 | 记录 `model.histories` 的来源数、点数、在途数和静置后保留对象。区分正常缓存、撤销引用和持续增长 | 仅在保存成功、布局替换等低频边界处理确认无引用项。保留有效配置、草稿、撤销恢复需要和在途请求的保护；过期响应不得复活已淘汰项 | 固定数据源集合重复编辑后内存趋稳，移除来源可回收。设备切换继续清空旧历史，Wi-Fi 信号保留原 10 点限制 |

**性能测量建议。** 固定同一浏览器版本、设备像素比、视口、布局、来源数量和输入轨迹。建议采用 390 px 窄屏与 1440 px 桌面各一组，覆盖单卡和设备允许的单页上限，比较网格与自由移动。先预热，再重复相同动作，记录位移计算次数、每帧位置写入、脚本耗时中位数和 P95、长帧、DOM 节点、监听器、在途请求数及静置后的 JS 堆趋势。测量放在浏览器测试或开发工具中，不在生产固件常驻采样。时序差异落在测量波动内时保留更简单的实现。

## 7. 审核后的验证与交付

**建议分三批收敛。** 第一批按 2.3 核对统一结果，优先关闭已达标项，再处理 A1、D1 能复现的行为问题。第二批按 B1 的缺口只选一个 A2 或 B2 候选，记录净收益后再决定下一项。第三批独立对照 C1，只有测量支持时才追加 C2、D2 或 D3。每批单独留输入摘要与回退点，峰值性能和体积变化分别归因。

### 7.1 优先复用现有验证

第一批用例随补丁交付。每项先查成功收据、对应输入与实际用例，只有缺项或输入变化才由主协调安排。后续各批保持待审。

| 范围 | 优先复用 | 需要逐项确认的结果 |
|---|---|---|
| 表单、编译选择与契约 | [屏幕表单](../test/unit/test_screen_profile_web.cjs)、[OSPTek 表单](../test/helpers/osptek-display-form.js)、[提示音](../test/unit/test_touch_buzzer_config.py)、[私有属性](../test/unit/test_web_private_properties.cjs) | 源码与实际发布版均核对；有无 PSRAM、裁剪及恢复、旧配置、错误档案、缺字段、串值、配置与 MCP 往返；源码夹具通过不代表压缩版专板已验证 |
| 设计器及离线导出 | [面板工作流](../test/browser/suites/31-screen-panel.spec.ts)、[设计器](../test/browser/suites/57-screen-designer.spec.ts)、[排序与取消](../test/unit/test_screen_editor_order_sleep.py)、[导出入口](../scripts/export-screen-editor.mjs) | 核对 07 新用例是否实际执行。0° / 90° / 180° / 270°、多选、越界、拖动后立即松手、非当前指针、失焦、捕获丢失、离页、撤销重做。离线导出不引入设备 API |
| Web 与 LittleFS | [HTML 既有入口](../test/unit/test_web_html_comments.py)、[发布资源](../scripts/test-web-release-assets.js)、[能力裁剪](../scripts/test-web-capability-build.js)、[资源快照](../scripts/idf/resource_snapshot.py) | 推荐版、有关裁剪组合及恢复版的摘要、文件差异、启动与共享预算、实际块数。CSI、覆盖图与趋势双开、四开只在共享输入受影响时复核。隔离样本不得混入通用发布 |
| 兼容性与固件 | [能力矩阵](generated-build-capabilities.md)、[屏幕专项](screen-visual-designer-upgrade-plan-20261224.md)、[构建说明](../scripts/README.md) | 接收 06 常规十档的对应结果，优先核对受影响的 S3 F16R0 / F16R8 及无屏代表；F8 两档、C6 和其余常规环境按实际差异复用。P4、OSPTek 分列。没有新固件逻辑时不单独重排驱动全量门禁 |
| 正常负载与故障恢复 | [稳定性约束](generic-resource-stability-contract.md)、[设备阈值](../scripts/device-stability-thresholds.json) | 浏览器反复进入退出、慢请求、断网恢复及故障注入分开留证。正式设备验证另按授权和 8 / 24 / 72 小时流程执行，未取得真实连续窗口则保持待验 |

### 7.2 判定、回退与记录

1. **先固定输入。** 环境、板级档案、宏、源码与资源摘要、工具链、测试版本、负载和设备身份分别留证。未纳入当前输入的历史结果只供对照。共享操作由主协调统筹，06 的 R02 队列不重复启动。
2. **按范围判断。** 变更不得损坏已有合法配置、静默重置用户选择、擅自启用设备或削弱拒绝路径。若私有名冲突、专板错配、末帧丢失、取消仍提交、离页请求反增，先停止该项并恢复上一组匹配的源码与构建选择。保留原失败，不回写用户配置。
3. **分别记录收益。** 将压缩字节、文件系统分配、浏览器 JS 堆和设备内部 RAM 分列。设备长稳还需内部可用堆与最大连续块、PSRAM、DMA、栈最低余量及业务回读。异常重启、看门狗、OOM、非预期请求失败、正文截断、`no-memory` 降级、WebGuard 503 或持续泄漏均不能判严格通过。
4. **只合入有依据的改动。** 成果记录至少包含任务号、输入标识、影响环境、前后指标、已执行用例与退出码、未测项、证据路径及回退点。若目标已由 06、07 或其他专项达到，标记“已复用”并引用收据。无收益的复杂实现不进入固件。其余批次保持待审。

## 8. 第一批实施记录与统一验收交接

### 8.1 输入与交付

2026-12-27 14:55，05 完成 A1、D1 首批六项隔离差量并写入专项交接（原路径 `../artifacts/coordination-20261226-2233/05.md`）。首批补丁（原路径 `../artifacts/screen-a1-d1-20261227-1440/05-a1-d1-for-r02c.patch`）的 SHA-256 为 `f1e06d2224b0432c815234ac959d8b75ec12da5a73e5c6b84e60c3f6d5d3055d`。输入清单（原路径 `../artifacts/screen-a1-d1-20261227-1440/inputs-05.json`）记录 06 基准、候选、00 合流前与推算合流后的逐文件摘要。

以 06 的 `tmp/fastbee-r02c-1330` 为起点。14:54 对照 00 的 `tmp/fastbee-c1441`，六份文件的差量上下文均可唯一定位。保留 06 的 `_validatePinsInline` 迁移与 04 的 `phase1-05b-for-r02c.patch` 中文提示。不得以 05 的整文件覆盖其他专项，后续输入变化须重核对应位置。主检出的业务源码、06 队列和 07 的原始收据保持原状。

**合流进度。** 14:56:04，00 的合流收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-a/done.json`）记录输入 `7a59d4231ed7`。六个文件实际摘要均与清单 `combinedExpected` 相符。14:56:29 的screen-a 排队记录（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/plan.json`）属于首批输入，覆盖五个主机模块，不能代替 A1 的浏览器表单用例。

**05-b 追加契约修正。** 复核既有[外设契约](../test/unit/test_peripheral_web_contract.py)和[类型选择安全约束](../test/unit/test_web_security_ux_contract.py)时，确认两处断言依赖原始调用及单参数签名。14:59 已交付第二份补丁（原路径 `../artifacts/screen-a1-d1-20261227-1440/05-b-form-contract.patch`）及单文件清单（原路径 `../artifacts/screen-a1-d1-20261227-1440/inputs-05-b.json`）。仅在首批之后更新 `peripherals.js`，预期由 `41bfe6fb871c` 变为 `93a3742f1fb0`。保留 `apiGet('/api/peripherals/types')` 和 `_syncPeripheralTypeSelect(catalog)`，仅在目录返回且类型就绪时读取当前会话参数，未改断言。由 00 在在途检查结束后对照实际摘要，只合一次。

### 8.2 已准备的改动与用例

| 项目 | 隔离候选的行为 | 本批新增验收点 |
|---|---|---|
| A1.1 | 保存逻辑（原路径 `../artifacts/screen-a1-d1-20261227-1440/candidate/web-src/modules/runtime/peripheral-save.js`）汇总 16 路数据及 4 路同步、时钟引脚，拒绝缺失、非整数、越界和互相重复的值。只在档案匹配时使用直连固定项和 OSPTek 固定接线。板级适用性仍由既有预检和固件判断 | 分别移除 D0、D15、DE、VSYNC、HSYNC、PCLK，覆盖空、负、小数、越界、数据与控制脚重复、GPIO 0 和修复后载荷。专板缺少固定控件或固定值被改时使用档案值 |
| A1.2、A1.3 | 背光输入只切换通道与极性区域，触摸只更新传输、SPI 下限、校准及显隐。保留自定义提示时长和 RGB 时序。继续使用原档案切换逻辑，历史驱动、触摸或初始化序列不支持时提示并阻止提交 | 73 ms、手改时序、背光空值与重连、无触摸往返、显式超频，同 ID 切换 ST7701、直连、SPI 和回切，新表单恢复 30 ms，错误专板拒绝 |
| A1.4 | 外设入口（原路径 `../artifacts/screen-a1-d1-20261227-1440/delta-b/web-src/modules/runtime/peripherals.js`）按原表单会话接收描述符，旧会话结束后仅失效对应缓存。有替代会话时串行补取，闭窗不补取。沿用 `pendingSave`，在预检结果回填和实际保存前检查表单变化 | 旧模块、被替换的描述符和关闭后迟到响应不得改表。预检中编辑后，成功响应和旧固件 404 回退均不得发出写入 |
| D1 | 面板生命周期（原路径 `../artifacts/screen-a1-d1-20261227-1440/candidate/web-src/modules/runtime/screen-panel.js`）先失效 `loadId`，再通过已有清理路径（原路径 `../artifacts/screen-a1-d1-20261227-1440/candidate/web-src/modules/runtime/screen-panel-geometry.js`）撤销指针、排序和预览，停轮询、刷新草稿。同页取消仍重绘。浏览器从往返缓存恢复时，已加载的面板重绘，初次加载中断的面板重取 | 离页无新曲线请求，过期成功和失败回调不覆盖历史或写 DOM，监听器释放、配置和撤销栈不变。重复返回只保留一份 8 秒轮询，普通页面显示不触发重复加载 |

### 8.3 交给 00 的判定清单

1. 优先执行新增的屏幕表单用例（原路径 `../artifacts/screen-a1-d1-20261227-1440/candidate/test/unit/test_screen_profile_web.cjs`）与设计器生命周期用例（原路径 `../artifacts/screen-a1-d1-20261227-1440/candidate/test/unit/test_screen_editor_order_sleep.py`）。前者在 390 px 源码与 1440 px 压缩版加载两个真实模块，后者在源码和压缩版运行离线模型与请求替身。其余按第 7.1 节和清单 `related` 核对有效收据。专板与通用版分别记录。
2. 对照同一组合应用补丁前后。A1 两个 Web 源文件含 05-b 合计增加 2,121 B，D1 增加 324 B，均为未压缩源码字节。先看两档外设脚本是否跨块、五项屏幕组能否保持在 56,320 B 内，再看常规和四开共享预算、原 G4、真实文件系统及资源变化。未改固件 C++、依赖、分区、编译宏或常驻设备任务。禁止用源码差额推算 Flash、RAM 或浏览器堆收益。
3. 若验收失败，按输入清单定位 A1 或 D1 及对应测试，仅回退相关差量，保留 02、04、06、07 成果。不得将候选 f 的已通过项目直接计入新输入，不放宽阈值。实物及 8 / 24 / 72 小时长期窗口分列，模拟回调不能据此判定通过。

### 8.4 首轮实跑与问题定位

00 的 screen-a 总表（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/summary.json`）和结束收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/ended.json`）显示，15:01:35～15:01:38，输入前后一致为 `7a59d4231ed7`。五个模块执行 57 项，整组退出 1。已核对各入口与日志摘要，保留失败，续验只覆盖相关差量。

| 范围 | 本次结果 | 证据与后续 |
|---|---|---|
| D1 编辑器 | 10 项通过 | 实际用例（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/screen_editor_order_sleep.log`）含 `test_leaving_cancels_without_redrawing_or_starting_history_loads` 和取消手势清理。源码与压缩版在同一组断言中运行，计作 10 项 |
| 关联模块 | 运行时 9 项、生命周期 21 项通过 | 面板运行时（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/screen_panel_web_runtime.result.json`）、DOM 生命周期（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/web_dom_lifecycle_contract.result.json`）。与编辑器合计 40 项，输入未变时复用 |
| 外设表单 | 9 项中 3 项失败 | 外设契约收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/peripheral_web_contract.result.json`）。目录请求及函数签名两项由 05-b 处理。另一次失败在 `web-form-budget-harness.js:225`，旧测试在背光和触摸节点寻找整表刷新回调，取到空值 |
| P1 保存预检 | 8 项中 1 项失败 | P1 收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-a/report/p1_peripheral_web_contract.result.json`）。原断言依赖 `t('peri-confirm-save', …)`。04 专项（原路径 `../artifacts/coordination-20261226-2233/04.md`）负责语言映射及确认逻辑的对应断言，05 不重复修改 |

**05-c2 为测试修正。** 最终补丁（原路径 `../artifacts/screen-a1-d1-20261227-1440/05-c2-form-bindings.patch`）及输入清单（原路径 `../artifacts/screen-a1-d1-20261227-1440/inputs-05-c2.json`）仅涉及 `test/helpers/web-form-budget-harness.js`，`97a21659f67f → 7a6da65213c1`。已包含 05-c 及 SPI 节点的 `closest` 模拟，禁止叠加旧版。保留后端、驱动各一次刷新和重复绑定检查。加载真实保存模块独立检查触摸传输、SPI 下限、背光 GPIO 0 及空值，两个区域互不重置。生产资源不包含此测试文件。

**A1 首批浏览器实跑。** 00 的 forms-a 外层收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-a/ended.json`）在 15:16:03 退出 0。脚本收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-a/report/forms-of1qgz37/forms.result.json`）与实际输出（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-a/report/forms-of1qgz37/forms.log`）显示 `test_screen_profile_web.cjs` 已执行，覆盖源码、压缩、裁剪及 MCP。已核实内外层日志摘要及输入清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-a/report/inputs.json`）。此时 `peripherals.js` 仍为 `41bfe6fb871c`，不能据此判定 05-b 通过。

**追加合流已核对。** 15:46:59 05-b 已合入（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-b/done.json`），15:47:00 05-c2 已合入（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-c2/done.json`），七个文件与各自最终清单逐项匹配。00 接着合入 04 预检断言（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-pref/done.json`）和 06 冻结版差异（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-06-i/done.json`）。复验输入为 `6cabedf7c613`。其中 `peripherals.js` 由 `93a3742f1fb0` 变为 `853ec9de61cd`，差异仅增加 14 行遥控裁剪标记，05-b 行为保留。其余六件摘要未变。

**外设契约已复验。** screen-b 结束收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-b/ended.json`）与17 项结果（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-b/report/summary.json`）记录 15:57:47 退出 0。已核对日志、入口摘要及前后输入。原四个失败用例在外设表单 9 项（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-b/report/peripheral_web_contract.log`）和P1 预检 8 项（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-b/report/p1_peripheral_web_contract.log`）逐项显示 `ok`。首轮 40 项和续验 17 项是两批记录，禁止写成同一输入一次实跑 57 项全通过。

**A1 合流版浏览器复验通过。** forms-b 外层收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-b/ended.json`）确认 `6cabedf7c613` 前后一致，16:50:13 退出 0。新输入（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-b/report/inputs.json`）与合流清单匹配，包括表单脚本、保存模块、加上 06 标记后的外设入口及两份压缩相关脚本。实际运行（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-b/report/forms-m8g2fz3d/forms.result.json`）的 Web 输入摘要为 `37da5825e9b3`，输出（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-b/report/forms-m8g2fz3d/forms.log`）确认源码、压缩版、裁剪和 MCP 通过。05-c2 的真实模块回调由前述外设契约中的 `refill` 验证。

**关联用例。** 16:52 screen-extra（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/screen-extra/report/summary.json`）的安全与页面约束 9 项、编辑器保存 8 项、资源受限首屏请求 3 项全部通过。private-a（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/private-a/report/private-3twh4xfn/private.log`）的两个发布模块私有属性用例通过。对应外层收据均为 `6cabedf7c613`，已核对前后输入与退出码。

**语言补充项。** 同一组作业中的 static-a（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/static-a/report/summary.json`）退出 1。其中 英文校验（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/static-a/report/validate-i18n.log`）指出 A1.1 的“且引脚不能重复”缺少翻译。00 已合入 04-static（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-static/done.json`），在 `messages.json` 用整句 `peripheral.save.rgb.distinct.pins` 说明 20 个信号须分别配置不同 GPIO，同时登记语言测试入口。**05-d 单词条草案已作废，不得叠加。** 第三项为资源清单缺失。以上三项均已按生成顺序复验通过，见第 8.6 节。

**D1 复用依据。** 比对首批清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-a/plan.json`）与对齐清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-06-i/plan.json`），离页测试、面板运行时测试、屏幕主模块、几何、模型、模块加载器、共用工具与依赖锁文件摘要未变。`scripts/minify-js.js` 的启动包处理有变化，离页用例实际调用的 `minifyJS(src)` 函数文本摘要两版均为 `b5bede82974e1453`。复用首轮对应离线结果，发布 Web 和站点导出仍按各自输入验收。

### 8.5 资源和稳定性边界

06 原始冻结版的主机契约（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/host-contract.result.json`）与Native（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/native.result.json`）分别报告 394 项、2,533 项通过，内外层退出 0，日志摘要匹配。原始版没有本批 05 的七件合流文件组合，其主机及 Native 数量不并入 05 复验。

**06 的 C3 F4R0。** 16:25 双链构建（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/build-esp32c3-F4R0.result.json`）退出 0，资源审计（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/esp32c3-F4R0-resources.json`）退出 2，唯一阻塞项为 `app`。下表单位为 B，原 G4 基线取同一份报告的 `reference`，中间列取 08:14 批次（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/esp32c3-F4R0-resources.json`）。

| 指标 | 原 G4 基线 | 08:14 批次 | 06 冻结 i | 相对原基线 |
|---|---:|---:|---:|---:|
| 应用 Flash 长度 | 3,324,096 | 3,329,552 | 3,328,032 | +3,936 |
| 单槽剩余 | 83,776 | 78,320 | 79,840 | −3,936 |
| 静态 RAM | 63,668 | 63,500 | 63,500 | −168 |
| Web gzip | 316,108 | 314,892 | 308,230 | −7,878 |
| LittleFS 可用 | 200,704 | 200,704 | 212,992 | +12,288 |

这份输入的 `screenPanel=false`，屏幕组为 0 B。应用较 08:14 缩小 1,520 B，仍超过原基线，不能用 LittleFS 节省抵扣。该档没有 05 合流输入，不能将应用差额归因于 A1、D1，也不能据此推断合流版的外设脚本体积。06 的后续环境按矩阵事件（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-1/events.log`）分别记录。

在合流副本中，离页先使当前代次失效，轮询计时器清除并置空，指针沿用既有清理函数。历史读数写入还须同时匹配代次和请求对象。返回时先清掉已有计时器，仍按 8 秒轮询且避开隐藏页。离线测试覆盖挂起请求的成功与失败、同页取消、重复返回及往返缓存恢复。该证据不能证明长期堆使用趋势或实际硬件反馈。

同一版本的设备长稳仍须按[稳定性阈值](../scripts/device-stability-thresholds.json)单列 8 小时 Web、24 小时及后续 72 小时窗口。关注内部堆、最大连续块、任务栈、PSRAM、请求失败与业务读回。没有匹配证据时保持待验，禁止拼接其他版本窗口。COM12 不纳入本专项。

### 8.6 合流后的 Web 资源与追加复验

**合入范围。** 00 的合流清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-static/plan.json`）对应 `6e02124e4e39`，Web 输入为 `1d222f368ae5`。对照 06 对齐时清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-06-i/plan.json`），四份业务脚本、两个用例和一个表单夹具的摘要均未变。此处“已合入”限于主协调的隔离副本 `tmp/fastbee-c1441`。主检出这七份文件尚未与副本一致，回迁由 00 统筹，避免覆盖并行修改。

**静态复验。** recheck-b（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/recheck-b/report/summary.json`） 的英文校验和测试登记退出 0。Web 生成后，资源清单质量检查（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/extra-a/report/extra-wcp41rl9/test-web-quality-gate.result.json`）、C3 和 S3 两档的动态文案、传输检查均退出 0。语言组汇总（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-languages-b/report/summary.json`）中 `locale-a` 与 `profiles-a` 退出 0，`extra-a` 因 C3 中文启动增长退出 1。四个子任务和外层日志摘要均与收据相符。

**实测分档。** 下表取 00 保留的资源树和各档收据。单位为 B。共享余量取 `originalSharedMargin`，不计附加预留。外设两列是 `peripheral-save.js.gz` 与 `peripherals.js.gz` 的实际长度。显式中文和默认构建分列。

| 环境与语言 | Web gzip | 共享占用 | 共享余量 | 屏幕组 | 保存脚本 | 外设入口 |
|---|---:|---:|---:|---:|---:|---:|
| C3 F4R0 默认（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/locale-a/report/c3-plain.json`） | 307,410 | 297,699 | 20,653 | 0 | 11,025 | 15,082 |
| C3 F4R0 中文（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/locale-a/report/c3.json`） | 307,423 | 297,729 | 20,623 | 0 | 11,025 | 15,082 |
| C3 F4R0 英文 | 291,035 | 281,804 | 36,548 | 0 | 10,411 | 14,355 |
| S3 F8R8 中文（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/locale-a/report/f8.json`） | 369,883 | 304,158 | 9,586 | 56,207 | 12,074 | 13,619 |
| S3 F8R8 英文 | 350,883 | 287,847 | 25,897 | 53,981 | 11,407 | 13,019 |
| S3 F16R0 默认（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/r0.json`） | 369,599 | 303,866 | 9,878 | 56,207 | 11,810 | 13,619 |
| S3 F16R0 三工具开启（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/r0-tools.json`） | 373,070 | 307,334 | 6,410 | 56,207 | 11,810 | 13,619 |
| S3 F16R8 中文（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/locale-a/report/s3.json`） | 376,472 | 310,793 | 2,951 | 56,207 | 12,074 | 15,116 |
| S3 F16R8 英文 | 357,095 | 294,105 | 19,639 | 53,981 | 11,407 | 14,388 |

- 另核对 F16R8 的 off（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/off.json`）、only-csi（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/only-csi.json`）、only-now（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/only-now.json`）、pair（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-a/report/pair.json`）。共享余量依次为 6,456、4,636、6,459、3,710 B，屏幕组均为 56,207 B。各组合以收据中的 `features` 为准，不替代 06 四开档。
- **屏幕组余量较小。** S3 默认和中文余 113 B，英文余 2,339 B，C3 未带屏幕组。相较 06 冻结 i，S3 屏幕组从 56,166 增至 56,207 B。其中面板主脚本从 16,007 增至 16,048 B，几何及模型脚本仍为 12,522、16,195 B。保留离页保护，不为压缩 41 B 删除失效检查。
- **文件分配边界。** 对照第 4 节，F16R0 默认和 F16R8 中文的保存脚本分别增加 163、146 B，距 12,276 B 估算线仍余 466、202 B。外设入口分别减少 78、82 B。几何脚本仍高于该线 246 B。未见这几项因合流新增跨块，实际 LittleFS 可用量须看对应打包报告。
- **整版增长门槛。** 按第 2.2 节旧上限作风险对照，F16R0 默认低 1,023 B，F16R8 显式中文高 1,229 B。后者比 06 推荐版多 2,518 B，包含工具、语言和表单等多项差异。没有仅切换 05 的同输入对照，不能据此分摊增量。共享及屏幕预算合格也不能代替同版本 G4、应用 Flash、静态 RAM 或运行时内存验收。

**首页问题定位。** C3 启动预算（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/extra-a/report/extra-wcp41rl9/c3-budget.log`）记录 `B: startup growth`。默认 A 到中文 B 的六资源合计 56,386 → 56,387 B，七资源合计 57,861 → 57,862 B。七项中只有 `index.html.gz` 增加 1 B。两份外设脚本分别与 A 同摘要，屏幕组未生成。已由 04 提供首页修正，00 单独合入（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-boot/done.json`），05 不改外设逻辑或放宽阈值。

**复验边界。** 17:29:31 合入的 `9ac0f020522d` 只改动语言处理及相应用例，七份 05 文件仍与第一轮合流复验一致。中文续验（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-zh1/plan.json`）由 00 统一完成，结果见第 8.7 节。

### 8.7 中文首页续验与主检出核对

**C3 启动门槛已恢复。** 17:43:17，00 的 group-zh1（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-zh1/report/summary.json`） 五项均通过。已比对英文校验、中文生成、C3 启动预算、C3 和 S3 动态渲染五个子项及外层的日志摘要、退出码和前后输入。合流源为 `9ac0f020522d`，Web 为 `999c81df7532`。预算收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/budget-c3-b/report/c3-budget-7zumucvn/c3-budget.result.json`）明确记录了复用的默认 A、英文 C 和重建的中文 B 树。浏览器记录（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/budget-c3-b/report/c3-budget-7zumucvn/c3-budget.log`）的 `problems` 为空。以下单位均为 B。

| C3 F4R0 | 启动 6 项 | 启动 7 项 | Web gzip | 共享余量 |
|---|---:|---:|---:|---:|
| 默认 A（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/zh-only/report/c3-plain.json`） | 56,386 | 57,861 | 307,410 | 20,653 |
| 中文 B 修正前 | 56,387 | 57,862 | 307,423 | 20,623 |
| 中文 B 修正后（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/zh-only/report/c3.json`） | 56,315 | 57,790 | 307,352 | 20,694 |
| 英文 C | 55,171 | 56,646 | 291,035 | 36,548 |

逐文件对比 `locale-a` 与 `zh-only`，三档中文资源分别有 54、60、62 个文件，只有首页和 Service Worker 摘要变化。C3 首页 5,094 → 5,022 B，启动较 A 少 71 B。SW 917 → 918 B，因此中文整包 gzip 比此前少 71 B。两份外设脚本、屏幕资源和英文树均未变。

20:01，00 在同一合流输入上完成 C3 双语 MQTT（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/mqtt-bc/result.json`）及外层复验（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-mqtt/report/summary.json`）。内外层均退出 0，前后输入及日志摘要一致。只覆盖离线场景，不代表实际 MQTT 业务负载或长稳。

| S3 显式中文 | 首页变化 | SW 变化 | 新 Web gzip | 新共享余量 | 屏幕组 |
|---|---:|---:|---:|---:|---:|
| F8R8（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/zh-only/report/f8.json`） | −76 | +1 | 369,808 | 9,661 | 56,207 |
| F16R8（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/zh-only/report/s3.json`） | −75 | −2 | 376,395 | 3,028 | 56,207 |

F16R8 中文与旧 G4 gzip 参考的差距从 +1,229 收窄到 +1,152 B。实际默认固件须以同一输入的应用长度、PIO 静态 RAM、文件系统可用量和 gzip 共同判断。构建器的共享预算与整版增长门槛口径不同。中文首页增长问题已关闭，保留第 8.6 节原始失败供追溯。

**17:50 回迁前快照，最终核对见第 8.10 节。** 已分别读取 00 合流前清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-06-i/source.json`）、00 合流后清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-boot/plan.json`）、主检出与隔离副本的七份原始文件。下表列 SHA-256 前 12 位。17:50 主检出七件都与 06 冻结基线相等，00 隔离副本七件均与通过定向验收的目标相等。此时只有其他专项的回迁收据。不得重放首批、05-b、05-c 或 05-d。

| 文件 | 主检出基线 | 已验合流版 | 05-e 候选 |
|---|---|---|---|
| `peripheral-save.js` | `377f6edcb1fd` | `283d9d9818b0` | `0cfb2fb6d4d9` |
| `peripherals.js` | `e38ebe8a5b41` | `853ec9de61cd` | `124bd0756e85` |
| `screen-panel.js` | `1dd5f44e5692` | `135d65ddb5d6` | 不变 |
| `screen-panel-geometry.js` | `e15caab4c1e7` | `69ebed13edad` | 不变 |
| `test_screen_editor_order_sleep.py` | `5078f0d74dbc` | `2041165cf942` | 不变 |
| `test_screen_profile_web.cjs` | `02ee7833b0fc` | `0467a7172b0c` | `5718bb134626` |
| `web-form-budget-harness.js` | `97a21659f67f` | `7a6da65213c1` | 不变 |

### 8.8 追加修复 05-e

本次静态复核发现两条遗漏路径。已交付隔离补丁（原路径 `../artifacts/screen-a1-d1-20261227-1440/05-e-form-reentry.patch`）和三件清单（原路径 `../artifacts/screen-a1-d1-20261227-1440/inputs-05-e.json`）。仅在 `9ac0f020522d` 合流版上使用，保留 06 的遥控裁剪标记和 04 的翻译。禁止用候选整文件覆盖并行修改。

1. **预检、写入期间重开同一窗口。** 原保存忙标志只记录真假。重开时因忙标志仍在，按钮可能保留“预检中”且可点击。失效预检直接返回，旧写入结束还可能替换新窗口文案。保存模块（原路径 `../artifacts/screen-a1-d1-20261227-1440/delta-e/web-src/modules/runtime/peripheral-save.js`）改用既有忙标志记录会话，所有退出路径共用释放操作。外设入口（原路径 `../artifacts/screen-a1-d1-20261227-1440/delta-e/web-src/modules/runtime/peripherals.js`）在原可用性判定中保留保存互斥。新会话重置文案，原请求结束后按当前类型、加载状态及档案重新判断能否保存，不重发旧请求。
2. **历史配置驱动控件缺失。** 旧拒绝分支会向空节点赋值。现仅在有节点时清空选择，复用“不支持所选显示或触摸组合”提示，继续禁止提交，不默认换驱动。

浏览器用例（原路径 `../artifacts/screen-a1-d1-20261227-1440/delta-e/test/unit/test_screen_profile_web.cjs`）沿用原 390 px 源码及 1,440 px 压缩版入口，补充预检 200 和 404 时重开、双击禁止第二次请求、写入后迟到响应、加载结束恢复、缺驱动控件时回填和保存均拒绝。两个生产脚本未压缩字节变化为 −14 和 +53 B。无新增依赖、常驻定时器、固件任务或分区调整。实际 gzip、占块及通过状态以 00 新收据为准。

**定向复验通过。** 00 在 `d9a978b88814` 上执行 六组检查（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-form-e/report/summary.json`）。`forms-e`、`private-e`、`contracts-e`、`security-e`、`i18n-e`、`form-web-e` 的 `result.json` 与 `ended.json` 均为 0，前后签名与日志 SHA-256 匹配。内层表单收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/forms-e/report/forms-2gux89u7/forms.result.json`）及日志确认源码、压缩版、裁剪版和 MCP 路径通过。D1 复用原离页回归。原固件队列 `9ac0f020522d` 早于新增三件，以下按输入分别记录。

### 8.9 推荐版整机资源复核（05-e 前）

**S3 F16R8 双链通过，原 G4 仍为 HOLD。** 18:17:08，00 的 s3-base-a 外层记录（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-base-a/result.json`）、双链构建（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-base-a/report/build.result.json`）、资源报告（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-base-a/report/resources.json`）和恢复记录（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-base-a/report/restored.json`）齐全。合流输入 `9ac0f020522d`，固件输入 `0009f485e2c1`。已核实前后输入、三层日志摘要、比较报告与镜像收据摘要。以下按 06 的 G4 判定条件（原路径 `../artifacts/ai-screen-r02-20261227-1330/audit_r02.py`）对照原始 PIO 基线（原路径 `../artifacts/firmware-onboarding/20261223-1040/before-pio3-esp32s3-F16R8/esp32s3-F16R8-verified.json`）。这是已有数据复算，00 的 `REFERENCE` 和 Web `WITHIN_LIMIT` 只代表各自检查范围。

| 指标（B） | 原 G4 参考 | 08:14 PIO（原路径 `../artifacts/coordination-20261226-2233/acceptance-20261227-0814/esp32s3-F16R8-resources.json`） | 本次 PIO | PIO 较原基线 | 同版 IDF |
|---|---:|---:|---:|---:|---:|
| 应用镜像长度 | 4,280,144 | 4,216,928 | 4,175,168 | −104,976 | 4,168,208 |
| 单槽剩余 | 3,059,888 | 3,123,104 | 3,164,864 | +104,976 | 3,171,824 |
| 静态 RAM | 105,000 | 104,728 | 104,712 | −288 | 104,512 |
| Web gzip | 375,243 | 382,643 | 376,452 | **+1,209** | 376,452 |
| LittleFS 占用 | 593,920 | 606,208 | 593,920 | 0 | 593,920 |
| LittleFS 剩余 | 1,437,696 | 1,425,408 | 1,437,696 | 0 | 1,437,696 |

- 分区仍为两个 7,340,032 B 应用槽，PIO 静态 RAM 容量 327,680 B。PIO 日志的 Flash 使用量 4,174,771 B 与应用镜像长度计量不同。G4 采用后者，不以固定 16 MiB 合并镜像长度计算。IDF 列只描述同版另一条构建链。
- 相对 08:14，应用减少 41,760 B，静态 RAM 减少 16 B，LittleFS 多余 12,288 B，已补齐原余量缺口。Web gzip 减少 6,191 B，仍比原上限多 1,209 B。含清单及非 gzip 文件的 Web 总量 382,658 B，共享占用 310,773 B。原共享预算余 2,971 B，未借附加预留。
- 该档为通用 S3 推荐版，区别于第 8.7 节的显式中文包、CSI 和 ESP-NOW 定制包。收据的 `hardware`、`runtime` 均为 `NOT_RUN`。静态 RAM 差值不能外推到运行时峰值、连续块或浏览器堆。

#### 8.9.1 增长定位

59 项逐文件对照（原路径 `../artifacts/screen-a1-d1-20261227-1440/s3-base-a-web-bytes.json`）使用旧日志（原路径 `../artifacts/firmware-onboarding/20261223-1040/before-pio3-esp32s3-F16R8/esp32s3-F16R8.log`）中累计 gzip 数的相邻差、06 冻结 i 字节清单（原路径 `../artifacts/ai-screen-r02-20261227-1330/sizes-i/base-bytes.json`）及本次 PIO 的实际文件。旧版逐件长度与原归档一致，本次 59 项均与镜像内摘要相符。

| gzip 分组（B） | 旧 G4 | 06 冻结 i | 00 合流 | 较旧 G4 | 较 06 |
|---|---:|---:|---:|---:|---:|
| 屏幕五项 | 48,078 | 56,166 | 56,207 | +8,129 | +41 |
| 保存脚本及外设入口 | 25,225 | 27,126 | 27,190 | +1,965 | +64 |
| 其余 52 项 | 301,940 | 290,662 | 293,055 | −8,885 | +2,393 |
| 合计 | 375,243 | 373,954 | 376,452 | +1,209 | +2,498 |

相对旧基线，几何脚本增加 6,190 B，主要增量在本批开始前已存在。相对 06，几何脚本未增，面板主脚本 +41 B，保存脚本 +146 B，外设入口 −82 B。这七项净增 105 B。即使全部收回，仍差 1,104 B。该对照包含多项合流输入，不能视为单独启停 A1 或 D1 的实测。

相对 06 冻结 i 的其余增量包括 `device-control-view.js.gz` +1,688 B、`periph-exec-sensor.js.gz` +729 B、`network.js.gz` +657 B。02 的逐件复核（原路径 `../artifacts/coordination-20261226-2233/02.md`）确认同档三工具全关为 372,981 B，前两项开启为 375,729 B，三项开启为 376,452 B。全开较全关净增 3,471 B，与 06 对照使用的基线不同。已排除重复改写绘图、删减缺测检查或关闭用户功能来通过门槛。屏幕组仍余 113 B，外设保存脚本仍低于三块估算线，实际文件系统余量已恢复。保留 RGB、专板识别、失败拒绝和离页保护，不为原 G4 盲删兼容逻辑或调整分区。

#### 8.9.2 C3 与回迁依赖

06 的 C3 F4R0 第 8.5 节记录的是第一批结果，当时阻塞项是应用增长 3,936 B。六组同对象比较中，分区链接试验（原路径 `../artifacts/ai-screen-r02-20261227-1330/rv32split.json`）的节长度合计减少 1,788 B。关闭早期内联（原路径 `../artifacts/ai-screen-r02-20261227-1330/rv32-late/result.json`）和缩小内联范围（原路径 `../artifacts/ai-screen-r02-20261227-1330/rv32-tiny/result.json`）各以 193 份源文件做诊断，节长度反增 11,336 B 和 109,778 B。均不替代完整应用及 RAM 实测。后续以 06 的新冻结清单和完整审计为准，不把首页门槛关闭计作固件 G4 通过。

18:49，06 的回调及分配检查（原路径 `../artifacts/ai-screen-r02-20261227-1330/route-pilot-test.result.json`）退出 0，三组覆盖复制、两实例及回调零堆分配。初版对象试编（原路径 `../artifacts/ai-screen-r02-20261227-1330/rv32-route-test.result.json`）退出 1，06 已记录相邻头文件搜索路径问题。此候选限 4 MiB C3/C6 且 OTA 关闭的组合，不据此更改 S3 结论。

06 随后在第二次重链结果（原路径 `../artifacts/ai-screen-r02-20261227-1330/rv32-route03/result.json`）中复用九个替换对象，节长度合计减少 8,828 B。第二批冻结（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/freeze.json`）于 20:16:21 完成，980 项构建输入 `d56cec61a071`，1,288 项测试及比较输入 `22da6aa0fdbe`。不包含本批 05 合流七件。已复核定时及显示 787 项（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/timer-display.result.json`）、Native 2,533 项（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/native.result.json`）、用例登记（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/verify-release.result.json`）及路由清单（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/verify-routes.result.json`）退出 0，日志摘要相符。20:43:55 按 00 要求在 Native 完成后、C3 排入前安全分段（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/events.log`），保留该断点，不据此认定新 C3 应用通过或失败。

**C3 F4R0 整版静态门槛已通过。** 21:15:35，06 在 20:46:35 接续的第二批构建（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/build-esp32c3-F4R0.result.json`）、审计（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/audit-esp32c3-F4R0.result.json`）与外层（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/outer-esp32c3-F4R0.result.json`）均退出 0，日志摘要相符。资源报告（原路径 `../artifacts/ai-screen-r02-20261227-1330/batch-2/esp32c3-F4R0-resources.json`）为 `STATIC_PASS`，没有阻塞项。与 05 合流的 S3 结果分列。

| C3 F4R0 指标（B） | 第 1 批 | 第 2 批 | 第 2 批较原 G4 |
|---|---:|---:|---:|
| PIO 应用 | 3,328,032 | 3,319,216 | −4,880 |
| 单槽剩余 | 79,840 | 88,656 | +4,880 |
| PIO 静态 RAM | 63,500 | 63,500 | −168 |
| Web gzip | 308,230 | 308,228 | −7,880 |
| LittleFS 剩余 | 212,992 | 212,992 | +12,288 |

实际应用较第一批减少 8,816 B。第二批 IDF 应用 3,311,280 B，静态 DRAM 63,156 B。PIO ELF 段合计 63,497 B，G4 仍按原日志的 63,500 B 对照。无屏构建 `screenPanel=false`，屏幕组 0 B。该收据只关闭 C3 这一档，不能外推至其他九档、05-e 或实机长稳。第二批最新逐档结果见[两级资源计划](two-level-resource-optimization-plan-20261226.md)第 8.9.5 节。

**05-e 接收顺序回顾。** 18:18 主协调确认已收到摘要 `78037a13e18a`。按现有队列（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/batch-fw1/progress.log`）先完成三组固件及浏览器检查，再单独接收 05-e，并保留原输入收据。收到补丁、合入隔离副本、定向通过与主检出回迁分开记录。

#### 8.9.3 同输入定制版对照

18:48:20，CSI 外层（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-csi-a/result.json`）与资源收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-csi-a/report/resources.json`）退出 0，状态 `STATIC_WITHIN_LIMITS`。已核对原始日志与镜像收据摘要、恢复输入（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-csi-a/report/restored.json`）及推荐版对照。下表单位为 B，应用和静态 RAM 取两链各自的值，增量相对同链推荐版。定制版有独立限额，不并入原推荐版 G4。

| 档位 | PIO 应用 / 增量 | PIO 静态 RAM / 增量 | IDF 应用 / 增量 | IDF 静态 RAM / 增量 | gzip / 增量 | LittleFS 剩余 |
|---|---:|---:|---:|---:|---:|---:|
| CSI | 4,185,696 / +10,528 | 105,000 / +288 | 4,179,584 / +11,376 | 104,824 / +312 | 378,276 / +1,824 | 1,437,696 |
| ESP-NOW（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-now-a/report/resources.json`） | 4,187,760 / +12,592 | 105,000 / +288 | 4,181,920 / +13,712 | 104,816 / +304 | 376,453 / +1 | 1,437,696 |

CSI 原共享预算余 1,148 B，ESP-NOW 余 2,971 B。两者硬件和运行时验收均为 `NOT_RUN`。首段（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/batch-fw1/progress.log`）按计划在 CSI 后让锁。续验队列（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/batch-fw2-run/progress.log`）包含同版 MQTT、ESP-NOW、成品资源和浏览器检查。

**ESP-NOW 构建成功，定制门槛 HOLD。** 20:43:06，外层（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-now-a/result.json`）及双链检查均退出 0，配置已恢复（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/s3-now-a/report/restored.json`）。应用与静态 RAM 增量均在限额内。逐文件比较同版推荐包，只有 `index.html.gz` 5,120 → 5,122 B、`sw.js.gz` 918 → 917 B 和未压缩清单 2,863 → 2,862 B 发生变化。总量持平，但 gzip 净增 1 B，超过该定制档零增长要求。屏幕和外设脚本摘要一致。此项与已关闭的 C3 中文启动增长、推荐版原 G4 是三个独立判断。

成品对照（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/profiles-fw/report/firmware-thkd9l_7/comparison.json`）以同一原因退出 1。00 的版本差异核对（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/fw/now-version-audit.json`）显示 59 个 gzip 文件中 57 个字节一致，改变的两个文件解压后只有版本串不同。保留失败及真实版本，禁止修改产物或重编挑选有利的压缩长度。

### 8.10 追加复验与回迁记录

首组成品浏览器结果（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/browser-a/report/browser-f5jefezk/finished.json`）对应 `9ac0f020522d`，九个子项中八个通过。四项屏幕场景（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/browser-a/report/browser-f5jefezk/ui-screen.log`）覆盖模板拖拽、取消与外部释放、草稿防抖前重载、刷新后保留页面与选择。唯一失败为 locale-recovery（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/browser-a/report/browser-f5jefezk/locale-recovery.log`），交 04 独立定位。该组不覆盖 05-e 或后续 JC 拖拽样例。

20:55:12，00 合入 05-e（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-e/done.json`），候选清单（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-05-e/plan.json`）为 `d9a978b88814`。按第 8.7 节的新旧摘要核对七件，隔离副本 7/7 一致，当时主检出仍为合流前版本。按定向队列（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/pack-form-e.json`）复验表单、私有名、外设、P1、DOM、权限、语言和 Web 资源。

#### 8.10.1 回迁与用例

22:28:42，00 在 `ai-assistant` 本地合入 84 件，同时核对 30 件保护输入。按交付清单（原路径 `../tmp/fastbee-merge00-2223/transaction/delivered.json`）复查，表中七件均与隔离副本和 05-e 清单一致。摘要前 12 位如下，完整值见逐件核对（原路径 `../artifacts/screen-a1-d1-20261227-1440/2205-review/review.json`）。首批 `f1e06d2224b0`、05-b `797b23eb0a0b`、05-c2 `df0e4551098e`、05-e `78037a13e18a` 已包含。旧 05-c 和已由 04 完整翻译替代的 05-d 不再套用。

| 文件 | 05-e 回迁 | 22:39 主检出 |
|---|---|---|
| `test/helpers/web-form-budget-harness.js` | `7a6da65213c1` | 同左 |
| `web-src/modules/runtime/peripheral-save.js` | `0cfb2fb6d4d9` | 同左 |
| `web-src/modules/runtime/peripherals.js` | `124bd0756e85` | 同左 |
| `web-src/modules/runtime/screen-panel.js` | `135d65ddb5d6` | 同左 |
| `web-src/modules/runtime/screen-panel-geometry.js` | `69ebed13edad` | C1 `f2c9fca4a072` |
| `test/unit/test_screen_editor_order_sleep.py` | `2041165cf942` | C1 `3c665f1873b3` |
| `test/unit/test_screen_profile_web.cjs` | `5718bb134626` | 同左 |

- [表单用例](../test/unit/test_screen_profile_web.cjs)覆盖 RGB800 切回 SPI 后清理 RGB 档案和恢复默认值、旧配置回填、驱动控件缺失或显示触摸组合不支持时拒绝保存、200 / 404 预检期间重开、禁止重复提交及迟到响应隔离。
- [离页用例](../test/unit/test_screen_editor_order_sleep.py)核对取消拖动后无多余历史查询、旧响应失效、轮询只恢复一份、草稿与原布局、撤销重做。新加的 C1 拖动分支由 00 单独复验。
- 04 在 `c53c657af994`（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/layer-04-recovery/plan.json`） 仅修正 `scripts/test-web-locale-recovery.cjs`，主检出和合流副本均为 `bf31eb89eadc`。22:39 group-lang-04（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/group-lang-04/plan.json`） 已排队，未见该组与 `recover-04` 成套结束收据。保留原浏览器 8/9。

#### 8.10.2 05-e 默认 Web 对照

三档收据和差量（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/form-web-e/report/`）分别指向 `999c81df7532 → aa53a1766fc0`。用目录中实际文件重算六棵树的 SHA-256、逐件大小变化和首屏合计，匹配报告。下表单位为 B，增量均相对各档自身前版。启动六项为首页、主 CSS、三段 JS 和 logo，七项增加 1,475 B 的 favicon。

| 推荐档 | gzip / 增量 | 启动六项 / 增量 | 启动七项 | 全文件 / 增量 | 共享 / 增量 | 原总量 / 共享余量 |
|---|---:|---:|---:|---:|---:|---:|
| S3 F16R8（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/form-web-e/report/base-plain-e.json`） | 376,477 / +25 | 56,739 / +4 | 58,214 | 382,666 / +8 | 310,781 / +8 | 15,430 / 2,963 |
| C3 F4R0（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/form-web-e/report/c3-plain.json`） | 307,428 / +18 | 56,388 / +2 | 57,863 | 313,395 / +18 | 297,717 / +18 | 47,837 / 20,635 |
| S3 F16R0（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/form-web-e/report/r0.json`） | 369,609 / +10 | 56,728 / −3 | 58,203 | 375,761 / +10 | 303,876 / +10 | 22,335 / 9,868 |

三份报告 `issues=[]`。两档 S3 的屏幕五件仍为 56,207 / 56,320 B，余 113 B。C3 不带面板。MCP 配置桥三档均为 15,678 B，S3 上限 28,032 B，C3 上限 42,880 B。C3 的 57,863 B 仅为新默认 A。第 8.7 节已关闭的中文 B 问题保留原判定，需用同一新版本 B、C 重新核对相对 A 的启动差。

按表中顺序，`peripheral-save.js.gz` 增量为 +16 / +9 / +5，`peripherals.js.gz` 为 +5 / +6 / +6，首页为 +4 / +2 / −3，SW 为 0 / +1 / +2。仅 S3 F16R8 未压缩清单减少 17 B。除此之外无文件摘要变化。三档保存脚本为 12,090 / 11,034 / 11,815 B，距离三块估算上限 12,276 B 还余 186 / 1,242 / 461 B。变化文件均未跨第 4 节估算线。**05-e 没有同版 LittleFS 实际分配、应用 Flash、镜像、静态 DRAM 和运行峰值收据。**

**整版 G4 保持 HOLD。** S3 F16R8 的 376,477 B 比原 375,243 B 多 1,234 B。较 06 冻结 i，屏幕五件 +41 B、外设两件 +85 B，其余 +2,397 B。即使抵掉前两组差额，仍比 G4 多 1,108 B。`device-control-view`、`periph-exec-sensor`、`network` 相对原 G4 为 +1,403 / +729 / +808 B，相对 06 为 +1,688 / +729 / +657 B。02 与 00 复核公共模块和最终推荐包，04 核启动，06 单列双链，07 保留已有监听治理。ESP-NOW 旧版仍超 1 B，最终须同源比较推荐包和定制包，保留各自失败证据。

### 8.11 1024 × 600 通用设计器交接

21:02 主协调追加离线核对。沿用[正式屏幕面板](../web-src/pages/screen-panel.html)、[五页样例](examples/pending/jc1060p470c/screen-layout.json)和 `WEB-PANEL-JC`，不新增编辑器或生产资源。此处只登记共用设计器端。JC 固件、分区、实物显示和触摸证据归[08 专项](jc1060p470c-integration-plan-20261226.md)，不操作 COM12，不把独立演示页面认作正式后台。

原用例覆盖 5 页、20 个组件、桌面及窄屏、全屏只读预览、图形边界和保存回读，但标题编辑后撤销，保存的是原样例。新增浏览器差量（原路径 `../artifacts/screen-a1-d1-20261227-1440/05-jc-designer.patch`）和输入记录（原路径 `../artifacts/screen-a1-d1-20261227-1440/inputs-05-jc.json`）仅扩展同一条 Playwright 用例，保留原回读文件，不手写拖拽结果。

1. 在本机回环测试页导入 schema 1 的完整布局。保留 `displayRef: null`，不推断现场显示设备 ID。保留系统网络、信号、运行时间及可用堆四个数据源，五页导航、系统操作和相机语音占位。预览不发控制、采集或媒体请求。
2. 正式画布上以鼠标拖动 `jc-home/home-network` 的右下角，再移动卡片。以逻辑像素核对 `(x,y,w,h)` 应从 `(16,352,320,232)` 经 `(16,352,256,184)` 到 `(48,376,256,184)`。其余卡片、设置和绑定须整份相等。
3. 正式保存使用 `POST /api/screen-panel/config`，检查 `expectedRevision`。独立 GET 确认版本只增一，再刷新页面，从设备模拟端重新加载，核对实际选中页面、卡片和未绑定时的未知值。下载完整布局，临时改名，重新导入同一下载包，核对二次导出及独立 GET，禁止导入自动写入。
4. 00 在独立输出目录保留原生下载包 `screen-panel-layout.json`、其中的 `jc-drag-config.json` 和 `jc-drag-readback.json`。08 仅接收通过收据对应的真实文件，用正式管理器和渲染器核对。回环浏览器通过也不能证明目标板写入、重启恢复、触摸命中或长稳。

**22:39 交接状态**　`05-jc-designer.patch` 摘要 `55ad7a76b3a1` 已回迁，`57-screen-designer.spec.ts` 从 `9ba58ee32bd5` 到 `026848b37cf1`。本次核对时 `tmp/fastbee-c1441` 仍是原用例，`group-jc-05` 和 `jc-05-drag` 尚无通过收据。第 2 项坐标为断言目标，真实拖拽交付 `NOT_RUN`。00 在新版输入验收上述四步后，另附 `handoff.json` 记录用例输入、原始下载、配置和回读摘要、版本变化、权限与范围。交给 08 时保留 `displayRef: null`、`physicalConfirmed=false`，不能以手写布局代替下载件。

**23:08 离线交付完成。** 原等待进程退出后，在同一冻结输入 `e58b3ce2e675` 上续接未开始的浏览器组。正式编辑器收据（原路径 `../artifacts/coordination-20261226-2233/combined-20261227-1441/jobs/jc-05-drag/report/handoff.json`）记录 1 项通过、无跳过。Chromium 使用 S3 的 gzip 资源，独立 GET 返回的 `home-network` 实际位置及尺寸为 `(48,376,256,184)`，最终修订号为 9。两次请求均为模拟配置保存，无媒体请求。下载包内的配置、独立回读与导入再导出结果一致。08 已核对原样例、下载件及完整摘要（原路径 `../artifacts/coordination-20261226-2233/split-20261227-2256/A-2306/jc-delivery.json`）。该组使用 C1 前的 Web 树，保留空显示绑定，未证明设备写入或实物响应。

### 8.12 条件优化核对

- **A2 与 B2 暂不扩大。** 三档共享和屏幕分组均在限额内。按 [FeatureFlags.h](../include/core/FeatureFlags.h) 和 [Web 选择入口](../scripts/build-web-modules.js)区分通用 S3、有无 PSRAM、OSPTek 和 JC。保留 ST7796、CST816D、RGB480、RGB800 的旧配置、触摸、导入与 MCP 校验。无屏包已排除设计器。几何脚本和面板页仍为 12,522、4,433 B，分别离较低估算边界 246、337 B。缺少实际分配不足或跨块收益证据，暂不分拆模块、不迁移内容。
- **C1 找到重复写入。** `_spPointerDown` 仅在多选包含当前卡且未缩放时设置 `p.group`。原循环先给组内所有卡定位，末尾再次定位主卡。补丁（原路径 `../artifacts/screen-a1-d1-20261227-1440/2205-review/05-c1-position.patch`） `656e753cbec5` 仅在循环中跳过 `el === p.element`，保留末尾主卡写入。即使列表未命中主元素，也继续按原路径更新主卡。选择为空、只有一张或缺主卡时均走原单卡路径。00 已将两件更新到主检出，前后摘要与候选用例（原路径 `../artifacts/screen-a1-d1-20261227-1440/2205-review/05-c1-position.json`）覆盖四类选择、每次有效移动每卡一次位置写入、碰撞阻止、释放保留最后合法位置、一次提交与撤销、监听清理。22:39 尚待源码与压缩版、私有名、分组预算和浏览器拖动复验，未计入 05-e。
- **C1、C2 的原测量条件，实测见第 8.13 节。** 网格移动时横纵轴仍分别旋转其他卡片。复用结果会增加临时数据，先核运行开销。当前移动只更新位置、辅助线和属性，释放时再次计算最终坐标并复核碰撞。保持无常驻循环。若 390 / 1,440 px、单卡 / 单页最大量、网格 / 自由、四个直角方向同机对照仍有长帧，再比较按帧合并。记录 JS 中位数与 P95、位置写入、长帧、DOM 和监听数。快速释放、取消、失焦、离页、丢失指针捕获、非当前指针及撤销重做须保持原语义。
- **D2、D3 修复前观察，后续实测见第 8.13～8.15 节。** `_spLoadVisibleHistories` 按来源复用在途请求，多个可见来源完成时仍可能分别重绘画布。响应写入受 `loadId` 与请求对象双重约束。离页、切换模型或拖动中不触发该回调重绘。设备变化或无法确认同机时清空历史，Wi-Fi 最多保留 10 点。相同设备删除卡片或切换来源后，旧键可能留存。先对照批量完成时的绘制次数、反复替换和保存后的来源数、请求数及静置堆趋势。若持续增加，清理需保留当前布局、草稿、撤销、重做及有效在途请求的引用，并拒绝过期回写。当前未证实泄漏，暂不增加轮询或缓存管理层。

### 8.13 12 月 28 日合流成品回环测量

采用同一 S3 F16R8 成品（原路径 `../artifacts/coordination-20261226-2233/split-20261227-2256/A-2306/web-2350-summary.json`），Web 树摘要 `3b7a4e59e7e5`。以下为 Chromium 149、DPR 1、390 与 1,440 px 的离线测量。每种负载组合覆盖网格和自由布局，以及四个直角方向。正式界面的按下与释放配合合成移动事件。每例单次及突发各预热 4 帧，再采 16 个单次帧和 8 个四连发帧。JS 计时含观测开销，帧间隔受主机调度影响。

| 拖动场景 | 例数 | 单次 JS 中位数 / P95 ms | 单次帧间隔 P95 ms | 四连发 JS 中位数 / P95 ms | 四连发帧间隔 P95 ms |
|---|---:|---:|---:|---:|---:|
| 单卡 | 16 | 0.2 / 0.3 | 16.7 | 1.6 / 2.2 | 16.7 |
| 满页 12 卡 | 16 | 0.2 / 0.3 | 16.8 | 2.3 / 3.4 | 16.8 |
| 满页多选 | 16 | 0.2 / 0.3 | 16.8 | 2.6 / 3.3 | 16.7 |

C1 / C2 样本（原路径 `../artifacts/web-i18n/20261227-2237-final-c/perf1/evidence/summary.json`）中，每次移动每张选中卡写位置一次，四连发同帧最多四次。未见 ≥50 ms 的帧间隔。释放后 48 例均无待处理拖动，全局拖动监听计数回到基线。画布所在文档中单卡结束时连接的节点为 582，满页为 758。运行时统计的总节点、监听和堆计数含分离对象，无法据此推算泄漏或真实设备内存。暂不追加 C2 合帧，不将此表解释为优化前后提速比。

D2 / D3 原始测量（原路径 `../artifacts/web-i18n/20261227-2237-final-c/history1/handoff.json`）两宽度均出现 3 个历史来源同帧完成时重绘 3 次，含一个失败的来源。移除来源与旧设备回调各触发 0 次。此项测量完成，D2 仍需优化和复验。固定三源轮换后缓存保持 3 键各 10 点，保存单源布局后仍留另外两键。静置三次时两宽度均无在途请求，连接节点各 600，监听各 114。切换设备后仅一键，Wi-Fi 信号最多 10 点，回绕和清理均生效。保留两键与持续增长分开处理，不能判作长期内存泄漏。

### 8.14 12 月 28 日同帧重绘与离页保存复验

**0227 已合入 D2 和离页保存保护，D3 与当时的整版 G4 保留 HOLD。** 02:37 主检出收据 `input-0237/delivered.json`（SHA-256 前 12 位 `b38ef2353e9c`）共八件，其中屏幕四件为面板、模型及各自用例。合入后 2,297 件摘要 `fde0cf68039e`。0227 的定向结果仅覆盖下列输入。

- **表单与拖动。** A1、D1、05-b、05-c2、05-e 沿用第 8.4、8.8、8.10 节的分批结果。05-e 六组和 2350 表单复验均退出 0，覆盖保存中重开、迟到回复与缺驱动拒绝。C1 定向 11 项通过，原联合检查另三项 Web 失败，总退出码保留为 3。2350 的 48 例实测见第 8.13 节，每次移动每张选中卡只写一次位置，未见长帧，不追加 C2 拖动合帧。
- **D2。** 历史源独立更新，仅合并绘制。执行前核对页面、设备、加载代次、当前引用及拖动状态。离页取消待绘帧，旧请求不能覆盖新结果。390 与 1,440 px 各测三源同帧完成（含一项失败），连续三帧的重绘次数均由 `[3,0,0]` 变为 `[0,1,0]`。移除来源和切换设备后旧请求均触发 0 次重绘。两版每个宽度的三源请求数均为 5、3、3，并发峰值 2。
- **保存确认（ACK）。** 旧版已复现离页后历史配置的成功回复覆盖草稿并续写布局。0227 回归只观察到原历史配置请求，草稿、未保存标记和原配置保留，保存锁释放。首个请求是否已在设备生效仍须回读。主机 D2、ACK 和官方导出均退出 0，`runtime.mjs`、`embedded.mjs` 与 2350 逐字节相同。
- **D3。** 0227 保存单源后静置三次，仍多留 2 键共 20 点，均无在途请求。未证实持续增长。五组含缓存回收的候选分别超屏幕上限 35、33、42、49、35 B，均未合入。回收时仍须保护草稿、撤销重做和在途引用。

**通用 S3 F16R8 默认推荐版。** 以下取本地 `20261227-2237-final-c`（2350）和 `20261227-2237-final-d`（0227）的 `base.json`，单位 B。共享余量按原上限计算，不计附加预留 8,192 B。

| 批次 | Web 输入 / 成品树摘要前 12 位 | gzip / 距原上限 375,243 | 屏幕五件 / 距上限 56,320 | 共享占用 / 余量 |
|---|---|---:|---:|---:|
| 2350 | `8ee5495c0968` / `3b7a4e59e7e5` | 375,013 / 230 | 56,193 / 127 | 309,336 / 4,408 |
| 0227 | `c3200156e935` / `1393fc6c1dd8` | 375,128 / 115 | 56,307 / 13 | 309,337 / 4,407 |

面板、模型和 Service Worker 的 gzip 分别增加 105、9、1 B。首页摘要变化，长度不变。两版启动六件均为 56,110 B。0227 的 `history1`、`ui-screen`、`jc1` 回环浏览器用例分别通过 2、4、1 项，无跳过。覆盖模板拖拽、取消、草稿重载和选择恢复。JC 五页 20 件的下载包、配置和两份回读与 2350 同名件逐一同摘要。初读为修订 8，移动缩放后回读与下载为修订 9，显示绑定为空。

**验收边界。** 原 R02 `d56cec61a071` 截至 03:31 双链静态通过 5/10，S3 F8R0 五件 56,166 B，另四个无屏档为 0。2350 的 CSI 补样前后 LittleFS 各回读 70 件匹配，均占 145 块、余 1,437,696 B。两组均不能抵扣 0227 整机验收。共享预算仍有余量，且未见可回收块的实证，暂不扩大 A2 专板裁剪或按估算拆分文件。W12 双语与无线裁剪另验。最终固件的应用、静态 RAM、实际分配与资源冲突仍待核，配色和模板的主机用例见[设计器记录](screen-visual-designer-upgrade-plan-20261224.md)。CST816D、ST7796、RGB 800 × 480 实物及长期稳定另验。

### 8.15 12 月 28 日 W12 成品与主机复核

W12 推荐版资源树 `5dc974c49f5c` 的面板、模型、几何、外设及保存脚本 gzip 与 0227 逐件同摘要。屏幕组 56,307 B，余 13 B。s3 的 `screen-forms` 退出 0。主机顺序和休眠组 12 项中，11 项在 h05 实测通过，含 C1 每次移动每卡定位一次、取消监听清理和 D1 离页保护。D2 单帧绘制及独立保存组的迟到确认沿用 0227 两项同源收据。此次未重测第 8.13 节的 48 例拖动时延。

首次历史检查因标签预检退出 1，未进浏览器。续验 `history12` 两项通过，收据 `6cb224913fbb`。390 和 1,440 px 下三个来源同帧完成均只重绘一次，移除来源或切换设备后的旧响应重绘均为 0。两宽度历史请求峰值并发均为 2。保存单源后连续三次静置均无在途请求，仍保留 3 键各 10 点，其中多留 2 键。D3 回收继续待验，不能由短时静置推定长期内存趋势。

**独立矩阵边界。** 06 修复版 `7d1cf4c397b6` 十档双链静态通过，四档 S3 的屏幕五件各 56,166 B，六档无屏均为 0。该批保留原功能组合，与 W12 屏幕五件的 56,307 B 分列。主仓 s5 推荐与定制固件尚未构建。
