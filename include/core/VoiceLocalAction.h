#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace FastBee {
// Only a separately framed, turn-bound ASR intent may propose a local
// operation. The model's answer is display text and never enters this parser.
struct VoiceLocalAction {
    enum Kind : uint8_t { None, Memory, Mqtt, Wifi, Uptime, Volume, SetVolume, Light, Read, On, Off, Draft, Overview,
                          MotorForward, MotorReverse, MotorStop, Weather, Temperature, Brightness, MotorStatus };
    Kind kind = None;
    uint8_t value = 0;
    bool above = false, enable = false;
    char name[37]{};

    bool motor() const {
        return kind == MotorForward || kind == MotorReverse || kind == MotorStop;
    }
    bool control() const {
        return motor() || kind == SetVolume || kind == Light || kind == On || kind == Off;
    }

    // The device may resolve these locally on an established binding.
    // All writes to peripherals, new actions and drafts stay opt-in.
    bool immediate() const {
        switch (kind) {
        case Temperature: case Brightness: case MotorStatus:
        case Overview: case Memory: case Mqtt: case Wifi: case Uptime: case Volume: case Read: case Weather:
            return true;
        case SetVolume:
            return value >= 1 && value <= 100;
        default: return false;
        }
    }

    static VoiceLocalAction parse(const char* s) {
        VoiceLocalAction a;
        if (!s || !*s) return a;
        if (!strcmp(s, "overview")) a.kind = Overview;
        else if (!strcmp(s, "brightness")) a.kind = Brightness;
        else if (!strcmp(s, "motor-status")) a.kind = MotorStatus;
        else if (!strcmp(s, "temperature")) a.kind = Temperature;
        else if (!strcmp(s, "weather")) a.kind = Weather;
        else if (!strcmp(s, "motor-forward")) a.kind = MotorForward;
        else if (!strcmp(s, "motor-reverse")) a.kind = MotorReverse;
        else if (!strcmp(s, "motor-stop")) a.kind = MotorStop;
        else if (!strcmp(s, "memory")) a.kind = Memory;
        else if (!strcmp(s, "mqtt")) a.kind = Mqtt;
        else if (!strcmp(s, "wifi")) a.kind = Wifi;
        else if (!strcmp(s, "uptime")) a.kind = Uptime;
        else if (!strcmp(s, "volume")) a.kind = Volume;
        else if (!strncmp(s, "vol-", 4) || !strncmp(s, "light-", 6)) {
            a.kind = *s == 'v' ? SetVolume : Light;
            s += a.kind == SetVolume ? 4 : 6;
            if (!number(s, a.value) || !a.value || *s) return {};
        } else {
            if (!strncmp(s, "read-", 5)) { a.kind = Read; s += 5; }
            else if (!strncmp(s, "on-", 3)) { a.kind = On; s += 3; }
            else if (!strncmp(s, "off-", 4)) { a.kind = Off; s += 4; }
            else if (!strncmp(s, "rule-", 5)) {
                a.kind = Draft;
                s += 5;
                if (!strncmp(s, "hi-", 3)) a.above = true;
                else if (strncmp(s, "lo-", 3)) return {};
                s += 3;
                if (!strncmp(s, "on-", 3)) { a.enable = true; s += 3; }
                else if (!strncmp(s, "off-", 4)) s += 4;
                else return {};
                if (!number(s, a.value) || a.value > 99 || *s++ != '-') return {};
            } else return {};
            if (!decodeName(s, a.name)) return {};
        }
        return a;
    }

    void describe(char* out, size_t n) const {
        const char* label = "";
        switch (kind) {
        case Overview: label = "查看本机运行状态？"; break;
        case Brightness: label = "查看当前亮度？"; break;
        case MotorStatus: label = "查看电机指令状态？"; break;
        case Temperature: label = "查看当前气温？"; break;
        case Weather: label = "查看本机天气？"; break;
        case MotorForward: label = "步进电机正转？"; break;
        case MotorReverse: label = "步进电机反转？"; break;
        case MotorStop: label = "停止步进电机？"; break;
        case Memory: label = "查看本机可用内存？"; break;
        case Mqtt: label = "查看 MQTT 连接状态？"; break;
        case Wifi: label = "查看 WiFi 信号？"; break;
        case Uptime: label = "查看本机运行时间？"; break;
        case Volume: label = "查看当前音量？"; break;
        case SetVolume: case Light:
            snprintf(out, n, "将%s调到 %u%%？", kind == SetVolume ? "音量" : "亮度", unsigned(value)); return;
        case Read: case On: case Off:
            snprintf(out, n, "%s「%s」？", kind == Read ? "查询" : kind == On ? "打开" : "关闭", name); return;
        case Draft:
            snprintf(out, n, "预览草案：温度%s%u度%s%s", above ? "高于" : "低于",
                     unsigned(value), enable ? "打开" : "关闭", name); return;
        case None: break;
        }
        snprintf(out, n, "%s", label);
    }

private:
    static bool number(const char*& s, uint8_t& out) {
        if (*s < '0' || *s > '9' || (*s == '0' && s[1] >= '0' && s[1] <= '9')) return false;
        unsigned v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s++ - '0');
            if (v > 100) return false;
        }
        out = static_cast<uint8_t>(v);
        return true;
    }
    static int digit(char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    }
    static bool decodeName(const char* s, char (&name)[37]) {
        size_t n = 0;
        while (*s) {
            int hi = digit(*s++), lo = digit(*s++);
            if (hi < 0 || lo < 0 || n >= sizeof(name) - 1) return false;
            name[n++] = static_cast<char>((hi << 4) | lo);
        }
        const auto* bytes = reinterpret_cast<const uint8_t*>(name);
        for (size_t i = 0; i < n;) {
            const auto c = bytes[i++];
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) continue;
            if (c < 0xe4 || c > 0xe9 || i + 2 > n || (bytes[i] & 0xc0) != 0x80 ||
                (bytes[i+1] & 0xc0) != 0x80 || (c == 0xe4 && bytes[i] < 0xb8)) return false;
            i += 2;
        }
        return n != 0;
    }
};
} // namespace FastBee
