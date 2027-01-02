# 设备资源与官方方案

[设备索引](../README.md) · [逐板证据和补测清单](testing/board-verification-checklist-20261226.md) · [历史测试记录](testing/README.md) · [硬件档案](../hardware-profile-contract.md)

## 七套基础配置和可选扩展

各板的 `base.json` 定义基础选择，`extensions.json` 按功能分组。原 `config/` 保留历史配置和启用状态。`select` 通过 ID 引用同板的外设、规则、卡片和天气源，`tasks` 使用原始任务下标，从 0 开始。`supplement` 仅用于原目录没有的 C3 已验组合与 OSPTEK 后装温湿度。每项的 `limits` 说明适用范围，`evidence` 只关联其标注的历史事实。

| 板卡目录 | 基础范围 | 可选扩展 ID |
|---|---|---|
| [esp32c3-oled](pending/esp32c3-oled/base.json) | 10 秒 DHT11 + OLED | [led](pending/esp32c3-oled/extensions.json) |
| [waveshare-s3-touch](pending/waveshare-s3-touch/base.json) | SHT30、首页和趋势 | [weather、manual、settings、bus、pm、motor](pending/waveshare-s3-touch/extensions.json) |
| [osptek-4-pro](pending/osptek-4-pro/base.json) | 本地时间和网络状态 | [weather、settings、audio、voice、motor、room-sht30](pending/osptek-4-pro/extensions.json) |
| [ecm50-a](pending/ecm50-a/base.json) | 站 5 温湿度只读 | [air、leak、soil、di、do、nc、run-led](pending/ecm50-a/extensions.json) |
| [puzhong-esp32](pending/puzhong-esp32/base.json) | 电位器和四个按键 | [relay、buzzer、led、platform-relay、platform-buzzer、platform-led](pending/puzhong-esp32/extensions.json) |
| [esp32c6-rgb](pending/esp32c6-rgb/base.json) | 本地 RGB 灯效定义 | [platform](pending/esp32c6-rgb/extensions.json) |
| [waveshare-s3-relay-6ch](pending/waveshare-s3-relay-6ch/base.json) | RS485 串口 | [sensor、ch1～ch6、rgb](pending/waveshare-s3-relay-6ch/extensions.json) |

在仓库根目录用 Node.js 20+ 离线查看。省略扩展 ID 时仅预览基础配置。存在依赖时须显式选择，例如微雪屏的 pm、motor 需要 bus，OSPTEK 的 voice 需要 audio，ECM50-A 的 do 需要 di，普中各平台规则需要对应外设组。

```powershell
node scripts/device-config-parts.js esp32c3-oled
node scripts/device-config-parts.js --compare esp32c3-oled
node scripts/device-config-parts.js waveshare-s3-touch bus pm
node scripts/device-config-parts.js ecm50-a air leak
node scripts/device-config-parts.js waveshare-s3-relay-6ch sensor
```

`--compare` 只比较本地原稿与预览的外设、规则，忽略启用位。`reuse` 为相同定义，`review` 为同 ID 差异或引脚冲突，`missing` 为未找到对应项。不能按结果自动合并。控制保护、原有接线与现场用户配置仍需单独核对。

预览只打印到终端，所有外设、规则、轮询和控制设备均设为停用，屏幕移除重启入口，不带网络配置、脚本、现场历史或电机当前位置。功能清单只描述所需能力。预览和分组文件均不可导入设备，不加入官方候选。请勿用历史 `config/` 直接覆盖现场。逐板用例已纳入 `node scripts/test-device-config-library.js`。

## 候选包 v1

每个可独立复用的方案放在 boards/板卡标识/修订/schemes/方案标识.json。板卡和修订必须匹配现有硬件档案，方案版本为正整数。修订目录的 `manifest.json` 需明确登记 `profileId`、`revision`、`chip`，并在核实部署条件与公开复用许可后分别设置 `deploymentAllowed` 和 `publicReuseApproved` 为 true。未明确许可的候选包会被拒绝。pending 中的测试资源不生成公开配置。缺少实物验收时保留空列表。

| 字段 | 用途 |
|---|---|
| schemaVersion、profileId、revision、schemeId、version | 固定格式 1、板卡电路和不可覆盖的方案版本 |
| title、chip | 显示名称和适用主控，最终匹配以板卡及设备能力为准 |
| bindings | 已声明的板级槽位及公开接线 |
| instances | 实例 ID、驱动 ID、驱动版本和独立槽位绑定 |
| intents | 现有硬件规划器支持的采集、采集显示或阈值提醒，依赖源和显示实例 |
| evidence | 授权测试报告 SHA-256，分列 persisted、readback、observed、physicalConfirmed。管理员必须对照原报告复核 |

每包最多 16 个实例和 16 个意图，正文不超过 16 KiB。身份、任意操作、脚本、网络、凭据、现场记录和文档不得入包。通过校验仅能导入候选。审核、发布和按板卡修订设默认分别执行。未通过项留在待完善队列。版本冲突应重新加载，已撤回版本不能再生成或应用草案。目录不可用时保留手动配置、附件和本地方案入口。导入旧版个人方案后仍需重绑、预检和确认。

测试夹具仅供离线验证，不能用于实际审核、发布或写入设备。

## 尚未核实发布条件的板卡

- [ESP32-C3 OLED](pending/esp32c3-oled/README.md)　需核对板卡修订、温湿度传感器接线及 OLED 控制器
- [普中 ESP32](pending/puzhong-esp32/README.md)　核对实际电路版本与上电状态
- [ECM50-A](pending/ecm50-a/README.md)　核对 A1/A2 冲突与仪表寄存器
- [微雪 S3 触摸屏](pending/waveshare-s3-touch/README.md)　同一台设备的双端口，依赖专用 RGB 与触摸合同
- [OSPTEK 4 Pro](pending/osptek-4-pro/README.md)　离线样例，核对 RGB、触摸及语音档案
- [ESP32-C6 RGB](pending/esp32c6-rgb/README.md)　核对板型及 GPIO8 上的 RGB 器件
- [微雪 S3 六路继电器](pending/waveshare-s3-relay-6ch/README.md)　核对输出极性、上电状态与 RS485 设备
- [JC1060P470C](pending/jc1060p470c/README.md)　仅屏幕布局，不能部署为整机方案

幻尔 P4+C5 及微雪 7B 与 7B-C 暂无可发布整机基线，保留[适配说明](../device-display-p4-mcp-execution-plan-20261222.md)中的单独验证条件。
