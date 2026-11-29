# 平台产品联合导入包使用说明

本文说明“生成平台导入包”功能：根据当前设备真实配置，在浏览器本地生成可直接导入 FastBee 物联网云平台的产品、物模型和设备联合 JSON。设备端 AI 页面与文档站在线硬件 AI 使用同一份确定性生成器（`web-src/modules/ai/product-bundle-export.js`，挂出 `window.FastBeeProductBundle` 的 `build`/`validate`/`download`），映射规则显式编码，不调用模型、不访问网络、不读取秘密值。

## 使用方式

### 设备端 AI 页面

1. 登录设备 Web，打开“AI 助手”页，点击会话操作区的“生成平台导入包”。
2. 页面串行只读采集配置：`/api/mcp/capabilities`（配置 revision 首尾各读一次比对）、`/api/device/info`、`/api/system/info`、`/api/network/status`、`/api/peripherals`、`/api/periph-exec`、`/api/protocol/config`。只要求登录认证，不要求开发者模式，不调用任何写接口。
3. 采集期间配置 revision 变化会整轮重读（有界重试）；持续变化以 `REVISION_CHANGED` 放弃，请稍后重新生成。
4. 预览展示产品名称（可编辑）、序列号、固件版本、物模型数量、配置 revision、全部警告和可编辑 JSON。修改 JSON 后先点“应用 JSON 修改”。
5. 点击“下载导入包”前会再次复核 revision：不一致时以 `REVISION_STALE` 拒绝下载，需重新生成；`validate()` 有错误时同样拒绝下载。离页、切换标签或刷新后旧响应不会完成下载。

### 在线硬件 AI（文档站）

1. 打开 https://www.fastbee.cn/doc/ai-assistant.html，用设备编号 + 设备 AI 页面生成的一次性配对码登录。
2. 在对话头部点击“生成平台导入包”。采集复用既有 MCP 只读工具（device 分节、capabilities、`list_peripherals`、`list_execution_rules`、`get_protocol_configuration` 脱敏快照），revision 首尾比对与下载前复核，行为与设备页一致；无新 MCP 工具、无后端端点、无模型调用、无写入通道。
3. 云端快照没有联网方式来源，`networkMethod` 回退为 4（其他），页面以 `NETWORK_METHOD_DEFAULT` 显式提示，可在 JSON 中调整；快照分节缺失时按空配置生成并提示 `SNAPSHOT_INCOMPLETE`，不会调用模型补全。

两处生成的文件名均为 `fastbee-product-bundle-<deviceId>.json`（UTF-8 无 BOM），内容只含 `product` 或 `targetProductId`、`thingsModels`、`devices`，不含 warnings、受控字段或脱敏值。

## 包结构与导入目标

- 新建产品：包含 `product` 分节（默认 `deviceType=1`、`protocolCode=ALINK_JSON`、`transport=EXTERNAL`，`networkMethod` 按设备网络类型映射 WiFi=1/蜂窝=2/以太网=3/其他=4，其余平台元数据为 null 待导入后补全）。
- 已有产品：改用正整数 `targetProductId`，此时完全省略 `product` 分节；非法值以 `TARGET_PRODUCT_INVALID` 警告并按新建产品生成。两者同时存在或同时缺失时 `validate()` 分别以 `PRODUCT_CONFLICT`/`PRODUCT_REQUIRED` 拦截。
- `thingsModels` 上限 200 条（`MODEL_COUNT_EXCEEDED`）；`devices` 恰为一条，只含 `deviceName`/`serialNumber`/`firmware_version`/`remark`。

## 映射范围与限制

物模型只从已确认的设备语义生成，无法确定的一律给警告，绝不编造 datatype、量程或控制参数：

| 来源 | 生成结果 | 备注 |
| --- | --- | --- |
| 规则中的传感器读取动作（type=19，`actionValue` 为 JSON 且含 `sensorLabel`、`dataField`） | 只读属性 `type=1`，identifier 取固件实际上报 `dataField`，展示名取 `sensorLabel`；`decimalPlaces>0` 为 decimal，否则 integer；`isChart=1`、`isMonitor=1` | 参数非法或缺 `sensorLabel` 时 `SENSOR_ACTION_INVALID` 并跳过；缺失/非法 `dataField` 由 `IDENTIFIER_INVALID` 拒绝，不静默改名 |
| 平台触发（triggerType=0）且动作接收 `$value`（`useReceivedValue`）的控制动作（type∈{0,1,10,13,14,30}） | 功能 `type=2`，datatype=bool（0=关闭/1=打开），`isReadonly=0` | identifier 取平台触发的 `triggerPeriphId`，否则动作目标 ID |
| Modbus 主站任务映射（含 `sensorId`，任务启用） | 只读属性 `type=1`；dataType 4/7 为 decimal，其余 integer；单位取映射 `unit` | 缺 `sensorId` 时 `UNMAPPED_ACTION` 并跳过 |
| 设备事件外设（type=60，启用） | 事件 `type=3`，datatype=string（maxLength=1024） | 载荷结构无法确定，固定输出 `EVENT_PAYLOAD_GENERIC` 警告 |
| 数值范围 | 仅设备元数据显式给出合法 `min/max[/step]` 时填充 | 否则使用可编辑默认 `0..100/step=1` 并输出 `RANGE_CONFIRM_REQUIRED`，不声称来自设备 |

不映射项显式警告：含规则脚本的规则（`UNMAPPED_RULE`）、其他动作类型（`UNMAPPED_ACTION`）、数组/对象/自由命令语义。停用的规则、任务和外设不参与生成。`isChart` 只允许只读 integer/decimal 属性；`isMonitor` 还必须 `isChart=1`，`validate()` 以 `CHART_NOT_ALLOWED`/`MONITOR_REQUIRES_CHART` 拦截非法组合。datatype 仅支持 bool/enum/integer/decimal/string，specs 结构（数值范围与步长、bool 0/1、enumList、string maxLength）由 `validate()` 校验。

## deviceNum 与 identifier 冲突处理

- `serialNumber` 取值优先级：MQTT 实际 `deviceNum` → 非空 `clientId`（`S|E & 设备编号 & 产品ID & 用户ID` 的第二段）→ 设备 `deviceId`。任一可用来源与最终取值不一致时输出 `DEVICE_NUMBER_CONFLICT` 警告，列出全部来源值并声明导出使用哪一个，由用户确认，不会静默换成其他来源；最终值必须满足 `^[A-Za-z0-9._:-]{1,64}$`，否则 `SERIAL_NUMBER_INVALID`。
- 物模型 `identifier` 取自传感器动作 `dataField`、平台触发 `triggerPeriphId`、Modbus `sensorId` 或外设稳定 ID，必须满足 `^[A-Za-z_][A-Za-z0-9_]{0,63}$`。大小写不敏感重复输出 `DUPLICATE_IDENTIFIER`；不满足字符集输出 `IDENTIFIER_INVALID`。生成器不静默改名：identifier 改名必须与固件实际上报 ID 保持一致，需要改名时先在设备上调整固件 ID 映射，确认真实上报 ID 后再重新生成；直接导出改名后的模型会导致平台下发/上报无法匹配。
- 设备脱敏响应中的 `********` 与云端 `maskSecrets` 的 `[REDACTED]` 都表示秘密值不可得，一律按不可用处理（不会当作合法 deviceNum 或单位），`validate()` 以 `SECRET_VALUE_NOT_ALLOWED` 拦截进入包内的脱敏值。

## firmware_version

`devices[].firmware_version` 必输出且为数值，从系统信息或 capabilities 的固件版本提取 `major.minor` 并转为 Number（示例：固件 `1.0` → `1.0`）。无法解析时输出 null 并警告 `FIRMWARE_VERSION_INVALID`，`validate()` 拦截下载，绝不默认写 1.0。minor 段 ≥ 10（如 `2.10`）数值化为 `2.1` 时输出 `FIRMWARE_VERSION_AMBIGUOUS` 警告，请先确认平台固件版本语义再下载。

## 秘密边界

- 包内绝不包含：WiFi/MQTT 密码、`mqttSecret`、授权码、token、模型 Key、设备账号密码，以及数据库主键 `id`、租户字段、审计字段、设备 `productId`、`status`、`warnings` 等受控字段；生成器白名单精确字段，`validate()` 递归扫描（`CONTROLLED_FIELD_NOT_ALLOWED`/`SECRET_VALUE_NOT_ALLOWED`），下载前再次递归剔除。
- 生成器不虚构 productId、MQTT 账号密码、授权码或用户 ID；平台产品 ID 只有导入后才能确定，设备侧 `productId` 等字段也不写入包内。
- 配对码、token 与秘密仍按既有契约处理（见 [设备 AI MCP 工具与文档契约](ai-mcp-tool-contract.md)），本功能不新增任何秘密通道。

## 导入后步骤（导入不等于上线）

下载的 JSON 通过平台 `POST /iot/product/importBundle`（multipart 字段 `file`）导入，可选 `dryRun=true` 仅校验。导入完成只是资源创建：

1. **发布产品**：导入的产品默认为未发布状态，需在平台产品详情中发布后设备才能按物模型接入。
2. **配置 MQTT 凭据**：导入后平台生成真实产品 ID，按平台分配的 productId 重新生成设备 MQTT 三元组（clientId/username/password），经设备“协议配置”页写入设备（只经设备同源接口，秘密不进入任何文档、日志或云端上下文）。
3. **验证闭环**：设备重连 MQTT 后依次核对设备在线、`/info/post` 设备信息、`/property/post` 属性上报、可选 `/event/post` 事件和 `/function/get` 平台下发；identifier 必须与平台物模型一致，改名场景先完成固件 ID 映射。
4. **已有产品包**：`targetProductId` 包只更新物模型与设备，不改动既有产品的发布状态与凭据；重复 identifier、重复 serialNumber、非法 specs 等由平台导入接口报错，导入为整批事务，失败时整批回滚。

真实平台 dryRun、真实导入、产品发布与 MQTT 闭环属于另行授权的平台验收；本地生成与 JSON 校验不代表设备已上线。
