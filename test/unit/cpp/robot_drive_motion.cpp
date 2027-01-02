// Keep the real motion group, controller, both IDF adapters and lease table
// together. Only the platform, board authority and SDK calls are host fixtures.
#include "RobotMotionHardware.h"
#include "robot_motion_service_mocks/IsolatedMotion.h"
#include "core/CheckedAdc.h"
#include "core/PeripheralManager.h"
#include <cassert>
#include <cmath>
#include <cstring>

using namespace FastBee;
using namespace FastBee::Robot;
using MotionService::Group;

namespace FastBee {
bool adcPinUnavailable(uint8_t pin) { return PeripheralManager::getInstance().adc == pin; }
bool Robot::MotionService::stopRequested() { return false; }

static TestPwm& gateFor(int pin) {
    assert(pin == 4 || pin == 9);
    return drivePwms[pin == 9 ? 1 : 0];
}

ControlOutput::~ControlOutput() { end(); }
bool ControlOutput::begin(const String& id, const String&, ResourceConsumerRole role) {
    const auto* gpio = PeripheralManager::getInstance().getPeripheral(id);
    assert(gpio && role == ResourceConsumerRole::Peripheral);
    auto& gate = gateFor(gpio->pins[0]);
    if (gate.gateClaimed) return false;
    _pin = gpio->pins[0];
    gate.gateClaimed = gate.inhibited = true;
    return true;
}
bool ControlOutput::owned() const { return _pin >= 0 && gateFor(_pin).gateClaimed; }
bool ControlOutput::isHigh() const { return owned() && gateFor(_pin).inhibited; }
bool ControlOutput::high() {
    assert(owned());
    gateFor(_pin).inhibited = true;
    return true;
}
bool ControlOutput::low() {
    auto& gate = gateFor(_pin);
    assert(owned() && gate.inhibited && gate.started);
    gate.inhibited = false;
    ++gate.arms;
    return !gate.failEnable;
}
bool ControlOutput::end() {
    if (_pin < 0) return true;
    assert(isHigh() && !gateFor(_pin).timer);
    gateFor(_pin).gateClaimed = false;
    _pin = -1;
    return true;
}
} // namespace FastBee

namespace {
struct Authority final : RobotMotionAuthority {
    RobotMotionSafety observe(const RobotMotionBoard& b) const override {
        return {testMicros, b.approval, true, true, true, true, false};
    }
    bool sessionActive(uint64_t actor) const override { return actor == 7; }
    bool dedicated(uint8_t) const override { return true; }
    bool restoreIdle(uint8_t first, uint8_t second) override {
        if (first == 1 || first == 7) {
            const auto& unit = drivePwms[first == 1 ? 0 : 1];
            assert(unit.gateClaimed && unit.inhibited && !unit.timer);
            if (first == 1 && failRestore) return false;
        }
        return robotMotionPinClaimed(first) && robotMotionPinClaimed(second);
    }
    void trip() override { tripped = true; }
    bool resetConfirmed(uint64_t) override { return false; }
    bool tripped = false, failRestore = false;
};

// Test-only, deliberately asymmetric wiring, resolution and shaft polarity.
void configure(RobotMotionBoard& board, RobotConfig& active) {
    auto& pm = PeripheralManager::getInstance();
    board.capacityProfile = FASTBEE_ROBOT_PROFILE;
    board.peripheralVersion = pm.version;
    board.configRevision = active.revision = 1;
    board.approval = 11;
    board.outputDeadlineUs = 20000;
    board.stoppingTimeUs = 100000;
    board.stoppingDistanceMm = 50;
    auto& config = board.motion;
    config.commandTimeoutUs = 100000;
    config.leaseTimeoutUs = 300000;
    config.maxSampleAgeUs = 10000;
    config.maxPermille = 800;
    config.stallTimeoutUs = 100000;
    config.stallTargetRpm = 20;
    config.movingRpm = 5;
    config.odometry = true;
    auto& layout = config.layout;
    layout.differential = true;
    layout.count = active.drive.wheelCount = 2;
    std::strcpy(active.drive.model, "diff2");
    active.drive.diameterMm = 200;
    active.drive.trackMm = 400;
    layout.diameterM = 0.2f;
    layout.trackM = 0.4f;
    layout.maxSpeedMps = active.drive.maxSpeedMps = 1;
    layout.maxAccelMps2 = 100;
    for (uint8_t i = 0; i < 2; ++i) {
        auto& wheel = layout.wheel[i];
        wheel.motorId = 10 + i;
        wheel.feedbackId = 20 + i;
        wheel.countsPerRev = 600;
        wheel.driveSign = wheel.feedbackSign = 1;
        wheel.maxRpm = 300;
        wheel.maxRpmPerSecond = 6000;
        wheel.maxMeasuredRpm = 400;
        wheel.gearRatio = 2;
        wheel.left = !i;
        config.pid[i] = {wheel.feedbackId, wheel.motorId, 200, MotionRpmUnit, MotionPeriodUs, 10000,
                         2, 0, 0, -800, 800, 0};
        auto& axis = board.wheels[i];
        auto& p = axis.pwm;
        p.bridge = i ? DriveBridge::Drv8835InIn : DriveBridge::Drv8835PhaseEnable;
        p.owner = wheel.motorId;
        p.group = 0;
        p.slot = axis.counterSlot = i;
        p.first = i ? 7 : 1;
        p.second = i ? 8 : 2;
        p.gatePin = i ? 9 : 4;
        p.frequencyHz = i ? 10000 : 20000;
        std::strcpy(p.consumerId, i ? "motorB" : "motorA");
        std::strcpy(p.gateId, i ? "gateB" : "gateA");
        std::strcpy(axis.encoderId, i ? "right" : "left");
        auto& draft = active.drive.wheels[i];
        std::strcpy(draft.motor, p.consumerId);
        std::strcpy(draft.encoder, axis.encoderId);
        draft.reversed = bool(i);
        axis.motor = {p.bridge, bool(i), 100, 800, 5000, 9000, 15000};
        axis.counter = {i ? DriveCountMode::QuadratureX4 : DriveCountMode::QuadratureX2,
                        uint8_t(i ? 10 : 5), uint8_t(i ? 38 : 6), bool(i), 100,
                        i ? 150u : 300u, 2, 5000, 15000};
        auto& gate = pm.gates[i];
        gate.id = p.gateId;
        gate.enabled = true;
        gate.pinCount = 1;
        gate.pins[0] = p.gatePin;
        gate.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
        gate.params.gpio.initialState = GPIOState::STATE_HIGH;
    }
}

void step(Group& group) {
    testMicros = group.lastSample + MotionPeriodUs;
    group.tick(testMicros);
}

void checkReleased() {
    for (unsigned i = 0; i < 2; ++i) {
        assert(!drivePwms[i].gateClaimed && !drivePwms[i].timer && !driveCounters[i].opened);
    }
    for (uint8_t pin = 0; pin < 49; ++pin) assert(!robotMotionPinClaimed(pin));
    for (uint8_t i = 0; i < RobotResourceLeases::capacity; ++i)
        assert(RobotResourceLeases::instance().state(i) == RobotResourceLeases::State::Free);
}

void run(const RobotMotionBoard& board, Authority& authority, bool outputFailure) {
    Group group(board, authority);
    assert(!group.open() && group.healthy());
    step(group);
    const MotionControl::Permit permit{{OrdinaryControl::Source::Http, 7}, 8, 2};
    const uint32_t issued = uint32_t(esp_timer_get_time());
    assert(group.control.acquire(permit, issued));
    assert(group.control.drive(permit, 1, issued, issued, 0.5f, 0));
    step(group);
    assert(drivePwms[0].inhibited && drivePwms[1].inhibited);
    drivePwms[1].failEnable = outputFailure;
    step(group);
    if (outputFailure) {
        // Second gate may already be low before reporting failure. The first
        // wheel must also be inhibited, and healthy() must reject the group.
        assert(drivePwms[0].arms && drivePwms[1].arms);
        assert(group.control.status().fault == MotionFault::Output);
        drivePwms[1].failEnable = false;
    } else {
        assert(!drivePwms[0].inhibited && !drivePwms[1].inhibited);
        assert(drivePwms[0].outputs[0].force == 0 && drivePwms[0].outputs[1].force == -1);
        assert(drivePwms[1].outputs[0].force == 0 && drivePwms[1].outputs[1].force == -1);
        // Two positive A cycles at x2, one negative A/B cycle at x4.
        for (int i = 0; i < 2; ++i) {
            driveCounters[0].edge(5, true, true);
            driveCounters[0].edge(5, false, false);
        }
        driveCounters[1].edge(10, true, false);
        driveCounters[1].edge(38, true, true);
        driveCounters[1].edge(10, false, true);
        driveCounters[1].edge(38, false, false);
        step(group);
        // Motor RPM is measured before the 2:1 gearbox. Chassis speed uses
        // 20 wheel RPM, with neither the direction nor the ratio applied twice.
        const auto& state = group.control.status();
        assert(state.feedbackValid && state.measuredRpm[0] == 40 && state.measuredRpm[1] == 40);
        assert(std::abs(state.speedMps - 0.20943951f) < 0.00001f && state.yawRadps == 0);
        driveCounters[1].failRead = true;
        step(group);
        driveCounters[1].failRead = false;
        assert(!state.feedbackValid && state.fault == MotionFault::Feedback);
    }
    assert(!group.healthy() && group.control.status().locked && !group.control.status().permit.generation);
    const auto armsA = drivePwms[0].arms, armsB = drivePwms[1].arms;
    step(group); // Transient SDK error removed, original driver fault remains.
    assert(!group.healthy() && !group.control.reset() && !group.control.status().targetActive);
    assert(drivePwms[0].arms == armsA && drivePwms[1].arms == armsB);
    assert(drivePwms[0].inhibited && drivePwms[1].inhibited && group.close());
    checkReleased();
}
} // namespace

int main() {
    RobotMotionBoard board;
    RobotConfig active;
    Authority authority;
    configure(board, active);
    assert(!MotionService::review(board, active));
    {
        Group group(board, authority);
        drivePwms[1].failSecond = true;
        const auto* reason = group.open();
        assert(reason && !std::strcmp(reason, "MOTION_GATE_FAILED") && group.close());
        drivePwms[1].failSecond = false;
        checkReleased();
    }
    {
        Group group(board, authority);
        driveCounters[1].failSecond = true;
        const auto* reason = group.open();
        assert(reason && !std::strcmp(reason, "MOTION_PCNT_FAILED") && group.close());
        driveCounters[1].failSecond = false;
        checkReleased();
    }
    run(board, authority, true);
    run(board, authority, false);
    assert(!authority.tripped);
    Group retained(board, authority);
    assert(!retained.open());
    authority.failRestore = true;
    assert(!retained.close() && authority.tripped);
    assert(drivePwms[0].gateClaimed && drivePwms[0].inhibited && robotMotionPinClaimed(1));
    assert(RobotResourceLeases::instance().state(4) == RobotResourceLeases::State::Quarantined);
}
