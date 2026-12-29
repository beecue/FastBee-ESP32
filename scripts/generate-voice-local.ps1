# Offline regeneration only. Run with pwsh on Windows, using the same installed
# SAPI voice as generate-audio-phrases.ps1. No files or network input.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Speech
$phrases = [ordered]@{
    Zero = '零'; One = '一'; Two = '二'; Three = '三'; Four = '四'
    Five = '五'; Six = '六'; Seven = '七'; Eight = '八'; Nine = '九'
    Ten = '十'; Hundred = '百'; Thousand = '千'; Myriad = '万'; Negative = '负'; Point = '点'
    Percent = '百分之'; Celsius = '摄氏度'; Fahrenheit = '华氏度'; Degree = '度'
    Volt = '伏'; MilliVolt = '毫伏'; Amp = '安'; MilliAmp = '毫安'; Watt = '瓦'
    Kilowatt = '千瓦'; Energy = '千瓦时'; Hertz = '赫兹'; Pressure = '帕'; Kpa = '千帕'
    Lux = '勒克斯'; Speed = '米每秒'; Rpm = '转每分钟'; Meter = '米'; Cm = '厘米'; Mm = '毫米'
    Ppm = 'P P M'; Millisecond = '毫秒'; Hour = '小时'; Minute = '分'; Second = '秒'
    Memory = '内部可用内存'; Kb = '千字节'; Uptime = '已运行'; Volume = '当前音量'; Brightness = '当前亮度'
    Connected = '无线网络已连接'; Disconnected = '无线网络未连接'; Signal = '信号强度'; Dbm = '分贝毫瓦'
    NoSignal = '信号强度暂不可用'
    MqttOnline = 'M Q T T 已连接'; MqttOffline = 'M Q T T 未连接'; MqttUnknown = 'M Q T T 状态不可用'
    Reading = '最新读数'; NoReading = '暂无有效读数'; UnknownUnit = '单位请查看屏幕'
    Active = '开启'; Inactive = '关闭'
    Temperature = '当前气温'; Qujing = '曲靖'; Clear = '晴天'; MostlyClear = '大致晴朗'; Cloudy = '多云'
    Overcast = '阴天'; Fog = '有雾'; Drizzle = '毛毛雨'; Icy = '冻雨'; Rain = '小雨'; Moderate = '中雨'
    Heavy = '大雨'; Snow = '降雪'; Shower = '阵雨'; SnowShower = '阵雪'; Thunder = '雷暴'
    WeatherUnavailable = '天气数据暂不可用'; Stale = '天气数据已过期，请等待更新'
    Forward = '正转请求已提交'; Reverse = '反转请求已提交'; Stop = '停止请求已提交'
    CheckMotor = '请核对电机'; SwitchRequest = '操作已提交，请核对开关状态'
    MotorPending = '电机指令处理中'; MotorAck = '电机指令已应答'; MotionUnknown = '运动状态未知'
    MotorUnconfirmed = '电机指令未确认，请检查连接'; Reference = '请先核对电机参考位置'
    Draft = '已生成规则草案，尚未启用'; Failed = '操作未完成，请查看屏幕'
    Confirm = '请在屏幕上确认'; Cancelled = '已取消'; Expired = '确认已过期'
    Fallback = '语音暂不可用，请查看屏幕'; Details = '详情请查看屏幕'
    Network = '网络连接异常，请稍后再试'; Unavailable = '操作暂不可用，请查看屏幕'
    LowMemory = '内存不足，请稍后再试'
}

# Independent IMA ADPCM streams. Predictor and index start at zero at every
# word boundary, including after cancellation. Emit the exact decoder tables.
$steps = @(7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,
    118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,
    1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,
    5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,
    27086,29794,32767)
$adjust = @(-1,-1,-1,-1,2,4,6,8)
Add-Type -TypeDefinition @"
using System;
using System.Text;
public static class LocalSpeechEncoder {
    public static int Append(StringBuilder result, byte[] data, int[] steps, int[] adjust) {
        var pcm = new short[data.Length / 2];
        Buffer.BlockCopy(data, 0, pcm, 0, data.Length);
        int peak = 0, first = pcm.Length, last = -1;
        for (int i = 0; i < pcm.Length; ++i) {
            int level = Math.Abs((int)pcm[i]);
            peak = Math.Max(peak, level);
            if (level > 64) {
                first = Math.Min(first, i);
                last = i;
            }
        }
        if (peak < 256 || last - first < 1000 || last - first > 62000)
            throw new ArgumentException("Invalid local speech clip");
        // Preserve 12 ms of onset and decay on each side, fade edges.
        int start = first - 192, length = (last - first + 386) & ~1;
        result.Append("    {").Append(length).Append(",\n");
        int pred = 0, index = 0, packed = 0;
        for (int i = 0; i < length; ++i) {
            int pos = start + i;
            int sample = pos < 0 || pos >= pcm.Length ? 0 : pcm[pos] * 11000 / peak;
            sample = sample * Math.Min(96, Math.Min(i, length - 1 - i)) / 96;
            int delta = Math.Abs(sample - pred), code = sample < pred ? 8 : 0;
            int step = steps[index], diff = step >> 3;
            for (int mask = 4; mask != 0; mask >>= 1, step >>= 1) {
                if (delta < step) continue;
                code |= mask;
                delta -= step;
                diff += step;
            }
            pred = Math.Max(-32768, Math.Min(32767, pred + ((code & 8) != 0 ? -diff : diff)));
            index = Math.Max(0, Math.Min(88, index + adjust[code & 7]));
            if ((i & 1) == 0) { packed = code; continue; }
            if (i % 48 == 1) result.Append("        \"");
            result.Append("\\x").Append((packed | (code << 4)).ToString("x2"));
            if (i % 48 == 47 || i == length - 1) result.Append("\"\n");
        }
        result.Append("    },\n");
        return length;
    }
}
"@
$header = [Text.StringBuilder]::new()
[void]$header.AppendLine('// Generated offline by scripts/generate-voice-local.ps1 with Microsoft Huihui Desktop.')
[void]$header.AppendLine('#pragma once')
[void]$header.AppendLine('#include <cstdint>')
[void]$header.AppendLine('namespace FastBee::VoiceSpeechData {')
[void]$header.AppendLine('constexpr int16_t steps[] = {' + ($steps -join ',') + '};')
[void]$header.AppendLine('constexpr int8_t adjust[] = {' + ($adjust -join ',') + '};')
[void]$header.AppendLine('enum class Word : uint8_t {')
foreach ($key in $phrases.Keys) { [void]$header.AppendLine("    $key,") }
[void]$header.AppendLine('};')
[void]$header.AppendLine('struct Clip { uint16_t samples; const char* data; };')
[void]$header.AppendLine('constexpr Clip clips[] = {')
$voice = New-Object System.Speech.Synthesis.SpeechSynthesizer
$parts = [Collections.Generic.List[Text.StringBuilder]]::new()
$encoding = [Text.UTF8Encoding]::new($false)
$bytes = 0
try {
    $voice.SelectVoice('Microsoft Huihui Desktop')
    $format = [System.Speech.AudioFormat.SpeechAudioFormatInfo]::new(16000, 'Sixteen', 'Mono')
    foreach ($key in $phrases.Keys) {
        $voice.Rate = if ($phrases[$key].Length -le 2) { 4 } else { 2 }
        $stream = [IO.MemoryStream]::new()
        try {
            $voice.SetOutputToAudioStream($stream, $format)
            $voice.Speak($phrases[$key])
            $voice.SetOutputToNull()
            $clip = [Text.StringBuilder]::new()
            [void]$clip.AppendLine("    // $key $($phrases[$key])")
            $samples = [LocalSpeechEncoder]::Append($clip, $stream.ToArray(), $steps, $adjust)
            # Keep complete clips together and leave headroom below the 200 KiB source limit.
            $text = $clip.ToString().Replace("`r", '')
            $size = $encoding.GetByteCount($text)
            if ($size -gt 180KB) { throw "Oversized local speech clip $key" }
            if (!$parts.Count -or $partBytes + $size -gt 180KB) {
                $parts.Add([Text.StringBuilder]::new())
                $partBytes = 0
                [void]$header.AppendLine(('#include "VoiceSpeechData{0:D2}.h"' -f $parts.Count))
            }
            [void]$parts[-1].Append($text)
            $partBytes += $size
            $bytes += $samples / 2
            Write-Output "$key $samples samples"
        } finally {
            $stream.Dispose()
        }
    }
} finally {
    $voice.Dispose()
}
[void]$header.AppendLine('};')
[void]$header.AppendLine('} // namespace FastBee::VoiceSpeechData')
if ($bytes -gt 768KB) { throw 'Local speech exceeds the flash budget' }
$output = Join-Path $PSScriptRoot '../src/core/VoiceSpeechData.h'
for ($i = 0; $i -lt $parts.Count; ++$i) {
    $name = 'VoiceSpeechData{0:D2}.h' -f ($i + 1)
    [IO.File]::WriteAllText((Join-Path (Split-Path $output) $name), $parts[$i].ToString(), $encoding)
}
[IO.File]::WriteAllText($output, $header.ToString().Replace([string][char]13, ''), [Text.UTF8Encoding]::new($false))
Write-Output "$($phrases.Count) clips, $bytes ADPCM bytes"
