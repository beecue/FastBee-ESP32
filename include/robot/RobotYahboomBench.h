#pragma once
#include "robot/RobotBoardYahboom.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE && FASTBEE_ROBOT_PROFILE == 6 && FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY
#include "robot/MotionHardware.h"
#include "robot/RobotAuxHardware.h"
#include <cmath>

namespace FastBee::Robot::Yahboom {

// Own the immutable, non-authorizing topology. Adapters are borrowed for boot
// lifetime. Bridge type, gating pins, approval epochs and polarity stay unset.
class FourMotorBench {
    using Ref = FourMotorReference;
    RobotMotionBoard motion{};
    MotionChassisHardware group{};
    RobotAuxHardware aux{};
    RobotBoardProfile profile{};
public:
    FourMotorBench(const FourMotorBench&) = delete;
    FourMotorBench& operator=(const FourMotorBench&) = delete;
    FourMotorBench(const FourMotorCandidate& worksheet, const RobotBoardProfile& ports,
                   RobotMotionAuthority& authority, RobotAuxInterlock& safety)
        : profile(candidateTemplate(worksheet)) {
        profile.observe = ports.observe;
        profile.commissioned.wiringReview = ports.commissioned.wiringReview;
        std::memcpy(profile.factoryMac, ports.factoryMac, sizeof(profile.factoryMac));
        std::strcpy(profile.commissioned.pcbRevision, Ref::photographedPcb);
        for (unsigned i = 0; i < 4; ++i) {
            auto& wheel = motion.wheels[i];
            const auto& pins = Ref::motors[i];
            wheel.pwm.first = pins.pwmA;
            wheel.pwm.second = pins.pwmB;
            wheel.pwm.frequencyHz = Ref::exampleMotorHz;
            wheel.counterSlot = i;
            wheel.counter.pinA = pins.encoderA;
            wheel.counter.pinB = pins.encoderB;
            std::strcpy(wheel.pwm.consumerId, "M1");
            std::strcpy(wheel.encoderId, "E1");
            wheel.pwm.consumerId[1] = wheel.encoderId[1] = char('1' + i);
        }
        motion.capacityProfile = aux.capacityProfile = 6;
        group.board = &motion;
        group.authority = &authority;
        profile.chassis = &group;
        profile.motionSafety = ports.motionSafety;
        aux.controller = RobotAuxController::YahboomMicroRosN4R2;
        aux.pan.port = RobotAuxServoPort::YahboomS1;
        aux.tilt.port = RobotAuxServoPort::YahboomS2;
        aux.board.pan = Ref::s1Command;
        aux.board.tilt = Ref::s2Command;
        std::strcpy(aux.pan.id, "S1");
        std::strcpy(aux.tilt.id, "S2");
        std::strcpy(aux.hornId, "buzzer");
        aux.hornOn = Ref::buzzerHigh;
        profile.aux = &aux;
        profile.auxSafety = &safety;
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
        profile.verifySensor = ports.verifySensor;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
        profile.battery = ports.battery;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
        profile.serial = ports.serial;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        profile.ros = ports.ros;
#endif
    }
    FourMotorBench(FourMotorCandidate&&, const RobotBoardProfile&, RobotMotionAuthority&, RobotAuxInterlock&) = delete;
    const RobotBoardProfile& board() const { return profile; }

    // One boot-relative clock. Times are the oldest sample of each group.
    struct Sample {
        uint32_t sampledMs = 0, gateMs = 0, sensorsMs = 0, agentMs = 0;
        uint32_t flash = 0, psram = 0, freeInternal = 0, largestBlock = 0;
        uint16_t batteryMv = 0, lowMv = 0;
        uint64_t gateId = 0;
        uint8_t counterMask = 0, idleMask = 0;
        bool inhibited = false, deadline = false, resetInput = false;
        bool imu = false, lidar = false, agent = false;
    };
    enum Fault : uint16_t {
        Identity = 1, Wiring = 2, MissingPorts = 4, Memory = 8, Power = 16,
        Feedback = 32, Sensors = 64, Battery = 128, Agent = 256, Clock = 512
    };
    struct Transition { uint32_t at; uint16_t faults; };
private:
    Transition history[8]{};
    unsigned cursor = 0, count = 0;
    uint16_t latched = 0;
    uint32_t lastNow = 0;
public:
    uint16_t seenFaults() const { return latched; }
    const Transition* recent(unsigned n) const {
        return n < count ? &history[(cursor + 7 - n) % 8] : nullptr;
    }
    // Zero means complete simulated evidence only. There is no arm operation.
    uint16_t inspect(const Sample& s, uint32_t now, uint32_t reserve, uint32_t block) {
        RobotBoardIdentity id{};
        uint16_t faults = 0;
        if (!profile.observe || !profile.observe(id) || id.kind != profile.commissioned.kind ||
            !id.wiringReview || id.wiringReview != profile.commissioned.wiringReview ||
            std::strncmp(id.pcbRevision, Ref::photographedPcb, sizeof(id.pcbRevision)) ||
            !Ref::matchesMemory(s.flash, s.psram, id.flashLines, id.psramLines)) faults |= Identity;
        if (std::strcmp(profile.yahboom->inspect(), "AUX_YAHBOOM_N4R2_UNVERIFIED")) faults |= Wiring;
        if (!profile.motionSafety
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
            || !profile.verifySensor
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
            || !profile.battery
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
            || !profile.serial
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
            || !profile.ros
#endif
        ) faults |= MissingPorts;
        if (!reserve || !block || s.freeInternal < reserve || s.largestBlock < block ||
            s.largestBlock > s.freeInternal) faults |= Memory;
        if (!s.inhibited || !s.deadline || !s.resetInput || s.idleMask != 15 ||
            !s.gateMs || now - s.gateMs > 50) faults |= Power;
        if (profile.motionSafety) {
            const auto gate = profile.motionSafety->read();
            if (!s.gateId || gate.id != s.gateId || gate.approval != profile.yahboom->gateReview ||
                !gate.valid || !gate.stampUs || now - uint32_t(gate.stampUs / 1000) > 50 ||
                gate.armed || !gate.inhibited || !gate.watchdogHealthy || !gate.emergencyReleased ||
                !gate.idleSignalConfirmed) faults |= Power;
        }
        if (s.counterMask != 15) faults |= Feedback;
        if (!s.imu || !s.lidar || !s.sensorsMs || now - s.sensorsMs > 250) faults |= Sensors;
        if (!s.lowMv || s.batteryMv <= s.lowMv) faults |= Battery;
        if (!s.agent || !s.agentMs || now - s.agentMs > 1000) faults |= Agent;
        if (!s.sampledMs || now - s.sampledMs > 50 || (count && now - lastNow > 0x7fffffffu)) faults |= Clock;
        if (!count || now - lastNow <= 0x7fffffffu) lastNow = now;
        latched |= faults;
        if (!count || recent(0)->faults != faults) {
            history[cursor] = {now, faults};
            cursor = (cursor + 1) % 8;
            if (count < 8) ++count;
        }
        return faults;
    }
};

// Fit wheel geometry and measure closed-loop step response from independent
// recorded traces only. No duty command, coefficient write or persistence.
struct FourWheelDiagnosis {
    struct Trace {
        float targetRpm = 0, travelRevs = 0, spinRevs = 0;
        float rpm[10]{};
        uint32_t stampMs[10]{};
        int16_t duty[10]{};
    };
    enum Fault : uint8_t { Input = 1, Timing = 2, Reverse = 4, Saturated = 8, Unsettled = 16,
                           Overshoot = 32, Geometry = 64, Stall = 128 };
    struct Result {
        uint8_t faults = 0;
        float diameterMm = 0, peakPct = 0, meanErrorPct = 0;
        uint32_t settledMs = 0;
    } wheels[4]{};
    float trackMm = 0;
    bool evaluate(const Trace (&traces)[4], float travelMm, float spinRad) {
        *this = {};
        if (!(travelMm >= 100 && travelMm <= 10000 && spinRad >= 1 && spinRad <= 20)) return false;
        bool valid = true;
        float track[4]{}, sum = 0, diameter = 0;
        for (unsigned i = 0; i < 4; ++i) {
            auto& w = wheels[i];
            const auto& t = traces[i];
            if (!(std::fabs(t.targetRpm) >= 1 && std::fabs(t.targetRpm) <= 500 &&
                  t.travelRevs >= .01f && t.travelRevs <= 500 && std::isfinite(t.spinRevs))) {
                w.faults |= Input;
                valid = false;
                continue;
            }
            w.diameterMm = travelMm / (3.14159265f * t.travelRevs);
            track[i] = 2 * (i < 2 ? -1 : 1) * t.spinRevs * travelMm / t.travelRevs / spinRad;
            if (!(w.diameterMm >= 10 && w.diameterMm <= 500 && track[i] >= 50 && track[i] <= 2000))
                w.faults |= Geometry;
            sum += track[i];
            diameter += w.diameterMm;
            unsigned tail = 0, stalled = 0;
            for (unsigned j = 0; j < 10; ++j) {
                if (j && (t.stampMs[j] - t.stampMs[j-1] < 5 || t.stampMs[j] - t.stampMs[j-1] > 100))
                    w.faults |= Timing;
                const float ratio = t.rpm[j] / t.targetRpm;
                if (!(std::fabs(ratio) <= 10)) { w.faults |= Input; continue; }
                if (ratio < -.05f) w.faults |= Reverse;
                if (ratio < .05f) ++stalled;
                if (std::abs(int(t.duty[j])) >= 990) w.faults |= Saturated;
                const float error = std::fabs(ratio - 1);
                w.meanErrorPct += error * 10;
                if ((ratio - 1) * 100 > w.peakPct) w.peakPct = (ratio - 1) * 100;
                tail = error <= .05f ? tail + 1 : 0;
            }
            if (stalled >= 5) w.faults |= Stall;
            if (tail < 3) w.faults |= Unsettled;
            else w.settledMs = t.stampMs[10 - tail] - t.stampMs[0];
            if (w.peakPct > 15) w.faults |= Overshoot;
            if (w.faults) valid = false;
        }
        for (unsigned i = 0; i < 4; ++i) {
            if (std::fabs(4 * track[i] - sum) > .05f * sum ||
                std::fabs(4 * wheels[i].diameterMm - diameter) > .05f * diameter) {
                wheels[i].faults |= Geometry;
                valid = false;
            }
        }
        if (valid) trackMm = sum / 4;
        return valid;
    }
};
} // namespace FastBee::Robot::Yahboom
#endif
