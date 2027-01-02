#include "core/FeatureFlags.h"
#include "robot/DriveMcpwmIdf.h"
#include "robot/DrivePcntIdf.h"
#include <cassert>
#include <cmath>
#include <cstring>

using namespace FastBee;
using namespace FastBee::Robot;

// Synthetic pin numbers in this harness are not board defaults.
struct Pins final : DrivePinGuard {
    bool deny = false, revoked = false, quarantined = false;
    uint8_t busy[49]{};
    unsigned acquired = 0, released = 0;
    Handle last{};
    bool reserve(const Handle& h, const ResourceClaim& c) override {
        assert(RobotResourceLeases::instance().accepts(h));
        assert(c.shareMode == ResourceShareMode::EXCLUSIVE && (c.pinCount == 1 || c.pinCount == 2));
        if (deny) return false;
        for (unsigned i = 0; i < c.pinCount; ++i)
            if (busy[c.pins[i]]) return false;
        for (unsigned i = 0; i < c.pinCount; ++i) busy[c.pins[i]] = h.slot + 1;
        last = h;
        ++acquired;
        return true;
    }
    bool current(const Handle& h) const override {
        return !revoked && RobotResourceLeases::instance().accepts(h);
    }
    bool release(const Handle& h, bool clean) override {
        assert(RobotResourceLeases::instance().state(h.slot) == RobotResourceLeases::State::Cleaning);
        if (!clean) {
            quarantined = true;
            return false;
        }
        for (auto& pin : busy) if (pin == h.slot + 1) pin = 0;
        ++released;
        return true;
    }
};

#if FASTBEE_ENABLE_DC_MOTOR
namespace FastBee {
ControlOutput::~ControlOutput() { end(); }
bool ControlOutput::begin(const String& id, const String& consumer, ResourceConsumerRole role) {
    assert(id == "gate" && consumer == "test" && role == ResourceConsumerRole::Peripheral);
    if (pwm.gateClaimed) return false;
    _pin = 9;
    pwm.gateClaimed = pwm.inhibited = true;
    return !pwm.failGate;
}
bool ControlOutput::owned() const { return _pin == 9 && pwm.gateClaimed; }
bool ControlOutput::isHigh() const { return owned() && pwm.inhibited; }
bool ControlOutput::high() {
    if (!owned() || pwm.failGate) return false;
    pwm.inhibited = true;
    return true;
}
bool ControlOutput::low() {
    assert(owned() && pwm.inhibited && pwm.started);
    ++pwm.arms;
    pwm.inhibited = false;
    return !pwm.failEnable; // error after the output could have changed
}
bool ControlOutput::end() {
    if (_pin == -1) return true;
    assert(owned() && pwm.inhibited);
    pwm.gateClaimed = false;
    _pin = -1;
    return true;
}
} // namespace FastBee

static DriveMcpwmBinding binding(DriveBridge bridge) {
    DriveMcpwmBinding b;
    b.owner = 42;
    b.group = b.slot = 0;
    b.first = 7;
    b.second = 8;
    b.gatePin = 9;
    std::strcpy(b.gateId, "gate");
    std::strcpy(b.consumerId, "test");
    b.bridge = bridge;
    b.frequencyHz = 20000;
    return b;
}

static DriveMotorConfig motorConfig(DriveBridge bridge) {
    return {bridge, false, 50, 900, 1000, 15000, 20000};
}

static bool tickMotor(DriveMotor& motor, uint32_t sampleUs, uint32_t processingUs = 0) {
    driveNowUs = uint64_t(sampleUs) + processingUs;
    return motor.tick(sampleUs);
}

static void driveSequence(DriveBridge bridge, bool reversed) {
    Pins pins;
    DriveMcpwmIdf outputs(pins, binding(bridge));
    DriveMotor motor;
    auto c = motorConfig(bridge);
    c.reversed = reversed;
    assert(motor.begin(c, outputs));
    assert(pwm.started && pwm.inhibited && pwm.period == 1000 && pwm.outputs[0].pin == 7 && pwm.outputs[1].pin == 8);
    const auto firstLease = pins.last;
    DriveMotor other;
    assert(!other.begin(c, outputs));
    uint32_t now = UINT32_MAX - 11000;
    auto run = [&](int16_t target) {
        assert(motor.setTarget(target) && tickMotor(motor, now));
        now += 10000;
    };
    auto check = [&](bool reverse, unsigned magnitude) {
        assert(!pwm.inhibited);
        if (bridge == DriveBridge::Drv8835PhaseEnable) {
            assert(pwm.outputs[0].force == int(reverse));
            assert(pwm.outputs[1].force == -1 && pwm.compares[1] == magnitude);
        } else {
            assert(pwm.outputs[!reverse].force == 0);
            assert(pwm.outputs[reverse].force == -1 && pwm.compares[reverse] == magnitude);
        }
    };
    run(800);
    run(800);
    assert(pwm.inhibited && motor.state() == DriveMotorState::DeadTime);
    run(800);
    check(reversed, 50);
    run(800);
    check(reversed, 60);
    run(1);
    check(reversed, 50);
    run(-800);
    assert(pwm.inhibited && motor.applied() == 0);
    run(-800);
    assert(pwm.inhibited);
    run(-800);
    check(!reversed, 50);
    assert(motor.requestBrake() && tickMotor(motor, now));
    const int brakeLevel = bridge == DriveBridge::Drv8835InIn ? 1 : 0;
    assert(!pwm.inhibited && pwm.outputs[0].force == brakeLevel && pwm.outputs[1].force == brakeLevel);
    now += 10000;
    assert(tickMotor(motor, now) && pwm.inhibited); // brake was not refreshed
    now += 10000;
    run(20);
    run(20);
    run(20);
    check(reversed, 20);
    assert(tickMotor(motor, now) && pwm.inhibited); // no stale drive after missing refresh
    assert(motor.stop() && motor.end() && !pwm.timer && !pwm.gateClaimed);
    assert(!RobotResourceLeases::instance().accepts(firstLease));
    assert(motor.begin(c, outputs) && pins.last.generation != firstLease.generation);
    assert(tickMotor(motor, now) && pwm.inhibited && motor.applied() == 0);
    assert(motor.end() && pins.acquired == pins.released);
}

static void delayedInhibit() {
    Pins pins;
    auto c = motorConfig(DriveBridge::Drv8835PhaseEnable);
    c.deadTimeUs = 10000;
    DriveMcpwmIdf io(pins, binding(c.bridge));
    DriveMotor m;
    const DriveOutputs& serviceOutput = io;
    assert(m.begin(c, io));
    const uint32_t origin = UINT32_MAX - 24999;
    assert(m.setTarget(100) && tickMotor(m, origin));
    assert(m.setTarget(100) && tickMotor(m, origin + 10000) && !pwm.inhibited);
    // The next sample is 10ms later, but only 7ms have elapsed since the
    // previous task finished disabling its outputs. No early reverse drive.
    assert(m.setTarget(-100) && tickMotor(m, origin + 20000, 3000) && pwm.inhibited);
    assert(m.setTarget(-100) && tickMotor(m, origin + 30000) && pwm.inhibited);
    assert(m.state() == DriveMotorState::DeadTime && !m.applied());
    assert(m.setTarget(-100) && tickMotor(m, origin + 40000, 3000) && m.applied() == -50);
    assert(m.setTarget(-100) && tickMotor(m, origin + 50000) && m.applied() == -57);
    assert(serviceOutput.current());
    pwm.failCompare = true;
    assert(m.setTarget(-100) && !tickMotor(m, origin + 60000));
    assert(m.stop() && pwm.inhibited && m.state() == DriveMotorState::Fault);
    assert(m.end() && m.begin(c, io) && serviceOutput.current() && pwm.inhibited);
    assert(m.end());
}

static void motorLimits() {
    const auto bridge = DriveBridge::Drv8835PhaseEnable;
    Pins pins;
    DriveMcpwmIdf io(pins, binding(bridge));
    DriveMotor m;
    auto c = motorConfig(bridge);
    c.maxPermille = c.startPermille = 1000;
    c.slewPermillePerSec = 50;
    assert(m.begin(c, io) && m.setTarget(1000) && tickMotor(m, 0));
    assert(m.setTarget(1000) && tickMotor(m, 15000));
    assert(m.applied() == 1000 && pwm.outputs[1].force == 1);
    assert(m.setTarget(500) && tickMotor(m, 25000) && m.applied() == 1000);
    assert(m.setTarget(500) && tickMotor(m, 35000) && m.applied() == 999);
    assert(m.setTarget(0) && pwm.inhibited && !m.applied());
    assert(m.setTarget(-1000) && tickMotor(m, 45000) && pwm.inhibited);
    assert(m.setTarget(-1000) && tickMotor(m, 55000) && pwm.inhibited);
    assert(m.setTarget(-1000) && tickMotor(m, 60000) && m.applied() == -1000);
    assert(m.end() && pins.acquired == pins.released);
}

static void motorFailures() {
    const auto bridge = DriveBridge::Drv8835InIn;
    auto c = motorConfig(bridge);
    Pins pins;
    DriveMcpwmIdf io(pins, binding(bridge));
    DriveMotor m;
    assert(!m.begin({}, io));
    c.deadTimeUs = 99;
    assert(!m.begin(c, io));
    c.deadTimeUs = 15000;
    pins.deny = true;
    assert(!m.begin(c, io) && !pwm.gateClaimed);
    pins.deny = false;
    pwm.failGate = true;
    assert(!m.begin(c, io) && !pwm.gateClaimed && !pwm.timer);
    pwm.failGate = false;
    pwm.failSecond = true;
    assert(!m.begin(c, io) && !pwm.timer && !pwm.gateClaimed && !pwm.generators && !pwm.comparators);
    assert(m.state() == DriveMotorState::Off && m.end());
    pwm.failSecond = false;
    auto invalid = binding(bridge);
    invalid.first = invalid.second;
    DriveMcpwmIdf same(pins, invalid);
    assert(!m.begin(c, same));
    invalid.first = 25;
    DriveMcpwmIdf forbidden(pins, invalid);
    assert(!m.begin(c, forbidden));
    invalid.first = 6;
    invalid.frequencyHz = 12345;
    DriveMcpwmIdf rounding(pins, invalid);
    assert(!m.begin(c, rounding));
    invalid.frequencyHz = 10000;
    DriveMcpwmIdf changed(pins, invalid);
    assert(m.begin(c, changed) && pwm.period == 2000 && pwm.outputs[0].pin == 6 && m.end());
    for (int attempt = 0; attempt < 6; ++attempt) {
        assert(m.begin(c, io) && m.setTarget(200) && tickMotor(m, 0));
        pwm.failEnable = attempt == 0;
        pwm.failCompare = attempt == 1;
        assert(m.setTarget(200));
        const bool ok = tickMotor(m, 15000);
        if (attempt < 2) {
            assert(!ok && pwm.inhibited);
        } else {
            assert(ok && !pwm.inhibited);
            if (attempt == 2) assert(!m.setTarget(-901));
            if (attempt == 3) assert(m.setTarget(200) && !tickMotor(m, 35001));
            if (attempt == 4) {
                pins.revoked = true;
                assert(!tickMotor(m, 25000) && pwm.inhibited);
                pins.revoked = false;
            }
            if (attempt == 5) {
                pwm.failGate = true;
                assert(!m.stop() && pwm.outputs[0].force == 0 && pwm.outputs[1].force == 0);
                pwm.failGate = false;
            }
        }
        assert(m.state() == DriveMotorState::Fault && !m.setTarget(10));
        pwm.failEnable = false;
        assert(m.end() && pwm.inhibited);
    }
    assert(pins.acquired == pins.released);
    assert(m.begin(c, io));
    pwm.failRelease = true;
    assert(!m.end() && pins.quarantined && io.quarantined());
    assert(m.state() == DriveMotorState::Quarantined && !m.begin(c, io));
    assert(RobotResourceLeases::instance().state(4) == RobotResourceLeases::State::Quarantined);
}
#endif

#if FASTBEE_ENABLE_PCNT
static DrivePcntConfig counterConfig(DriveCountMode mode) {
    DrivePcntConfig c;
    c.mode = mode;
    c.pinA = 4;
    c.pinB = DrivePcnt::quadrature(mode) ? 5 : 0xff;
    c.glitchNs = 100;
    c.pulsesPerRev = 10;
    c.gearRatio = 2;
    c.maxCountsPerSec = 100000;
    c.maxIntervalUs = 20000;
    return c;
}

static void counterSequence(DriveCountMode mode, int multiplier, bool reversed) {
    Pins pins;
    DrivePcntIdf io(pins, 71, 0);
    DrivePcnt count;
    auto c = counterConfig(mode);
    c.reversed = reversed;
    const bool quad = DrivePcnt::quadrature(mode);
    const uint32_t start = UINT32_MAX - 4999;
    assert(count.begin(c, io, start) && counter.glitch == 100);
    assert(counter.channelCount == (mode == DriveCountMode::QuadratureX4 ? 2 : 1));
    assert(counter.channels[0].pins.level_gpio_num == (quad ? 5 : -1));
    DrivePcntIdf duplicate(pins, 72, 0);
    DrivePcntIdf samePins(pins, 73, 1);
    DrivePcnt other;
    assert(!other.begin(c, duplicate, start) && !other.begin(c, samePins, start) && counter.started);
    DriveSample s;
    counter.edge(4, true, true, 99);
    assert(count.sample(5000, s) && s.delta == 0 && s.rpm == 0 && s.elapsedUs == 10000);
    counter.edge(5, true, false);
    counter.edge(4, true, true);
    counter.edge(5, false, true);
    counter.edge(4, false, false);
    const int sign = reversed ? -1 : 1;
    assert(count.sample(15000, s) && s.valid && s.directionKnown == quad);
    assert(s.delta == multiplier * sign && s.count == s.delta && s.rpm == sign * 300 && s.stampUs == 15000);
    if (quad) {
        counter.edge(4, true, false);
        counter.edge(5, true, true);
        counter.edge(4, false, true);
        counter.edge(5, false, false);
        assert(count.sample(25000, s) && s.delta == -sign * multiplier && s.count == 0 && s.rpm == -sign * 300);
    }
    assert(count.end() && pins.acquired == pins.released && !counter.opened);
}

static void counterFailures() {
    Pins pins;
    DrivePcntIdf io(pins, 74, 0);
    DrivePcnt count;
    DriveSample s;
    auto c = counterConfig(DriveCountMode::QuadratureX4);
    assert(!count.begin({}, io, 0));
    for (uint32_t bad : {1u, 12788u, UINT32_MAX}) {
        c.glitchNs = bad;
        assert(!count.begin(c, io, 0));
    }
    c.glitchNs = 0;
    c.gearRatio = NAN;
    assert(!count.begin(c, io, 0));
    c.gearRatio = 2;
    c.glitchNs = 10000;
    c.maxCountsPerSec = 200000;
    assert(!count.begin(c, io, 0));
    c.glitchNs = 0;
    c.maxCountsPerSec = 100000;
    c.pinB = c.pinA;
    assert(!count.begin(c, io, 0));
    c.pinB = 6;
    counter.failSecond = true;
    assert(!count.begin(c, io, 0) && !counter.channelCount && !counter.opened);
    assert(!count.faulted() && count.end());
    counter.failSecond = false;
    for (int repeat = 0; repeat < 100; ++repeat) {
        assert(count.begin(c, io, 0));
        const auto lease = pins.last;
        assert(count.sample(10000, s) && s.count == 0 && count.end());
        assert(!RobotResourceLeases::instance().accepts(lease));
    }
    for (int attempt = 0; attempt < 5; ++attempt) {
        assert(count.begin(c, io, 0) && counter.channels[1].pins.edge_gpio_num == 6);
        counter.failRead = attempt == 0;
        pins.revoked = attempt == 1;
        if (attempt == 2) counter.count = 1001;
        assert(!count.sample(attempt == 3 ? 0 : attempt == 4 ? 20001 : 10000, s));
        counter.failRead = pins.revoked = false;
        assert(count.faulted() && !count.sample(15000, s) && !s.valid && std::isnan(s.rpm));
        assert(count.end());
    }
    c.maxCountsPerSec = 2000000;
    c.maxIntervalUs = 1000000000;
    assert(count.begin(c, io, 0));
    counter.count = 2000000000;
    assert(count.sample(1000000000, s) && s.count == 2000000000);
    counter.count = -1294967296; // 3,000,000,000 modulo 2^32
    assert(count.sample(2000000000, s) && s.count == 3000000000LL && s.delta == 1000000000);
    counter.count = 500000000;
    assert(count.sample(3000000000u, s) && s.count == 4794967296LL && s.delta == 1794967296);
    counter.count = -1294967296;
    assert(count.sample(4000000000u, s) && s.count == 3000000000LL && s.delta == -1794967296);
    counter.count = 2000000000;
    assert(count.sample(705032704, s) && s.delta == -1000000000);
    assert(count.end() && pins.acquired == pins.released);
    assert(count.begin(c, io, 0));
    counter.failDelete = true;
    assert(!count.end() && count.faulted() && io.quarantined() && pins.quarantined);
    DrivePcntIdf blocked(pins, 75, 0);
    DrivePcnt other;
    assert(!other.begin(c, blocked, 0) &&
        RobotResourceLeases::instance().state(0) == RobotResourceLeases::State::Quarantined);
}
#endif

// Run in a new process. A quarantined slot cannot be reset by a later test.
static void failedStartupCleanup() {
#if FASTBEE_ENABLE_DC_MOTOR
    {
        Pins pins;
        const auto bridge = DriveBridge::Drv8835PhaseEnable;
        const auto config = motorConfig(bridge);
        DriveMcpwmIdf io(pins, binding(bridge));
        DriveMotor motor;
        pwm.failSecond = pwm.failRelease = true;
        assert(!motor.begin(config, io) && io.quarantined() && pins.quarantined);
        assert(pwm.inhibited && pwm.gateClaimed && !pwm.started && !pwm.arms);
        assert(motor.state() == DriveMotorState::Quarantined && !motor.end());
        assert(!motor.begin(config, io) && !motor.setTarget(10));
        assert(RobotResourceLeases::instance().state(4) == RobotResourceLeases::State::Quarantined);
    }
#endif
#if FASTBEE_ENABLE_PCNT
    {
        Pins pins;
        const auto config = counterConfig(DriveCountMode::QuadratureX4);
        DrivePcntIdf io(pins, 74, 0);
        DrivePcnt count;
        DriveSample sample;
        counter.failSecond = counter.failDelete = true;
        assert(!count.begin(config, io, 0) && io.quarantined() && pins.quarantined);
        assert(!counter.started && !counter.channelCount && counter.opened);
        assert(count.faulted() && !count.end() && !count.begin(config, io, 0));
        assert(!count.sample(10000, sample) && !sample.valid && std::isnan(sample.rpm));
        assert(RobotResourceLeases::instance().state(0) == RobotResourceLeases::State::Quarantined);
    }
#endif
}

int main(int argc, char** argv) {
    if (argc > 1) {
        assert(argc == 2 && !std::strcmp(argv[1], "failed-startup-cleanup"));
        failedStartupCleanup();
        return 0;
    }
#if FASTBEE_ENABLE_DC_MOTOR && FASTBEE_ENABLE_PCNT
    {
        Pins pins;
        const auto bridge = DriveBridge::Drv8835PhaseEnable;
        DriveMcpwmIdf pwmIo(pins, binding(bridge));
        DrivePcntIdf pcntIo(pins, 99, 0);
        DriveMotor motor;
        DrivePcnt count;
        auto c = counterConfig(DriveCountMode::SingleX1);
        assert(motor.begin(motorConfig(bridge), pwmIo));
        c.pinA = 7;
        assert(!count.begin(c, pcntIo, 0) && pwm.started);
        c.pinA = 4;
        assert(count.begin(c, pcntIo, 0) && counter.started && pwm.started);
        assert(motor.end() && counter.started && count.end());
    }
#endif
#if FASTBEE_ENABLE_DC_MOTOR
    for (bool reversed : {false, true}) {
        driveSequence(DriveBridge::Drv8835PhaseEnable, reversed);
        driveSequence(DriveBridge::Drv8835InIn, reversed);
    }
    delayedInhibit();
    motorLimits();
    motorFailures();
#endif
#if FASTBEE_ENABLE_PCNT
    for (bool reversed : {false, true}) {
        counterSequence(DriveCountMode::SingleX1, 1, reversed);
        counterSequence(DriveCountMode::SingleX2, 2, reversed);
        counterSequence(DriveCountMode::QuadratureX2, 2, reversed);
        counterSequence(DriveCountMode::QuadratureX4, 4, reversed);
    }
    counterFailures();
#endif
}
