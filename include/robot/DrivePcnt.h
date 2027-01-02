#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PCNT
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ENABLE_ROBOT_PREVIEW || !CHIP_IS_ESP32S3
#error "PCNT requires the custom ESP32-S3 robot profile"
#endif
#include <math.h>
#include <stdint.h>

namespace FastBee::Robot {

enum class DriveCountMode : uint8_t { Unknown, SingleX1, SingleX2, QuadratureX2, QuadratureX4 };

struct DrivePcntConfig {
    DriveCountMode mode = DriveCountMode::Unknown;
    uint8_t pinA = 0xff;
    uint8_t pinB = 0xff;
    bool reversed = false;
    uint32_t glitchNs = 0;           // zero explicitly disables the filter
    uint32_t pulsesPerRev = 0;       // complete A cycles per encoder revolution, BEFORE multiplication
    float gearRatio = 0;             // encoder revolutions per output revolution
    uint32_t maxCountsPerSec = 0;    // after decoding, including tolerance
    uint32_t maxIntervalUs = 0;
};

struct DriveSample {
    bool valid = false;
    bool directionKnown = false;
    uint32_t stampUs = 0;
    uint32_t elapsedUs = 0;
    int64_t count = 0;
    int32_t delta = 0;
    float rpm = NAN;
};

class DriveCounterBackend {
public:
    // Override if failed open() can leave resources in quarantine.
    virtual bool quarantined() const { return false; }
    virtual ~DriveCounterBackend() = default;

private:
    friend class DrivePcnt;
    // Acquire exclusively, clear once before starting, roll back on failure.
    virtual bool open(const DrivePcntConfig& config) = 0;
    // Continuous accumulated count, represented modulo 2^32. Never clear on read.
    virtual bool read(uint32_t& raw) = 0;
    virtual bool close() = 0;
};

// Serialize with the resource manager. Backend lifetime encloses the session.
class DrivePcnt {
public:
    DrivePcnt() = default;
    DrivePcnt(const DrivePcnt&) = delete;
    DrivePcnt& operator=(const DrivePcnt&) = delete;
    ~DrivePcnt() { end(); }

    static uint8_t multiplier(DriveCountMode mode);
    static bool quadrature(DriveCountMode mode);
    static bool valid(const DrivePcntConfig& config);
    bool begin(const DrivePcntConfig& config, DriveCounterBackend& backend, uint32_t nowUs);
    bool sample(uint32_t nowUs, DriveSample& sample);
    bool end();
    bool faulted() const { return fault_; }

private:
    DriveCounterBackend* backend_ = nullptr;
    DrivePcntConfig config_{};
    int64_t count_ = 0;
    uint32_t previous_ = 0;
    uint32_t lastUs_ = 0;
    bool fault_ = false;
    bool quarantined_ = false;
};

} // namespace FastBee::Robot
#endif
