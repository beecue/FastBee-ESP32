#pragma once
#include <Arduino.h>
#include "core/NativeOutputControl.h"
#include "robot/MotionPwm.h"
#include "systems/GpioConfig.h"
#include <cassert>
#include <cstring>

#if FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS
#include "core/PeripheralConfig.h"
#else
enum class PeripheralType { ADC, GPIO_ANALOG_INPUT, GPIO_PWM_OUTPUT, GPIO_DIGITAL_INPUT,
                            GPIO_DIGITAL_INPUT_PULLUP, GPIO_DIGITAL_INPUT_PULLDOWN };
enum class AnalogInputQuality { VALID, READ_FAILED };
enum class PeripheralStatus { PERIPHERAL_ENABLED, PERIPHERAL_INITIALIZED, PERIPHERAL_ERROR, PERIPHERAL_DISABLED, PERIPHERAL_RUNNING };
#endif
struct AnalogReadSample {
    bool sampled = false;
    uint16_t raw = 0;
    uint64_t sampledAtMs = 0;
    AnalogInputQuality quality = AnalogInputQuality::READ_FAILED;
};
#if !(FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS)
struct PeripheralConfig {
    PeripheralType type;
    bool enabled = true;
    uint8_t pinCount = 1;
    uint8_t pins[1]{};
    struct {
        struct { uint8_t resolution = 12; } adc;
        struct {
            bool aoMode = false;
            uint8_t pwmResolution = 10, pwmChannel = 1;
            uint32_t pwmFrequency = 2000;
            bool invertLogic = false, passive = false;
            GPIOState initialState = GPIOState::STATE_LOW;
        } gpio;
    } params{};
    String id;
    bool isExpanderChannel() const { return false; }
    uint8_t configuredPinCount() const { return pinCount; }
    uint8_t configuredPinAt(uint8_t i) const { return pins[i]; }
};
#endif
struct PeripheralManager {
    static PeripheralManager& getInstance() { static PeripheralManager manager; return manager; }
    bool getMutex() const { return ready; }
    bool configurationImportPending() const { return pending; }
    uint64_t getConfigurationReviewVersion() const { return version; }
#if FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS
    PeripheralRuntimeState state;
    using OutputState = PeripheralRuntimeState;
    PeripheralConfig gates[2]{};
    uint8_t claimed = 255, adcPin = 255;
    bool controlOutputPinIsClaimed(uint8_t pin) const { return claimed == pin; }
    bool managedPinAvailableForAdc(uint8_t pin) const { return claimed != pin; }
    bool checkPinConflict(uint8_t pin, const String& except = "") const {
        for (const auto& gate : gates)
            if (gate.enabled && gate.pins[0] == pin && gate.id != except) return true;
        return claimed == pin;
    }
    // This fixture contains no ordinary actuators. Jog must never issue
    // a horn/servo operation or inspect their leases.
    GPIOState readPin(const String&) const { assert(false); return GPIOState::STATE_UNDEFINED; }
    bool getOrdinaryControlSnapshot(const String&, FastBee::OrdinaryControlResult&) { assert(false); return false; }
    bool writeServoAngle(const String&, int, const FastBee::OrdinaryControlContext*,
                         FastBee::OrdinaryControlResult*) { assert(false); return false; }
    bool submitOrdinaryDigital(const String&, FastBee::DigitalOutputCommand, uint32_t,
                               const FastBee::OrdinaryControlContext&, FastBee::OrdinaryControlResult&) {
        assert(false);
        return false;
    }
#else
    struct OutputState {
        PeripheralStatus status = PeripheralStatus::PERIPHERAL_ENABLED;
        bool memorySuspended = false, memoryCleanupPending = false;
        FastBee::OrdinaryControl::Lease ordinaryControl;
        struct { struct { GPIOState currentState = GPIOState::STATE_UNDEFINED; } gpio; } state;
    } state;
#endif
    OutputState adcState{};
    OutputState* getRuntimeState(const String& id) {
        return id == "adc1" ? &adcState : id == "pwm1" ? &state : nullptr;
    }
#if FASTBEE_ENABLE_PID_CONTROL
#if FASTBEE_TEST_MOTION_STARTUP && !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    struct Tickers {
        bool active = false;
        unsigned count(const String&) const { return active; }
    } actionTickers;
    bool pinCollision = false;
    bool checkPinConflict(uint8_t, const String&) const { return pinCollision; }
    bool controlOutputIsClaimed(const String&) const { return false; }
    struct Reservation {
        uint8_t pin = 255, channel = 1;
        uint32_t requestedFrequency = 2000;
        uint8_t requestedResolution = 10;
        char id[8] = "pwm1";
        bool commandScript = false, cleanupFailed = false;
    } _ledcResourceLeases[1];
    bool retainedAttach = false, failAttach = false, failDetach = false, writable = true;
    bool tagCurrent = true;
    unsigned detachChecks = 0;
    void (*duringCheck)() = nullptr;
    bool managedLedcWritable(const String& id, uint8_t pin, uint8_t channel, bool script = false) const {
        const auto& lease = _ledcResourceLeases[0];
        assert(id == lease.id && pin == lease.pin && channel == lease.channel && !script);
        if (duringCheck) duringCheck();
        return writable;
    }
    unsigned initialWrites = 0, detachAttempts = 0;
    uint32_t idleDuty = 0;
    void (*onAttach)() = nullptr;
    void (*beforeDetach)() = nullptr;
    bool attachManagedLedc(const String& id, uint8_t pin, uint32_t frequency, uint8_t resolution, uint8_t channel) {
        auto& lease = _ledcResourceLeases[0];
        assert(id == lease.id && lease.pin == 255 && frequency == lease.requestedFrequency &&
               resolution == lease.requestedResolution && channel == lease.channel);
        if (failAttach) return false;
        lease.pin = pin;
        ++attached;
        if (onAttach) onAttach();
        if (retainedAttach) { lease.cleanupFailed = true; return false; }
        return true;
    }
    bool ledcWrite(uint8_t pin, uint32_t value) {
        assert(_ledcResourceLeases[0].pin == pin);
        ++initialWrites;
        idleDuty = value;
        if (duringInit) duringInit();
        return !failInit;
    }
    bool detachManagedLedc(const String& id, uint8_t pin) {
        auto& lease = _ledcResourceLeases[0];
        assert(id == lease.id && lease.pin == pin && FastBee::Robot::MotionPwm::claimed(id.c_str()));
        ++detachChecks;
        if (beforeDetach) beforeDetach();
        if (!tagCurrent) { lease.cleanupFailed = true; return false; }
        ++detachAttempts;
        if (failDetach) { lease.cleanupFailed = true; return false; }
        lease.pin = 255;
        ++detached;
        return true;
    }
#ifndef INPUT
    static constexpr int INPUT = 1;
#endif
    void pinMode(uint8_t pin, int mode) {
        assert(mode == INPUT && pin == pwm.pins[0] && _ledcResourceLeases[0].pin == 255);
    }
#ifndef LOG_ERRORF
    void LOG_ERRORF(const char*, ...) {}
#endif
#include "robot_pid_pm.inc"
#else
    bool admitInit(const String& id) const { return FastBee::Robot::MotionPwm::initializing(id.c_str()); }
    bool admitSetup(const PeripheralConfig& cfg) const { return admitInit(cfg.id); }
#endif
    unsigned initializations = 0, attached = 0, detached = 0;
    void (*beforeSetup)() = nullptr;
    bool failInit = false;
    void (*duringInit)() = nullptr;
    void (*beforeCommit)() = nullptr;
    bool initHardware(const String& id) {
        using FastBee::Robot::MotionPwm;
        if (!admitInit(id)) return false;
        assert(&id == &pwm.id);
        const String copy(id);
        assert(!admitInit(copy));
        FastBee::OrdinaryControlContext request;
        assert(!MotionPwm::allows(id.c_str(), request) && !MotionPwm::allowsCommit(id.c_str(), {}));
        ++initializations;
        assert(initializations == 1 && state.status == PeripheralStatus::PERIPHERAL_ENABLED);
#if FASTBEE_TEST_MOTION_STARTUP && !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (!admitPin(id, pwm.pins[0])) return false;
#endif
        if (beforeSetup) beforeSetup();
        if (!admitSetup(pwm)) {
            state.status = PeripheralStatus::PERIPHERAL_ERROR;
            return false;
        }
#if FASTBEE_TEST_MOTION_STARTUP && !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        const bool ok = setupSignal(pwm);
#else
        ++attached;
        const bool ok = MotionPwm::attached(id.c_str()) && !failInit;
#endif
        state.status = ok ? PeripheralStatus::PERIPHERAL_INITIALIZED : PeripheralStatus::PERIPHERAL_ERROR;
        return ok;
    }
    bool deinitHardware(const String& id) {
#if FASTBEE_TEST_MOTION_STARTUP && !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (!admitDeinit(id)) return false;
        const bool ok = teardownSignal(pwm);
        state.status = ok ? PeripheralStatus::PERIPHERAL_DISABLED : PeripheralStatus::PERIPHERAL_ERROR;
        return ok;
#else
        if (!FastBee::Robot::MotionPwm::retiring(id.c_str())) return false;
        ++detached;
        return true;
#endif
    }
#endif
    unsigned operations = 0;
    bool beginOrdinaryControl(FastBee::OrdinaryControl::Source source, uint64_t actor, uint32_t hold,
                              bool overrideConfirmed, uint64_t reviewed, const String& target, uint32_t config,
                              const FastBee::UartEventOrigin&, FastBee::OrdinaryControlContext& context) {
        assert(source == FastBee::OrdinaryControl::Source::Rule && actor == 77 && config);
        assert(!hold && !overrideConfirmed && !reviewed && !target.length());
        context.configEpoch = config;
        context.request.actor = {source, actor};
        context.request.operation = ++operations;
        return true;
    }
    const PeripheralConfig* getPeripheral(const String& id) const {
#if FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS
        for (const auto& gate : gates) if (id == gate.id) return &gate;
#endif
        if (id == "adc1") return &adc;
        if (id == "pwm1") return &pwm;
        if (id == "release") return &releaseInput;
        if (id == "cutoff") return &cutoffInput;
        return nullptr;
    }
    GPIOState readPinByCStr(const char* id) {
        if (!std::strcmp(id, "release")) return releaseLevel;
        if (!std::strcmp(id, "cutoff")) return cutoffLevel;
        return GPIOState::STATE_UNDEFINED;
    }
    bool readAnalogSampleByCStr(const char* id, AnalogReadSample& sample) {
        assert(!std::strcmp(id, "adc1"));
        ++reads;
        if (!reuse) lastMs = millis() - sampleAge;
        sample = {true, 100, lastMs, valid ? AnalogInputQuality::VALID : AnalogInputQuality::READ_FAILED};
        return true;
    }
    bool submitOrdinaryScalar(const String& id, FastBee::ScalarOutputCommand command, uint32_t value,
                              const FastBee::OrdinaryControlContext& ctx, FastBee::OrdinaryControlResult& result) {
        assert(id == "pwm1" && command == FastBee::ScalarOutputCommand::Pwm && value <= 1023);
#if FASTBEE_ENABLE_PID_CONTROL
        assert(initializations == 1 && state.status == PeripheralStatus::PERIPHERAL_INITIALIZED);
        assert(FastBee::Robot::MotionPwm::claimed(id.c_str()));
        assert(FastBee::Robot::MotionPwm::allows(id.c_str(), ctx));
        const auto copy = ctx;
        assert(!FastBee::Robot::MotionPwm::allows(id.c_str(), copy));
        FastBee::OrdinaryControl::Permit permit{ctx.request.actor, ctx.request.operation, 1};
        if (beforeCommit) {
            beforeCommit();
            assert(!FastBee::Robot::MotionPwm::allowsCommit(id.c_str(), permit));
            return false;
        }
        assert(FastBee::Robot::MotionPwm::allowsCommit(id.c_str(), permit));
        ++permit.operation;
        assert(!FastBee::Robot::MotionPwm::allowsCommit(id.c_str(), permit));
#endif
        ++attempts;
        duty = value;
        result.operation = ctx.request.operation;
        result.accepted = allowOutput;
        return allowOutput;
    }
    void finishOrdinaryControl(const FastBee::OrdinaryControlContext&, bool cancelled) {
        ++finished;
        if (cancelled) ++failed;
    }
#if FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS
    PeripheralConfig adc{}, pwm{}, releaseInput{}, cutoffInput{};
#else
    PeripheralConfig adc{PeripheralType::ADC, true, 1, {4}};
    PeripheralConfig pwm{PeripheralType::GPIO_PWM_OUTPUT, true, 1, {5}};
    PeripheralConfig releaseInput{PeripheralType::GPIO_DIGITAL_INPUT, true, 1, {6}};
    PeripheralConfig cutoffInput{PeripheralType::GPIO_DIGITAL_INPUT_PULLUP, true, 1, {7}};
#endif
    GPIOState releaseLevel = GPIOState::STATE_LOW, cutoffLevel = GPIOState::STATE_LOW;
    bool ready = true, pending = false, valid = true, allowOutput = true, reuse = false;
    uint32_t lastMs = 0;
    uint64_t version = 22;
    unsigned reads = 0, attempts = 0, duty = 0, finished = 0, failed = 0, sampleAge = 0;
};
