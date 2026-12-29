#pragma once

#include "geometry.h"
#include <cstring>

namespace Jc {
constexpr int configBytes = 186;
constexpr uint16_t productReg = 0x8140, configReg = 0x8047, statusReg = 0x814e;
constexpr int le16(const uint8_t* bytes) { return bytes[0] | (bytes[1] << 8); }

inline bool validController(const uint8_t (&id)[10], const uint8_t (&config)[configBytes]) {
    uint8_t checksum = 0;
    for (int i = 0; i < configBytes-1; ++i) checksum += config[i];
    const unsigned maxPoints = config[5] & 15;
    return !std::memcmp(id, "911", 4) && checksum == 0 && maxPoints >= 1 && maxPoints <= 5 &&
           le16(id+6) == width && le16(id+8) == height &&
           le16(config+1) == width && le16(config+3) == height;
}

enum class Action { None, Redraw, Wake, Sleep, Finished };

struct Gesture {
    Chart chart;
    bool sleeping = false;
    bool blocked = false;
    bool pressed = false;
    int finger = -1, target = -1;
    uint32_t activity = 0, lastSample = 0;

    void cancel() {
        pressed = false;
        blocked = true;
        finger = target = -1;
    }

    Action idle(uint32_t now) {
        if (pressed && now - lastSample >= 250) cancel();
        if (!sleeping && now - activity >= 30000) {
            sleeping = true;
            return Action::Sleep;
        }
        return Action::None;
    }

    // Called only for a ready report successfully read and acknowledged.
    Action sample(unsigned count, int id, Point native, uint32_t now) {
        if (pressed && now - lastSample >= 250) cancel();
        lastSample = now;
        if (!count) {
            const bool commit = pressed && !blocked && !sleeping && target >= 0;
            pressed = blocked = false;
            finger = -1;
            if (!commit) return Action::None;
            chart.hits |= (1U << target);
            target = -1;
            if (chart.hits == 0x1ff) {
                if (chart.rotation == 3) return Action::Finished;
                ++chart.rotation;
                chart.hits = 0;
            }
            return Action::Redraw;
        }
        if (blocked) return Action::None;
        if (count != 1 || id < 0 || id > 4 || native.x < 0 || native.x >= width ||
            native.y < 0 || native.y >= height || (pressed && finger != id)) {
            cancel();
            return Action::None;
        }
        activity = now;
        if (sleeping) {
            sleeping = false;
            cancel();
            return Action::Wake;
        }
        const int hit = targetAt(logical(native, chart.rotation), chart.rotation);
        if (pressed && hit != target) {
            cancel();
        } else {
            pressed = true;
            finger = id;
            target = hit;
        }
        return Action::None;
    }
};
}  // namespace Jc
