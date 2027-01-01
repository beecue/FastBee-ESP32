#pragma once
#include "robot/SenseSample.h"
#if FASTBEE_ENABLE_IMU_ICM42670P
#include <cstddef>
#include <memory>

namespace FastBee::Robot {
struct ImuBias {
    float accelMps2[3]{}, gyroRadps[3]{};
    bool calibrated = false;
    bool validFor(uint8_t accelG, uint16_t gyroDps) const;
};

struct SenseImuConfig {
    char busId[32]{}, int1Id[32]{};
    uint32_t epoch = 0, maxAgeMs = 0;
    uint16_t gyroDps = 0;
    uint8_t address = 0, accelG = 0;
    ImuBias bias{};
};

struct ImuSample : SenseSample {
    float accelMps2[3]{}, gyroRadps[3]{};
    bool calibrated = false;
};

// Bench calibration requires a verified stationary pose in sensor axes.
// All tolerances are supplied by the caller in SI units.
struct ImuCalibration {
    float gravityMps2[3]{};
    float maxAccelError = 0, maxGyroError = 0, maxAccelSpan = 0, maxGyroSpan = 0;
    uint16_t frames = 0;
};

class SenseImuBus {
public:
    virtual ~SenseImuBus() = default;
    virtual bool open(const SenseImuConfig& config) = 0;
    virtual bool read(uint8_t reg, uint8_t* bytes, size_t size) = 0;
    virtual bool write(uint8_t reg, uint8_t value) = 0;
    virtual bool interruptReady(bool& high) = 0;
    virtual uint32_t clockMs() const = 0;
    virtual bool close() = 0;
};

class SenseImu {
public:
    SenseImu() = default;
    SenseImu(const SenseImu&) = delete;
    SenseImu& operator=(const SenseImu&) = delete;
    // bus must outlive the driver. Keep both alive until end returns true.
    bool begin(const SenseImuConfig& config, SenseImuBus& bus, uint32_t nowMs);
    bool poll(uint32_t nowMs); // true only when a new six-axis sample is published
    ImuSample snapshot(uint32_t nowMs);
    bool calibrate(const ImuCalibration& calibration);
    const ImuBias& bias() const { return config_.bias; }
    bool calibrating() const { return calibration_ != nullptr; }
    uint32_t warmupRemainingMs(uint32_t nowMs) const;
    bool end(uint32_t nowMs);
    bool needsRestart() const { return restartRequired_; }
    uint32_t missed() const { return missed_; }
    uint32_t maxGapMs() const { return maxGap_; }

private:
    bool invalidate(SenseFault reason);
    bool matches(uint8_t reg, uint8_t value);
    bool checkMode();
    bool accumulate(const float (&raw)[6]);
    SenseImuBus* bus_ = nullptr;
    // The bus consumes the IDs at open. Keep only the operating parameters.
    struct {
        uint32_t epoch, maxAgeMs;
        uint16_t gyroDps;
        uint8_t accelG;
        bool useInterrupt;
        ImuBias bias;
    } config_{};
    ImuSample samples_[2]{};
    uint8_t published_ = 0;
    uint8_t saved_[4]{};
    uint8_t gyroSetting_ = 0, accelSetting_ = 0;
    uint32_t started_ = 0, missed_ = 0, maxGap_ = 0;
    uint8_t pendingRestore_ = 0;
    bool powered_ = false, warming_ = false, stopping_ = false;
    bool restartRequired_ = false;
    // Normal acquisition never needs the bench calibration workspace.
    struct Calibration {
        ImuCalibration target;
        uint16_t count = 0;
        float sums[6]{}, minima[6]{}, maxima[6]{};
    };
    std::unique_ptr<Calibration> calibration_;
};
} // namespace FastBee::Robot
#endif
