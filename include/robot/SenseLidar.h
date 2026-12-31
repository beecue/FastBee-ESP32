#pragma once
#include "robot/SenseSample.h"
#if FASTBEE_ENABLE_LIDAR_MS200
#include <cstddef>

namespace FastBee::Robot {
struct SenseLidarConfig {
    uint32_t epoch = 0, maxAgeMs = 0;
    uint8_t sectors = 0;
    bool fullScan = false;
};

struct LidarSample : SenseSample {
    static constexpr uint8_t MaxSectors = FASTBEE_USE_PSRAM ? 64 : 32;
    // Clockwise in the sensor frame, starting at its zero mark. 0 means
    // unknown, never clear. valid alone does not validate a given sector.
    uint16_t minMm[MaxSectors]{};
    uint16_t validPoints = 0, durationMs = 0;
    uint8_t sectors = 0;
};

#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
struct LidarScan : SenseSample {
    // 360 clockwise one-degree bins, nearest return and its intensity.
    // Missing bins are NaN. Convert coordinates explicitly at the ROS boundary.
    float rangesM[360], intensities[360];
    uint16_t durationMs = 0;
};
#endif

struct LidarStats {
    uint32_t packets = 0, revolutions = 0, badLength = 0, badCrc = 0;
    uint32_t badRange = 0, outOfOrder = 0, rejectedPoints = 0;
    uint32_t noPoints = 0, overruns = 0, timeouts = 0, discardedBytes = 0;
};

class SenseLidar {
public:
    static constexpr size_t PacketBytes = 47, BatchBytes = 256;
    SenseLidar() = default;
    ~SenseLidar() { end(); }
    SenseLidar(const SenseLidar&) = delete;
    SenseLidar& operator=(const SenseLidar&) = delete;

    bool begin(const SenseLidarConfig& config);
    // Nonblocking, single consumer. Returns the number of accepted packets.
    size_t feed(const uint8_t* bytes, size_t count, uint32_t nowMs);
    void invalidate(SenseFault reason);
    LidarSample snapshot(uint32_t nowMs);
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    bool copyScan(uint32_t nowMs, LidarScan& out);
#endif
    bool active(uint32_t epoch) const { return config_.epoch == epoch && SensorConfigEpoch::matches(epoch); }
    const LidarStats& stats() const { return stats_; }
    void end();

private:
    friend class SenseUart;
    void discardPrefix();
    bool decode(uint32_t nowMs);
    void crossing(uint32_t nowMs);
    void expire(uint32_t nowMs);
    SenseLidarConfig config_{};
    LidarStats stats_{};
    LidarSample published_{}, pending_{};
    uint8_t bytes_[PacketBytes]{};
    size_t used_ = 0;
    uint32_t lastMs_ = 0;
    uint32_t receiveGeneration_ = 0;
    uint8_t port_ = 0;
    uint16_t endAngle_ = 0, stamp_ = 0;
    bool ordered_ = false, synced_ = false;
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    struct ScanPair { LidarScan frames[2]; };
    ScanPair* scans_ = nullptr;
    uint8_t writing_ = 0;
#endif
};
} // namespace FastBee::Robot
#endif
