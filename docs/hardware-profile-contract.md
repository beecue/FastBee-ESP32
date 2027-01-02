# 可组合硬件档案与实例绑定契约

本文约定在线硬件 AI 的电路板档案、子设备驱动档案和实例绑定。目标是在不同主控、不同电路修订和不同子设备组合下减少用户操作，同时不把推测当成硬件事实。

## 四层模型

1. **主控能力**：由设备实际上报的芯片、Flash/PSRAM、编译功能、运行时功能、外设目录、引脚策略和资源预算决定。固件 `BoardProfileCatalog` 继续提供芯片/板型策略及最终设备预检，不由云端档案替代。
2. **电路板档案**：以 `profileId + revision` 唯一标识一块实际电路及修订。同名产品只要接线、电气参数或接口定义改变，就必须使用新 revision。
3. **子设备驱动档案**：以 `driverId + driverVersion` 唯一标识一个驱动及参数契约。同一板卡可组合任意数量受支持驱动；同名子设备的每个实例分别绑定。
4. **实例与业务意图**：`instanceId` 是当前设备内稳定逻辑 ID，`bindings` 把驱动槽位映射到实际 GPIO、总线或地址，`intents` 只描述采集/显示目标，不直接授权输出。

## 档案字段

### 电路板档案

| 字段 | 约束 |
| --- | --- |
| `profileId` | 小写 kebab-case，最长 64 字符 |
| `revision` | 独立修订号；比较兼容性时必须同时比较 profileId |
| `runtimeProfileKey` | 对应固件运行时板型策略键，不表示整块电路已验证 |
| `chipModels` | 非空芯片型号列表，当前设备不匹配时不进入可选目录 |
| `slots` | 最多 32 个，每项恰含 `slotId/kind/required`，kind 为 GPIO/BUS/ADDRESS/SLOT |
| `defaultBindings` | 键必须是已声明的 slotId，GPIO 不得超过适用芯片上限，地址为 1..247，总线名为 1..40 字符。SLOT 不接受默认值 |
| `features` | 最多 32 个；每项恰含 `featureKey/required`，只表达规划依赖，不自动启停功能 |
| `verificationStatus` | `REVIEWED` 或 `UNVERIFIED`；仅 REVIEWED 进入默认推荐 |
| `source` | 公开来源和未决事实说明，不包含私有文档正文 |

`UNVERIFIED` 可作为待确认候选，不能显示为默认可靠配置。ECM50 的 A1/A2 在文档注释与代码引脚冲突未实际确认前必须保持 UNVERIFIED，并要求用户确认对应槽位。

### 子设备驱动档案

| 字段 | 约束 |
| --- | --- |
| `driverId` / `version` | 唯一驱动及版本，不复用其他版本的默认参数 |
| `kind` | `GPIO_SENSOR`、`I2C_SENSOR`、`I2C_DISPLAY`、`MODBUS_READER`、`SPI_DISPLAY`、`CAMERA_SLOT` |
| `peripheralType` | 固件外设类型编号 1..60，最终仍以设备目录 implemented/configurable 为准 |
| `requiredSlots` | 与电路板槽位采用相同结构；每个实例必须分别满足 |
| `defaults` | 公开驱动默认值；Modbus 寄存器表只能来自准确子设备资料，不得按型号名猜测 |
| `channels` | 最多 32 个真实数据通道，不把展示名静默改成固件 dataField |
| `source` | 公开来源和验证边界 |

## 实例与意图输入

类型 56 的 SPI 屏使用 `pins: []`，把总线引脚、片选和触摸信号放入 `params.pins`。同时核对 `backend`、`driver`、尺寸、触摸选项及校准范围。电阻触摸的原始最小、最大值允许方向反转，仍须满足有效跨度。类型 39 使用空引脚及当前板唯一且已验证的 `params.slotId`。插槽名称采用 `board/slot` 格式，模板迁移必须重绑。类型 38、55 使用已存在的 I²C 总线时核对 `params.busPeripheralId`。普通 GPIO 外设仍须提供实际引脚。

GPIO 编号的结构上限为 54。实际校验取当前芯片、板卡保留脚及输入输出方向的交集。C3、C6、经典 ESP32 和 S3 的编号上限依次是 21、23、39 和 48。P4 的 49～54 需要设备明确提供匹配的芯片、编号范围、保留脚和方向目录。缺少这些信息时不能退回按容量或相似板型猜测。微雪 7B 两个套件仅用于编译探针，共用的 I²C 总线尚未满足独占相机插槽要求。

设备上报的 `maxPages`、`maxCards` 分别约束页数与**全部页面的卡片总数**。不能重排页面或卡片来生成摘要。设备端保存前还须校验 revision、绑定关系及替换布局的内存峰值。内存不足时保留原有布局与启用意图。

```json
{
  "board": { "profileId": "ecm50", "revision": "v1", "confirmed": true },
  "instances": [
    {
      "instanceId": "environment",
      "driverId": "modbus-environment",
      "driverVersion": "v1",
      "bindings": { "busPeripheralId": "rs485", "slaveAddress": "5" },
      "confirmed": true
    }
  ],
  "intents": [
    { "kind": "sample", "sourceInstanceId": "environment", "periodSeconds": 10 }
  ]
}
```

- `bindings` 在 JSON 中使用字符串，由规划器按槽位 kind 做严格转换；未知槽位、重复实例、地址冲突、GPIO 冲突和缺失确认均失败关闭。
- 自定义电路使用 `profileId=custom`、`revision=user-confirmed`，不继承任何官方板卡默认值，所有必需绑定必须显式提供。
- `sample`、`sample_and_display` 的 `periodSeconds` 为 1..86400。输出控制不在该意图入口内，输出外设和输出规则仍默认停用并需要独立安全确认。
- `confirmed=true` 只确认硬件事实，不代替草案应用确认，也不产生 `accepted/persisted/readback/observed/physicalConfirmed` 中任何证据。

## 自动识别边界

- I2C 扫描只返回地址、总线、分页和 truncated 状态，可作为驱动候选；用户仍需确认实际型号和地址。
- Modbus 站号有响应不代表已知设备型号、寄存器含义或数据类型。首版不做广播探测、自动型号识别、寄存器猜测或输出写入。
- GPIO 上接的是 LED、继电器还是其他电路，以及有效电平、分压和负载，无法可靠自动识别时必须由用户或已审核电路档案确认。
- 任何缺失信息都只返回 `HARDWARE_FACT_REQUIRED` 等结构化问题，不由 AI 静默补值。

## 安全、复用与验证

- 驱动的 L0～L5 记录绑定芯片、板卡修订、实例、输入摘要和实测证据。REVIEWED 仅表示档案经过审核。目录可见、目标已编译、运行时可用、设备已观测及现场确认各自取证，禁止据此自动提升其他状态或授权动作。
- 共享总线中任一实例未经确认时，整份规划返回 HARDWARE_FACT_REQUIRED，不保留前序实例的草案或轮询。导出要求总操作和各步骤均为 SUCCEEDED，且各步 accepted、persisted、readback 全部为真。导入时仅保留原操作编号用于溯源，清除顶层及 evidence 内的 observed、physicalConfirmed，逐项重新绑定。

- 档案和方案文件不得包含 WiFi/邮箱/设备密码、配对码、token、模型 Key、MQTT 秘密、脱敏值或私有文档正文。未知键和秘密字段一律拒绝。
- 企业 VERIFIED 模板可绑定电路 revision 和子设备组合；GPIO、Modbus 站号只允许显式重映射已声明槽位。revision 不同不得静默复制。
- 普通自助用户可导出/导入白名单硬件方案文件。导入文件始终视为“当前设备未验证”，必须重新规划、预检和确认；文件中的 observed/physicalConfirmed 不可信。
- 目录工具 `list_hardware_profiles` 只返回当前设备可规划的公开档案，响应不超过 16 KiB；自助 actor 的 deviceId 必须等于 token 绑定设备。
- `accepted/persisted/readback/observed/physicalConfirmed` 分别记录。目录、扫描、规划、草案、预检和导入文件都不代表设备已写入或实物已确认。
