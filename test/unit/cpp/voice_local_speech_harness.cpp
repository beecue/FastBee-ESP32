#include "src/core/VoiceLocalSpeech.h"
#if FASTBEE_ENABLE_VOICE_CHAT
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <initializer_list>

using namespace FastBee;
using A = VoiceLocalAction;
using Speech = VoiceLocalSpeech;
using W = VoiceSpeechData::Word;
using Prompt = Speech::Prompt;

static_assert(sizeof(Speech) <= 64);

// Verify every sample against the expected words, independent of the block
// size. A damaged clip or retained ADPCM state between words must fail.
static void expect(Speech speech, std::initializer_list<W> words, size_t block = 80) {
    int16_t output[81]{};
    size_t pending = 0, pos = 0;
    assert(!speech.read(nullptr, block) && !speech.read(output, 0));
    for (auto word : words) {
        auto& clip = VoiceSpeechData::clips[static_cast<unsigned>(word)];
        int index = 0, predicted = 0, peak = 0;
        for (int i = 0; i < clip.samples; ++i) {
            if (pending == pos) {
                pos = 0;
                output[block] = 123;
                pending = speech.read(output, block);
                assert(pending && pending <= block && output[block] == 123);
            }
            const auto byte = static_cast<unsigned char>(clip.data[i / 2]);
            const int code = (byte >> ((i % 2) * 4)) & 15;
            const int step = VoiceSpeechData::steps[index];
            int delta = step / 8;
            for (int bit = 1; bit <= 4; bit *= 2)
                if (code & bit) delta += step * bit / 4;
            predicted = std::clamp(predicted + (code < 8 ? delta : -delta), -32768, 32767);
            index = std::clamp(index + VoiceSpeechData::adjust[code % 8], 0, 88);
            assert(output[pos++] == predicted);
            peak = std::max(peak, std::abs(predicted));
        }
        assert(peak > 4000 && peak < 18000);
    }
    assert(pos == pending);
    assert(!speech.read(output, block) && !speech.read(output, block));
}

int main() {
    Speech speech;
    int16_t block[80]{};
    assert(!speech.read(block, 80));
    auto check = [&](A::Kind kind, const char* text, std::initializer_list<W> words) {
        A a;
        a.kind = kind;
        strcpy(a.name, "室内");
        speech.prepare(a, text);
        assert(speech.fallback() == (*words.begin() == W::Details));
        expect(speech, words);
        expect(speech, words, 37);
    };
    check(A::Overview, "WiFi 已连接  MQTT 未连接\n内存可用 76 KB  音量 50%\n已运行 3 小时 2 分",
          {W::Connected, W::MqttOffline, W::Volume, W::Percent, W::Five, W::Ten});
    check(A::Weather, "曲靖，晴，气温18摄氏度", {W::Qujing, W::Clear, W::Temperature, W::Ten, W::Eight, W::Celsius});
    check(A::Temperature, "曲靖，雾，气温-0.5摄氏度",
          {W::Qujing, W::Fog, W::Temperature, W::Negative, W::Zero, W::Point, W::Five, W::Celsius});
    check(A::Weather, "北京，多云，气温10摄氏度", {W::Cloudy, W::Temperature, W::Ten, W::Celsius});
    check(A::Weather, "天气数据已过期，请等待更新", {W::Stale});
    check(A::Weather, "天气服务尚未就绪", {W::WeatherUnavailable});
    for (const char* bad : {"曲靖，晴，气温NaN摄氏度", "曲靖，晴，气温100.1摄氏度", "曲靖，晴，气温2摄氏度..."})
        check(A::Weather, bad, {W::Details});
    check(A::Memory, "内部可用内存 102 KB", {W::Memory, W::One, W::Hundred, W::Zero, W::Two, W::Kb});
    check(A::Volume, "当前音量 35%", {W::Volume, W::Percent, W::Three, W::Ten, W::Five});
    check(A::Volume, "当前音量 101%", {W::Details});
    check(A::SetVolume, "当前音量 100%", {W::Volume, W::Percent, W::One, W::Hundred});
    check(A::SetVolume, "音量调整失败", {W::Failed});
    check(A::Brightness, "当前亮度 34%", {W::Brightness, W::Percent, W::Three, W::Ten, W::Four});
    check(A::Light, "当前亮度 1%", {W::Brightness, W::Percent, W::One});
    check(A::Wifi, "WiFi 已连接，信号 -61 dBm",
          {W::Connected, W::Signal, W::Negative, W::Six, W::Ten, W::One, W::Dbm});
    check(A::Wifi, "WiFi 未连接", {W::Disconnected});
    check(A::Wifi, "WiFi 已连接，信号 -127 dBm", {W::Details});
    check(A::Mqtt, "MQTT 已连接", {W::MqttOnline});
    check(A::Mqtt, "MQTT 状态不可用", {W::MqttUnknown});
    check(A::Uptime, "已运行 10010 小时 0 分 9 秒",
          {W::Uptime, W::One, W::Myriad, W::Zero, W::One, W::Ten, W::Hour, W::Nine, W::Second});
    check(A::Uptime, "已运行 0 小时 0 分 0 秒", {W::Uptime, W::Zero, W::Second});
    check(A::Uptime, "已运行 0 小时 60 分 0 秒", {W::Details});
    check(A::Read, "室内：-3.07 ℃\n60 秒前更新",
          {W::Reading, W::Negative, W::Three, W::Point, W::Zero, W::Seven, W::Celsius});
    check(A::Read, "室内：20 %\n0 秒前更新", {W::Reading, W::Percent, W::Two, W::Ten});
    check(A::Read, "室内：1234 mV\n6 秒前更新",
          {W::Reading, W::One, W::Thousand, W::Two, W::Hundred, W::Three, W::Ten, W::Four, W::MilliVolt});
    check(A::Read, "室内：1 未知单位\n4 秒前更新", {W::Reading, W::One, W::UnknownUnit});
    check(A::Read, "室内：开启 \n0 秒前更新", {W::Reading, W::Active});
    check(A::Read, "暂无有效读数", {W::NoReading});
    check(A::Read, "内存不足，暂时无法读取", {W::LowMemory});
    for (const char* bad : {"室内：1 ℃\n61 秒前更新", "室内：1 ℃", "室内：1. ℃\n3 秒前更新",
                            "室内：1.2345678 V\n3 秒前更新", "室外：2 V\n3 秒前更新", "室内：-- ℃\n3 秒前更新",
                            "室内：99999999999 mV\n3 秒前更新", "室内：1e-2 V\n3 秒前更新"})
        check(A::Read, bad, {W::Details});
    check(A::MotorForward, "正转请求已提交，请核对电机", {W::Forward, W::CheckMotor});
    check(A::MotorReverse, "反转请求已提交，请核对电机", {W::Reverse, W::CheckMotor});
    check(A::MotorStop, "停止请求已提交，请核对电机", {W::Stop, W::CheckMotor});
    check(A::MotorForward, "停止请求已提交，请核对电机", {W::Details});
    check(A::MotorForward, "请先核对电机参考位置", {W::Reference});
    check(A::MotorStatus, "电机指令处理中，运动状态未知", {W::MotorPending, W::MotionUnknown});
    check(A::MotorStatus, "电机指令已应答，运动状态未知", {W::MotorAck, W::MotionUnknown});
    check(A::MotorStatus, "电机指令未确认，请检查连接", {W::MotorUnconfirmed});
    check(A::MotorStatus, "电机运动状态未知", {W::MotionUnknown});
    check(A::MotorStatus, "电机已经正转", {W::Details});
    check(A::On, "操作已提交，请核对开关状态", {W::SwitchRequest});
    check(A::Off, "未提交，请检查卡片和规则", {W::Failed});
    check(A::Draft, "规则草案（未启用）\n温度高于20度时打开室内。请在外设执行中核对配置。", {W::Draft});
    check(A::None, "当前音量 50%", {W::Details});
    check(A::None, nullptr, {W::Details});

    speech.prepare(Prompt::Fallback);
    assert(speech.fallback());
    expect(speech, {W::Fallback});
    speech.prepare(Prompt::Confirm);
    assert(!speech.fallback());
    expect(speech, {W::Confirm});
    assert(speech.read(block, 79) == 79); // cancelled mid-byte
    speech.prepare(Prompt::Cancelled);
    expect(speech, {W::Cancelled}, 1);
    speech.prepare(Prompt::Expired);
    expect(speech, {W::Expired});
    speech.prepare(Prompt::Network);
    expect(speech, {W::Network});
    speech.prepare(Prompt::Unavailable);
    expect(speech, {W::Unavailable});
}
#else
// Disabled boards must not import a single speech clip.
namespace FastBee::VoiceSpeechData { constexpr bool clips = false; }
int main() {}
#endif
