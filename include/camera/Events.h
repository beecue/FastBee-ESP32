#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace FastBee::Camera {

enum class Event : uint8_t { Enter, Leave, Stay, Absent, CountReached, InitFailed, CaptureError, Recovered, Invalid };

inline constexpr std::string_view EventNames[] = {
    "person_enter", "person_leave", "person_stay", "person_absent",
    "person_count_reached", "init_failed", "capture_error", "recovered"
};
inline constexpr size_t EventIdBytes = 66; // cam: + peripheral (40) + : + longest suffix (20) + NUL
static_assert(sizeof(EventNames) / sizeof(EventNames[0]) == static_cast<size_t>(Event::Invalid));

inline bool eventPrefix(std::string_view id) { return id.substr(0, 4) == "cam:"; }

inline bool eventSupported(Event event) {
#if FASTBEE_ENABLE_CAMERA_PERSON
    return event < Event::Invalid;
#else
    return event >= Event::InitFailed && event < Event::Invalid;
#endif
}

inline const char* eventLabel(Event event) {
    switch (event) {
#if FASTBEE_ENABLE_CAMERA_PERSON
        case Event::Enter: return "人形出现";
        case Event::Leave: return "人形离开";
        case Event::Stay: return "持续有人";
        case Event::Absent: return "持续无人";
        case Event::CountReached: return "人形出现次数达标";
#endif
        case Event::InitFailed: return "初始化失败";
        case Event::CaptureError: return "采集异常";
        case Event::Recovered: return "恢复正常";
        default: return "";
    }
}

inline bool eventPeripheral(std::string_view id) {
    if (id.empty() || id.size() > 40) return false;
    for (unsigned char c : id)
        if (c <= 32 || c == 127 || c == ':') return false;
    return true;
}

inline bool parseEvent(std::string_view id, std::string_view& peripheral, Event& event) {
    peripheral = {};
    event = Event::Invalid;
    if (!eventPrefix(id) || id.size() >= EventIdBytes) return false;
    id.remove_prefix(4);
    const auto separator = id.find(':');
    if (separator == id.npos || !eventPeripheral(id.substr(0, separator))) return false;
    for (size_t i = 0; i < static_cast<size_t>(Event::Invalid); ++i) {
        if (id.substr(separator + 1) != EventNames[i]) continue;
        peripheral = id.substr(0, separator);
        event = static_cast<Event>(i);
        return true;
    }
    return false;
}

inline bool makeEvent(char (&out)[EventIdBytes], std::string_view peripheral, Event event) {
    out[0] = 0;
    if (!eventPeripheral(peripheral) || !eventSupported(event)) return false;
    const auto suffix = EventNames[static_cast<size_t>(event)];
    if (5 + peripheral.size() + suffix.size() >= EventIdBytes) return false;
    std::memcpy(out, "cam:", 4);
    std::memcpy(out + 4, peripheral.data(), peripheral.size());
    out[4 + peripheral.size()] = ':';
    std::memcpy(out + 5 + peripheral.size(), suffix.data(), suffix.size());
    out[5 + peripheral.size() + suffix.size()] = 0;
    return true;
}

} // namespace FastBee::Camera
