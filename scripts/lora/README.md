# UART LoRa 温度帧离线诊断（L1）

用于[执行计划 L1](../../docs/practical-tools-wifi-sensing-lora-plan-20261226.md)的单节点台架准备。Python 生成合成温度帧文件，C++ 逐字节回放常规文件并输出诊断计数。无串口访问、射频收发、MQTT、规则、设备写入或量产固件依赖。离线样例不证明实际无线接收率。

## 运行公开样例

在仓库根目录使用支持 C++17 的主机编译器。下例使用已有构建锁，生成物位于忽略的 `tmp/`。

```powershell
. ./scripts/firmware-build-lock.ps1
$lock = Enter-FastBeeFirmwareBuildLock -ProjectRoot (Get-Location).Path -Label 'lora-replay'
try {
    New-Item -ItemType Directory -Path ./tmp -Force | Out-Null
    g++ -std=c++17 -Wall -Wextra -Werror -Iinclude scripts/lora/replay.cpp -o tmp/lora-replay.exe
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
    ./tmp/lora-replay.exe --bind 7 42 test/fixtures/lora/temperature-v1.txt
    if ($LASTEXITCODE -ne 0) { throw 'sample failed' }
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $lock
}
```

[公开样例](../../test/fixtures/lora/temperature-v1.txt)应输出 `valid=3`。重复拼接同一文件验证去重，命令为 `./tmp/lora-replay.exe --bind 7 42 test/fixtures/lora/temperature-v1.txt test/fixtures/lora/temperature-v1.txt`。预期 `valid=3`、`outOfOrder=2`、`duplicate=1`，退出码 1。文件须保留原始字节，编辑器改成 CRLF 会被拒绝。

- 先用 `--bind 节点 批次` 确认发送方，随后按顺序传入一个或多个文件。文件边界不切帧，不从文件时间推断空闲。换批须人工确认后追加 `--bind 节点 新批次`。重新绑定时的半帧记为 `truncated`，丢弃到下一个 LF。重复绑定同一节点和批次保留序号基准。已知旧批次不应再次绑定。
- 文件间可插入 `--idle 毫秒数` 模拟已确认的空读或 `--loss` 模拟丢字节。只在确认驱动缓冲区已空时模拟空读。半帧空闲达到 500 ms、丢字节、超长或非法字节，均一直丢弃到下个 LF。再次空闲不会放行尾部。最后一个文件末尾缺少 LF 记为 `truncated`。
- 回放退出码 0 表示有完整有效帧且没有异常，1 表示无有效帧、存在异常或对照缺帧，2 表示参数、参考流或读取错误。工具不推断缺失序号的原因，不输出原文或读数。

## 生成发端文件并对照回放

先按上例编译。下面用 Python 3 生成 100 帧，从序号 65535 开始跨越回绕，再用相同文件做一次自检。生成器只新建 `.bin` 文件，重复运行请换文件名。默认起始温度为 2350，每帧加 1，可用 `--temperature` 与 `--step` 调整，单位均为 0.01 ℃，全批须在样例范围内。

```powershell
$ref = './tmp/lora-7-42.bin'
python scripts/lora/generate.py $ref --node 7 --batch 42 --first 65535 --count 100
if ($LASTEXITCODE -ne 0) { throw 'generation failed' }
./tmp/lora-replay.exe --bind 7 42 --expect $ref $ref
if ($LASTEXITCODE -ne 0) { throw 'loopback failed' }
```

预期生成器输出 `generated=100`，回放输出 `valid=100`、`expected=100`、`matched=100`、`missing=0`。有线台架准备好后，用独立工具按原始字节发送，保存接收侧二进制文件。将命令末尾第二个 `$ref` 替换为接收文件路径，可按采集顺序列出多个分片。

`--expect` 必须紧跟初次绑定，参考流须为同一节点同一批次的 1～4096 帧连续有效记录，允许序号回绕。空文件、缺号、重复、损坏、尾部残片或途中换绑均拒绝对照。不同批次分次执行。对照表只存在于主机。

| 计数 | 含义 |
|---|---|
| `expected`、`matched`、`missing` | 参考帧数、内容完全一致的不同帧数、二者之差。包括首尾缺帧，乱序到达也可计入匹配 |
| `valid` | 通过完整性和绑定检查，且按接收器序号规则接纳的帧数。对照时还需内容一致 |
| `repeated` | 同一条匹配记录额外出现的次数，可能同时计入 `duplicate` 或 `outOfOrder`，不可相加 |
| `unexpected`、`mismatch` | 通过校验与绑定但序号超出参考范围，或序号在范围内而温度不同。均不推进接收序号 |

生成文件只说明计划发送的内容。即使 `matched=expected`，也不能证明按时到达。正式验收须独立记录实际确认发送的批次与序号、发送失败和首次有效到达时间，按计划第 8 节逐点核算。

## 样例协议

仅接受 ASCII `T1,节点,批次,序号,温度*HHHH` 后接一个 LF（0x0A）。正文含校验共最多 96 字节。空行忽略。字段是规范十进制，禁止前导零、加号、负零、空白和小数点。

| 字段 | 约定 |
|---|---|
| 节点、批次 | 1～65535。发送方重启更换批次，接收方显式重新绑定。首次收到任意合法序号后建立基准 |
| 序号 | 0～65535。相对最后有效序号按 16 位无符号减法计算差。差为 0 记重复，1～32767 前进，32768～65535 记乱序。拒绝帧不改变基准 |
| 温度 | −4500～12500，单位 0.01 ℃。范围是样例约定，不代表具体传感器能力 |
| HHHH | CRC-16/CCITT-FALSE，从首字节到星号前一字节。多项式 0x1021，初值 0xFFFF，不反射，末异或 0。输出 4 位大写十六进制。只用于检错，不提供身份认证 |

样例序号 `65535 → 0 → 1` 依次代表 23.50、−1.25、0 ℃。若发送端重启后明确改为批次 43，`T1,7,43,0,2150*3E80` 加 LF 在原绑定下应报 `wrongBatch`，显式绑定 7、43 后才接纳。新程序进程不会记住旧基准或历史批次。不能证明发送端新鲜度时不可接入业务。

## 后续台架

先用有线已知数据源取得脱敏原始文件并回放。空口对照需要两个兼容端点，可用 PC 加 3.3 V 逻辑 USB 串口作为发送主机，已有 ESP32 作为接收主机，各接一只同型号、同频段、同版固件的 UART 透传模块与匹配天线。[E220-400T22D](https://www.ebyte.com/product/1077.html)仅供选型核对。先核实当地允许的频段、发射条件、可靠供电、天线、电平、模式脚和两端参数。隔离接收、时限和读写冲突未实物验证前，勿将无线输入交给生产串口规则。
