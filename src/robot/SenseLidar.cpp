#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_LIDAR_MS200
#include "robot/SenseLidar.h"
#include "core/UartReceiveFault.h"
#include <cstring>
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
#include <cmath>
#include <new>
#include <esp_heap_caps.h>
#endif

namespace FastBee::Robot {
namespace {
// Oradar PD-P2117008 rev A0, tables 2-1, 3-2, 5-2, 5-3 and §5 CRC example.
// https://www.orbbec.com/wp-content/uploads/2023/07/MS200-dToF-Lidar-user-manual-A0-20230605-1.pdf
constexpr uint8_t Header = 0x54, Points = 12;
constexpr uint16_t Turn = 36000, StampPeriod = 30000;
constexpr uint32_t InputTimeoutMs = 30; // local scheduling guard, not a protocol field
static_assert(SenseLidar::PacketBytes == 11 + 3 * Points, "MS200 packet length");

uint16_t little(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint8_t crc8(const uint8_t* bytes, size_t length) {
    uint8_t crc = 0;
    for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<uint8_t>((crc << 1) ^ ((crc & 0x80) ? 0x4d : 0));
    }
    return crc;
}

void increment(uint32_t& value, uint32_t by = 1) {
    value = UINT32_MAX - value < by ? UINT32_MAX : value + by;
}

#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
void clearScan(LidarScan& scan) {
    static_cast<SenseSample&>(scan) = SenseSample{};
    scan.durationMs = 0;
    for (int i = 0; i < 360; ++i) scan.rangesM[i] = scan.intensities[i] = NAN;
}
#endif
} // namespace

bool SenseLidar::begin(const SenseLidarConfig& c) {
    if (config_.epoch) return false;
    if (!SensorConfigEpoch::matches(c.epoch) || !c.sectors || c.sectors > LidarSample::MaxSectors ||
        c.maxAgeMs <= 66 || c.maxAgeMs > 2000 || (c.fullScan && !FASTBEE_ENABLE_LIDAR_FULL_SCAN)) {
        published_.fault = SenseFault::Config;
        return false;
    }
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    if (c.fullScan) {
        static_assert(sizeof(ScanPair) <= 16 * 1024, "scan memory budget");
        void* memory = heap_caps_malloc(sizeof(ScanPair), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!memory) {
            published_.fault = SenseFault::Memory;
            return false;
        }
        scans_ = new (memory) ScanPair;
        writing_ = 0;
    }
#endif
    stats_ = LidarStats{};
    config_ = c;
    published_ = LidarSample{};
    invalidate(SenseFault::Waiting);
    return true;
}

void SenseLidar::end() {
    invalidate(SenseFault::Off);
    receiveGeneration_ = port_ = 0;
    config_ = SenseLidarConfig{};
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    if (scans_) {
        scans_->~ScanPair();
        heap_caps_free(scans_);
        scans_ = nullptr;
    }
#endif
}

void SenseLidar::invalidate(SenseFault reason) {
    if (reason == SenseFault::Overrun) increment(stats_.overruns);
    ordered_ = synced_ = false;
    used_ = 0;
    published_.valid = false;
    published_.fault = reason;
    pending_ = LidarSample{};
}

void SenseLidar::expire(uint32_t nowMs) {
    if (!config_.epoch) return;
    if (!active(config_.epoch)) {
        invalidate(SenseFault::Config);
    } else if (receiveGeneration_ && !UartReceiveFault::healthy(port_, receiveGeneration_)) {
        invalidate(SenseFault::Bus);
    } else if ((ordered_ || used_) && nowMs - lastMs_ >= InputTimeoutMs) {
        increment(stats_.timeouts);
        invalidate(SenseFault::Stale);
    } else if (published_.valid) {
        published_.current(nowMs, config_.maxAgeMs, config_.epoch);
    }
}

LidarSample SenseLidar::snapshot(uint32_t nowMs) {
    expire(nowMs);
    if (published_.valid) return published_;
    LidarSample result;
    result.fault = published_.fault;
    result.sequence = published_.sequence;
    result.sampledMs = published_.sampledMs;
    return result;
}

#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
bool SenseLidar::copyScan(uint32_t nowMs, LidarScan& out) {
    expire(nowMs);
    if (!scans_ || !published_.valid) {
        clearScan(out);
        out.fault = scans_ ? published_.fault : SenseFault::Off;
        return false;
    }
    out = scans_->frames[writing_ ^ 1];
    return true;
}
#endif

void SenseLidar::crossing(uint32_t nowMs) {
    if (synced_) {
        const uint32_t duration = nowMs - pending_.sampledMs;
        if (!pending_.validPoints) {
            increment(stats_.noPoints);
            published_.fault = SenseFault::NoPoints;
            published_.valid = false;
        } else if (!duration || duration >= config_.maxAgeMs || published_.sequence == UINT32_MAX) {
            published_.fault = SenseFault::Stale;
            published_.valid = false;
        } else {
            pending_.sequence = published_.sequence + 1;
            pending_.valid = true;
            pending_.fault = SenseFault::None;
            pending_.durationMs = static_cast<uint16_t>(duration);
            published_ = pending_;
            increment(stats_.revolutions);
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
            if (scans_) {
                auto& ready = scans_->frames[writing_];
                static_cast<SenseSample&>(ready) = published_;
                ready.durationMs = published_.durationMs;
                writing_ ^= 1;
            }
#endif
        }
    }
    synced_ = true;
    pending_ = LidarSample{};
    pending_.sampledMs = nowMs; // age of the oldest contributing packet
    pending_.sectors = config_.sectors;
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    if (scans_) clearScan(scans_->frames[writing_]);
#endif
}

bool SenseLidar::decode(uint32_t nowMs) {
    const uint16_t speed = little(bytes_ + 2);
    const uint16_t first = little(bytes_ + 4);
    const uint16_t last = little(bytes_ + 42);
    const uint16_t stamp = little(bytes_ + 44);
    const uint32_t span = (last + Turn - first) % Turn;
    // 4500 points/s, 5..15 turns/s. The admission envelope allows angular
    // jitter, but never a backward packet disguised as a near-full turn.
    if (first >= Turn || last >= Turn || stamp >= StampPeriod || speed < 1800 || speed > 5400 ||
        span < 220 || span > 1980) {
        increment(stats_.badRange);
        invalidate(SenseFault::Range);
        return false;
    }
    if (ordered_) {
        const unsigned dt = (stamp + StampPeriod - stamp_) % StampPeriod;
        const unsigned gap = (first + Turn - endAngle_) % Turn;
        // 12 / 4500 s per packet, quantized to whole milliseconds. Reject
        // duplicates, reordered data and gaps rather than patching a scan.
        if (dt < 1 || dt > 4 || !gap || gap > 240) {
            increment(stats_.outOfOrder);
            invalidate(SenseFault::Order);
            return false;
        }
    }
    increment(stats_.packets);
    if ((!ordered_ && !first) || (ordered_ && first < endAngle_)) crossing(nowMs);
    uint16_t previous = first;
    for (unsigned i = 0; i < Points; ++i) {
        const uint16_t angle = (first + (span * i + 5) / (Points - 1)) % Turn;
        if (angle < previous) crossing(nowMs);
        previous = angle;
        const uint16_t mm = little(bytes_ + 6 + 3 * i);
        const uint8_t intensity = bytes_[8 + 3 * i];
        if (intensity < 16 || mm < 30 || mm > 12000) {
            increment(stats_.rejectedPoints);
            continue;
        }
        if (!synced_) continue; // discard the partial revolution on entry
        ++pending_.validPoints;
        auto& nearest = pending_.minMm[(uint32_t(angle) * config_.sectors) / Turn];
        if (!nearest || mm < nearest) nearest = mm;
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
        if (scans_) {
            auto& scan = scans_->frames[writing_];
            const unsigned bin = angle / 100;
            if (!std::isfinite(scan.rangesM[bin]) || mm * 0.001f < scan.rangesM[bin]) {
                scan.rangesM[bin] = mm * 0.001f;
                scan.intensities[bin] = intensity;
            }
        }
#endif
    }
    ordered_ = true;
    stamp_ = stamp;
    endAngle_ = last;
    return true;
}

// Keep a possible embedded next header, including one split across reads.
// At most 46 bytes survive. No recursive replay and no growing input queue.
void SenseLidar::discardPrefix() {
    size_t offset = 1;
    while (offset < used_ && (bytes_[offset] != Header ||
           (offset + 1 < used_ && (bytes_[offset + 1] & 31) != Points))) ++offset;
    increment(stats_.discardedBytes, static_cast<uint32_t>(offset));
    used_ -= offset;
    std::memmove(bytes_, bytes_ + offset, used_);
}

size_t SenseLidar::feed(const uint8_t* bytes, size_t count, uint32_t nowMs) {
    expire(nowMs);
    if (!active(config_.epoch) ||
        (receiveGeneration_ && !UartReceiveFault::healthy(port_, receiveGeneration_))) return 0;
    if ((!bytes && count) || count > BatchBytes) {
        invalidate(SenseFault::Overrun);
        return 0;
    }
    size_t accepted = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!used_ && bytes[i] != Header) {
            increment(stats_.discardedBytes);
            if (ordered_) invalidate(SenseFault::Frame);
            continue;
        }
        // A trickle of fragments must not renew a partial frame forever.
        if (!used_) lastMs_ = nowMs;
        bytes_[used_++] = bytes[i];
        const bool badLength = used_ == 2 && (bytes_[1] & 31) != Points;
        if (!badLength && used_ != PacketBytes) continue;
        if (badLength || crc8(bytes_, PacketBytes - 1) != bytes_[PacketBytes - 1]) {
            increment(badLength ? stats_.badLength : stats_.badCrc);
            discardPrefix();
            const size_t retained = used_;
            invalidate(badLength ? SenseFault::Frame : SenseFault::Crc);
            used_ = retained;
            continue;
        }
        used_ = 0;
        if (decode(nowMs)) {
            lastMs_ = nowMs;
            ++accepted;
        }
    }
    return accepted;
}
} // namespace FastBee::Robot
#endif
