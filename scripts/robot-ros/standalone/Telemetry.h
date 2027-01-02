#pragma once

#include "robot/MicroRosClient.h"

#include <cstring>

namespace FastBee::Robot::Standalone {
// Only the onboard console bridge described in Yahboom's four-motor serial transport course.
// No motor, sensor, servo or drive-controller wiring is inferred from this link.
constexpr uint32_t baud = 921600;
constexpr uint32_t flashBytes = 4u << 20;
constexpr uint32_t ramFloor = 32u << 10;
constexpr uint32_t blockFloor = 8u << 10;

inline bool matches(uint32_t flash, uint32_t detectedRam, uint32_t requestedRam) {
    return flash == flashBytes && (requestedRam == 0 || requestedRam == (2u << 20)) &&
           detectedRam == requestedRam;
}

inline bool memoryReady(size_t freeInternal, size_t largest) {
    return freeInternal >= ramFloor && largest >= blockFloor;
}

inline MicroRosConfig config() {
    MicroRosConfig c;
    std::strcpy(c.node, "fastbee_s3");
    c.domain = 20;
    c.count = 2;
    auto& uptime = c.mappings[0];
    std::strcpy(uptime.topic, "/fastbee/uptime_seconds");
    std::strcpy(uptime.source, "uptimeSeconds");
    uptime.type = MicroRosType::Float32;
    auto& heap = c.mappings[1];
    std::strcpy(heap.topic, "/fastbee/internal_free_bytes");
    std::strcpy(heap.source, "internalFreeBytes");
    heap.type = MicroRosType::Int32;
    return c;
}

struct Telemetry {
    uint32_t sequence[2] = {};

    bool sample(const MicroRosMapping& m, MicroRosSample& out, int64_t us, size_t freeInternal) {
        if (us < 0 || m.subscribe) return false;
        unsigned i;
        if (m.type == MicroRosType::Float32 && !std::strcmp(m.source, "uptimeSeconds")) {
            i = 0;
            out.scalar.f32 = float(us) / 1000000.0f;
        } else if (m.type == MicroRosType::Int32 && !std::strcmp(m.source, "internalFreeBytes") &&
                   freeInternal && freeInternal <= INT32_MAX) {
            i = 1;
            out.scalar.i32 = int32_t(freeInternal);
        } else {
            return false;
        }
        out.sampledMs = uint32_t(us / 1000);
        if (!++sequence[i]) ++sequence[i];
        out.sequence = sequence[i];
        return true;
    }
};
}  // namespace FastBee::Robot::Standalone
