#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
#include "core/VoiceLocalAction.h"
#include "VoiceSpeechData.h"

namespace FastBee {

// Input is a completed, local screen result. Never pass the model's text.
// Consume the complete field grammar before playing any number. No references
// to the transient display buffer (or the microphone buffer) survive prepare().
class VoiceLocalSpeech {
    using Word = VoiceSpeechData::Word;
    using A = VoiceLocalAction;

public:
    enum class Prompt { Confirm, Fallback, Network, Expired, Cancelled, Unavailable };

    void prepare(Prompt prompt) {
        *this = {};
        switch (prompt) {
        case Prompt::Confirm: add(Word::Confirm); break;
        case Prompt::Fallback: add(Word::Fallback); fallback_ = true; break;
        case Prompt::Network: add(Word::Network); break;
        case Prompt::Expired: add(Word::Expired); break;
        case Prompt::Cancelled: add(Word::Cancelled); break;
        case Prompt::Unavailable: add(Word::Unavailable); break;
        }
    }

    void prepare(const A& action, const char* result) {
        *this = {};
        if (!result || !*result || !compose(action, result) || !size_ || overflow_) {
            *this = {};
            fallback_ = true;
            add(Word::Details);
        }
    }

    bool fallback() const { return fallback_; }

    // Mono PCM16, 16 kHz. Each clip independently starts at predictor/index 0.
    // The worker bounds DMA writes and checks cancellation between blocks.
    size_t read(int16_t* out, size_t capacity) {
        size_t written = 0;
        while (out && written < capacity && cursor_ < size_) {
            const auto& clip = VoiceSpeechData::clips[static_cast<unsigned>(words_[cursor_])];
            const uint8_t packed = static_cast<uint8_t>(clip.data[offset_ / 2]);
            const int code = offset_ & 1 ? packed >> 4 : packed & 15;
            const int step = VoiceSpeechData::steps[index_];
            int diff = step >> 3;
            if (code & 1) diff += step >> 2;
            if (code & 2) diff += step >> 1;
            if (code & 4) diff += step;
            predictor_ += (code & 8) ? -diff : diff;
            if (predictor_ > 32767) predictor_ = 32767;
            if (predictor_ < -32768) predictor_ = -32768;
            index_ += VoiceSpeechData::adjust[code & 7];
            if (index_ < 0) index_ = 0;
            if (index_ > 88) index_ = 88;
            out[written++] = static_cast<int16_t>(predictor_);
            if (++offset_ == clip.samples) {
                ++cursor_;
                offset_ = index_ = predictor_ = 0;
            }
        }
        return written;
    }

private:
    Word words_[32]{};
    uint8_t size_ = 0, cursor_ = 0;
    uint16_t offset_ = 0;
    int index_ = 0, predictor_ = 0;
    uint32_t samples_ = 0;
    bool overflow_ = false, fallback_ = false;

    void add(Word word) {
        samples_ += VoiceSpeechData::clips[static_cast<unsigned>(word)].samples;
        if (size_ == sizeof(words_) / sizeof(*words_) || samples_ > 320000) overflow_ = true;
        else words_[size_++] = word;
    }

    static bool consume(const char*& text, const char* prefix) {
        const size_t n = strlen(prefix);
        if (strncmp(text, prefix, n)) return false;
        text += n;
        return true;
    }

    static bool numeric(char c) { return c >= '0' && c <= '9'; }

    static bool integer(const char*& text, unsigned& value, unsigned limit) {
        if (!numeric(*text)) return false;
        value = 0;
        while (numeric(*text)) {
            value = value * 10 + (*text++ - '0');
            if (value > limit) return false; // All limits <= 99,999,999.
        }
        return true;
    }

    void digit(unsigned d) { add(static_cast<Word>(static_cast<unsigned>(Word::Zero) + d)); }

    // Chinese uses groups of four. Omit the leading one only in the first 十.
    void group(unsigned value, bool first) {
        constexpr Word places[] = {Word::Thousand, Word::Hundred, Word::Ten};
        unsigned divisor = 1000;
        bool started = false, gap = false;
        for (auto place : places) {
            const unsigned d = value / divisor;
            if (d) {
                if (gap) digit(0);
                if (!(first && !started && divisor == 10 && d == 1)) digit(d);
                add(place);
                started = true;
                gap = false;
            } else gap = started;
            value %= divisor;
            divisor /= 10;
        }
        if (value) {
            if (gap) digit(0);
            digit(value);
        }
    }

    void number(unsigned value) {
        if (!value) return digit(0);
        if (value < 10000) return group(value, true);
        group(value / 10000, true);
        add(Word::Myriad);
        if (value % 10000 && value % 10000 < 1000) digit(0);
        group(value % 10000, false);
    }

    bool decimal(const char*& text, unsigned limit, unsigned precision) {
        const bool negative = consume(text, "-");
        unsigned value;
        if (!integer(text, value, limit)) return false;
        const char* fraction = nullptr;
        bool nonzero = false;
        if (consume(text, ".")) {
            if (!numeric(*text)) return false;
            fraction = text;
            while (numeric(*text)) {
                if (!precision--) return false;
                if (*text++ != '0') nonzero = true;
            }
            if (value == limit && nonzero) return false;
        }
        if (negative && (value || nonzero)) add(Word::Negative);
        number(value);
        if (fraction) {
            add(Word::Point);
            while (fraction < text) digit(*fraction++ - '0');
        }
        return true;
    }

    struct Label { const char* text; Word word; };

    bool weather(const char* text) {
        if (!strcmp(text, "天气数据已过期，请等待更新")) {
            add(Word::Stale);
            return true;
        }
        const char* sep = strstr(text, "，");
        const char* degree = sep ? strstr(sep + strlen("，"), "，气温") : nullptr;
        if (!degree || sep == text || degree == sep + strlen("，")) {
            add(Word::WeatherUnavailable);
            return true;
        }
        if (consume(text, "曲靖，")) add(Word::Qujing);
        constexpr static Label conditions[] = {
            {"晴", Word::Clear}, {"大致晴朗", Word::MostlyClear}, {"多云", Word::Cloudy}, {"阴", Word::Overcast},
            {"雾", Word::Fog}, {"毛毛雨", Word::Drizzle}, {"冻雨", Word::Icy}, {"小雨", Word::Rain},
            {"中雨", Word::Moderate}, {"大雨", Word::Heavy}, {"降雪", Word::Snow}, {"阵雨", Word::Shower},
            {"阵雪", Word::SnowShower}, {"雷暴", Word::Thunder}
        };
        const char* description = sep + strlen("，");
        for (auto& item : conditions) {
            const char* p = description;
            if (consume(p, item.text) && p == degree) {
                add(item.word);
                break;
            }
        }
        add(Word::Temperature);
        text = degree + strlen("，气温");
        if (!decimal(text, 100, 1) || strcmp(text, "摄氏度")) return false;
        add(Word::Celsius);
        return true;
    }

    bool reading(const A& action, const char* text) {
        if (!strcmp(text, "暂无有效读数")) {
            add(Word::NoReading);
            return true;
        }
        if (!action.name[0] || !consume(text, action.name) || !consume(text, "：")) return false;
        const char* age = strchr(text, '\n');
        if (!age) return false;
        const char* end = age++;
        unsigned seconds;
        if (!integer(age, seconds, 60) || strcmp(age, " 秒前更新")) return false;
        add(Word::Reading);
        constexpr static Label states[] = {
            {"开 ", Word::Active}, {"关 ", Word::Inactive}, {"开启 ", Word::Active}, {"关闭 ", Word::Inactive}
        };
        for (auto& state : states) {
            const char* p = text;
            if (consume(p, state.text) && p == end) {
                add(state.word);
                return true;
            }
        }
        const char* p = text;
        while (p < end && *p != ' ') ++p;
        if (p == end) return false;
        const char* unit = p + 1;
        const bool percentage = *unit == '%' && unit + 1 == end;
        if (percentage) add(Word::Percent);
        if (!decimal(text, 99999999, 6) || text != p) return false;
        if (unit == end || percentage) return true;
        constexpr static Label units[] = {
            {"°C", Word::Celsius}, {"℃", Word::Celsius}, {"摄氏度", Word::Celsius}, {"°F", Word::Fahrenheit},
            {"℉", Word::Fahrenheit}, {"度", Word::Degree}, {"°", Word::Degree}, {"V", Word::Volt},
            {"mV", Word::MilliVolt}, {"A", Word::Amp}, {"mA", Word::MilliAmp}, {"W", Word::Watt},
            {"kW", Word::Kilowatt}, {"kWh", Word::Energy}, {"Hz", Word::Hertz}, {"Pa", Word::Pressure},
            {"kPa", Word::Kpa}, {"lx", Word::Lux}, {"lux", Word::Lux}, {"m/s", Word::Speed},
            {"rpm", Word::Rpm}, {"RPM", Word::Rpm}, {"m", Word::Meter}, {"cm", Word::Cm}, {"mm", Word::Mm},
            {"ppm", Word::Ppm}, {"ms", Word::Millisecond}, {"s", Word::Second}, {"h", Word::Hour},
            {"KB", Word::Kb}, {"dBm", Word::Dbm}
        };
        for (auto& item : units) {
            const char* u = unit;
            if (consume(u, item.text) && u == end) {
                add(item.word);
                return true;
            }
        }
        add(Word::UnknownUnit);
        return true;
    }

    bool mqtt(const char*& text) {
        if (consume(text, "MQTT 已连接")) add(Word::MqttOnline);
        else if (consume(text, "MQTT 未连接")) add(Word::MqttOffline);
        else if (consume(text, "MQTT 状态不可用")) add(Word::MqttUnknown);
        else return false;
        return true;
    }

    void level(Word target, unsigned value) {
        add(target);
        add(Word::Percent);
        number(value);
    }

    bool compose(const A& action, const char* text) {
        unsigned value, kb, hours, minutes, seconds;
        if (!strcmp(text, "内存不足，暂时无法读取")) {
            add(Word::LowMemory);
            return true;
        }
        if (!strcmp(text, "请先核对电机参考位置")) {
            add(Word::Reference);
            return true;
        }
        if (!strcmp(text, "音量调整失败") || !strcmp(text, "亮度调整失败") ||
            !strcmp(text, "未提交，请检查电机页") || !strcmp(text, "未提交，请检查卡片和规则")) {
            add(Word::Failed);
            return true;
        }
        switch (action.kind) {
        case A::Overview:
            if (consume(text, "WiFi 已连接  ")) add(Word::Connected);
            else if (consume(text, "WiFi 未连接  ")) add(Word::Disconnected);
            else return false;
            if (!mqtt(text) || !consume(text, "\n内存可用 ") || !integer(text, kb, 99999) ||
                !consume(text, " KB  音量 ") || !integer(text, value, 100) || !consume(text, "%\n已运行 ") ||
                !integer(text, hours, 99999999) || !consume(text, " 小时 ") ||
                !integer(text, minutes, 59) || strcmp(text, " 分")) return false;
            level(Word::Volume, value);
            break;
        case A::Wifi:
            if (!strcmp(text, "WiFi 未连接")) add(Word::Disconnected);
            else if (!strcmp(text, "WiFi 信号暂不可用")) add(Word::NoSignal);
            else {
                if (!consume(text, "WiFi 已连接，信号 -") || !integer(text, value, 126) ||
                    !value || strcmp(text, " dBm")) return false;
                add(Word::Connected);
                add(Word::Signal);
                add(Word::Negative);
                number(value);
                add(Word::Dbm);
            }
            break;
        case A::Mqtt: return mqtt(text) && !*text;
        case A::Memory:
            if (!consume(text, "内部可用内存 ") || !integer(text, kb, 99999) || strcmp(text, " KB")) return false;
            add(Word::Memory);
            number(kb);
            add(Word::Kb);
            break;
        case A::Uptime:
            if (!consume(text, "已运行 ") || !integer(text, hours, 99999999) || !consume(text, " 小时 ") ||
                !integer(text, minutes, 59) || !consume(text, " 分 ") ||
                !integer(text, seconds, 59) || strcmp(text, " 秒")) return false;
            add(Word::Uptime);
            if (hours) { number(hours); add(Word::Hour); }
            if (minutes) { number(minutes); add(Word::Minute); }
            if (seconds || (!hours && !minutes)) { number(seconds); add(Word::Second); }
            break;
        case A::Volume: case A::SetVolume: case A::Light: case A::Brightness: {
            const bool volume = action.kind == A::Volume || action.kind == A::SetVolume;
            if (!consume(text, volume ? "当前音量 " : "当前亮度 ") ||
                !integer(text, value, 100) || strcmp(text, "%")) return false;
            level(volume ? Word::Volume : Word::Brightness, value);
            break;
        }
        case A::Weather: case A::Temperature: return weather(text);
        case A::Read: return reading(action, text);
        case A::MotorStatus:
            if (!strcmp(text, "电机指令处理中，运动状态未知")) add(Word::MotorPending);
            else if (!strcmp(text, "电机指令已应答，运动状态未知")) add(Word::MotorAck);
            else if (!strcmp(text, "电机指令未确认，请检查连接")) {
                add(Word::MotorUnconfirmed);
                break;
            } else if (strcmp(text, "电机运动状态未知")) return false;
            add(Word::MotionUnknown);
            break;
        case A::MotorForward: case A::MotorReverse: case A::MotorStop:
            if (action.kind == A::MotorForward && !strcmp(text, "正转请求已提交，请核对电机")) add(Word::Forward);
            else if (action.kind == A::MotorReverse && !strcmp(text, "反转请求已提交，请核对电机")) add(Word::Reverse);
            else if (action.kind == A::MotorStop && !strcmp(text, "停止请求已提交，请核对电机")) add(Word::Stop);
            else return false;
            add(Word::CheckMotor);
            break;
        case A::On: case A::Off:
            if (strcmp(text, "操作已提交，请核对开关状态")) return false;
            add(Word::SwitchRequest);
            break;
        case A::Draft:
            if (!consume(text, "规则草案（未启用）\n温度")) return false;
            add(Word::Draft);
            break;
        default: return false;
        }
        return true;
    }
};

} // namespace FastBee
#endif
