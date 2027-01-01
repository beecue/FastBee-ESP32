#include "robot/RobotAxisRuntime.h"

#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxes.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/RobotSensors.h"
#endif
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAux.h"
#include "robot/RobotMotion.h"
#endif
#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#include "core/RuntimeFeatureManager.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "core/RuleOutputIdentity.h"
#include "robot/MotionAdmission.h"
#include "robot/MotionStartup.h"
#include "robot/MotionPower.h"
#include "robot/MotionPwm.h"
#endif
#include "core/WorkerPoolBudget.h"
#include "systems/ConfigTransaction.h"
#include "utils/PsramJsonDocument.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>

namespace FastBee::Robot {
namespace {
using Kind = RobotAxisKind;
using Board = RobotAxisBoard;
using Authority = RobotAxisAuthority;
using Lock = std::unique_lock<std::mutex>;
using Transaction = std::unique_lock<std::recursive_mutex>;
constexpr uint32_t Internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t SlowBudget = 4096;
#if FASTBEE_ENABLE_DC_MOTOR
constexpr uint32_t MotorBudget = 16384;
constexpr uint32_t Stack = 4096;
#endif
constexpr uint32_t MotorPeriod = 10000;

struct Session;
struct Service {
    std::mutex mutex;
    Session* session = nullptr;
    std::atomic<Authority*> owner{nullptr};
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // The auxiliary authority and the chassis cutoff are separate objects.
    // Both remain alive even if a racing worker has already retired.
    std::atomic<MotionJogReview*> jogPower{nullptr};
#endif
    std::atomic<bool> closing{false};
    std::atomic<bool> worker{false};
    std::atomic<uint32_t> emergency{0};
    bool quarantine = false;
    uint8_t cleanupAttempts = 0;
    uint64_t usedApproval = 0;
    const char* reason = "AXIS_BOARD_REQUIRED";
} service;

uint64_t clockUs() { return uint64_t(esp_timer_get_time()); }

bool approved(const Board& b, const RobotAxisSafety& s, uint64_t now) {
    return s.hardwareVerified && s.humanAuthorized && s.interlocksOk && !s.emergencyLatched &&
           s.approval == b.approval && s.stampUs && s.stampUs <= now && now - s.stampUs < b.maxSafetyAgeUs;
}

bool exclusive(const Board& board, const Authority& authority) {
#if FASTBEE_ENABLE_CHASSIS
    if (robotMotionBusy()) return false;
    if (!robotAuxBusy()) return true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // Commissioning can own exactly its reviewed speed axis. A rule, a
    // copied descriptor or another adapter must never borrow this lease.
    return board.kind == Kind::Speed && !board.ruleEpoch &&
           board.permit.actor.source == OrdinaryControl::Source::Http &&
           robotAuxOwnsAxis(board, authority);
#else
    (void)board;
    (void)authority;
    return false;
#endif
#else
    (void)board;
    (void)authority;
    return true;
#endif
}

bool available() {
    return !service.closing.load() && !service.emergency.load() &&
           RuntimeFeatureManager::instance().shouldEnable("robot");
}

bool configCurrent(const Board& b) {
    auto& pm = PeripheralManager::getInstance();
    return !pm.configurationImportPending() && b.peripheralVersion == pm.getConfigurationReviewVersion();
}

bool memoryReady(uint32_t request) {
    const auto free = heap_caps_get_free_size(Internal);
    const auto largest = heap_caps_get_largest_free_block(Internal);
#if FASTBEE_USE_PSRAM
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < 262144) return false;
#endif
    if (!request) return free >= WorkerPoolBudget::POST_WORKER_FREE &&
                         largest >= WorkerPoolBudget::POST_WORKER_LARGEST;
    return WorkerPoolBudget::canAdd(free, largest, request, true, 0, 1, false);
}

JsonObjectConst lookup(JsonObjectConst doc, const char* key, const char* id) {
    for (JsonObjectConst item : doc[key].as<JsonArrayConst>())
        if (item["id"] == id) return item;
    return {};
}

#if FASTBEE_ENABLE_DC_MOTOR
bool motorMatches(const Board& b, JsonObjectConst doc, const char* id) {
    const auto row = lookup(doc, "motors", id);
    const auto& c = b.motor;
    return !row.isNull() && b.outputs && DriveMotor::valid(c) && c.maxIntervalUs >= MotorPeriod &&
           row["slot"] == b.motorSlot && row["reversed"] == c.reversed &&
           row["bridge"] == (c.bridge == DriveBridge::Drv8835PhaseEnable ? "phaseEnable" : "inIn") &&
           row["startPermille"] == c.startPermille && row["maxPermille"] == c.maxPermille &&
           row["deadTimeUs"] == c.deadTimeUs && row["slewPermillePerSec"] == c.slewPermillePerSec;
}
#endif

#if FASTBEE_ENABLE_PCNT
bool counterMatches(const Board& b, JsonObjectConst doc, const char* id) {
    const auto row = lookup(doc, "encoders", id);
    const auto& c = b.counter;
    const auto mode = DrivePcnt::quadrature(c.mode) ?
        (DrivePcnt::multiplier(c.mode) == 4 ? "quad4" : "quad2") :
        (DrivePcnt::multiplier(c.mode) == 1 ? "single1" : "single2");
    return !row.isNull() && b.counterBackend && DrivePcnt::valid(c) && row["mode"] == mode &&
           row["slot"] == b.counterSlot && row["reversed"] == c.reversed &&
           row["glitchNs"] == c.glitchNs && row["pulsesPerRev"] == c.pulsesPerRev &&
           row["gearRatio"].as<float>() == c.gearRatio && row["maxCountsPerSec"] == c.maxCountsPerSec;
}
#endif

#if FASTBEE_ENABLE_PID_CONTROL
bool pwmBindingMatches(const Board& b, const PeripheralConfig& p) {
    if (!p.enabled || p.type != PeripheralType::GPIO_PWM_OUTPUT || p.pinCount != 1 ||
        !MotionPwm::protectedPin(b.calibratedPwmPin) || b.calibratedPwmPin != p.pins[0] ||
        (b.pwmIdleLevel != 0 && b.pwmIdleLevel != 1)) return false;
    const auto& gpio = p.params.gpio;
    return !p.isExpanderChannel() && !gpio.passive && !gpio.aoMode &&
           gpio.pwmResolution && gpio.pwmResolution <= 14 &&
           gpio.initialState == (b.pwmIdleLevel ? GPIOState::STATE_HIGH : GPIOState::STATE_LOW);
}

bool usesPresets(const Board& b) {
    for (const auto& p : b.rulePresets)
        if (p.source != MotionRuleSource::Disabled) return true;
    return false;
}

bool pidMatches(const Board& b, JsonObjectConst doc, const MotionPidConfig& c, bool speed) {
    const auto p = lookup(doc, "pids", b.id);
    return !p.isNull() && b.source[0] && !b.source[31] && b.output[0] && !b.output[31] &&
           MotionPid::valid(c) && c.unit == (speed ? MotionRpmUnit : AxisAdcCounts) &&
           p["unit"] == (speed ? "rpm" : "adc") && p["source"] == b.source && p["output"] == b.output &&
           p["periodMs"].as<uint32_t>() * 1000 == c.periodUs && p["maxAgeMs"].as<uint32_t>() * 1000 == c.maxAgeUs &&
           p["kp"].as<float>() == c.kp && p["ki"].as<float>() == c.ki && p["kd"].as<float>() == c.kd &&
           p["minimum"].as<float>() == c.minimum && p["maximum"].as<float>() == c.maximum &&
           p["integralLimit"].as<float>() == c.integralLimit;
}
#endif

const char* review(const Board& b) {
    if (!b.id[0] || b.id[31] || b.capacityProfile != FASTBEE_ROBOT_PROFILE || !b.approval ||
        !b.revision || !b.peripheralVersion || !b.leaseTimeoutUs || b.leaseTimeoutUs > INT32_MAX ||
        !b.maxSafetyAgeUs || b.maxSafetyAgeUs > 1000000) return "AXIS_BOARD_INVALID";
    if (b.kind != Kind::Counter &&
        (!b.permit.actor.identity || !OrdinaryControl::validSource(b.permit.actor.source) ||
         !b.permit.generation || !b.permit.operation || !b.outputDeadlineUs || !b.stoppingTimeUs ||
         b.outputDeadlineUs > b.commandTimeoutUs || b.commandTimeoutUs > b.leaseTimeoutUs))
        return "AXIS_PERMIT_REQUIRED";
#if FASTBEE_ENABLE_PID_CONTROL
    const bool rulePid = (b.kind == Kind::AdcPid || b.kind == Kind::Speed) &&
        b.permit.actor.source == OrdinaryControl::Source::Rule;
    if (rulePid ? (!b.ruleRevision || !RuleOutputIdentity::matches(b.ruleEpoch)) :
                  (b.ruleRevision || b.ruleEpoch)) return "AXIS_RULE_REQUIRED";
    for (const auto& p : b.rulePresets) {
        if (p.source == MotionRuleSource::Disabled) continue;
        if (!rulePid || (p.source != MotionRuleSource::Interval && p.source != MotionRuleSource::Button) ||
            !std::isfinite(p.target) || p.unit != (b.kind == Kind::Speed ? MotionRpmUnit : AxisAdcCounts))
            return "AXIS_RULE_PRESET_INVALID";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (b.kind == Kind::Speed && std::abs(p.target) > b.speed.layout.wheel[0].maxRpm)
            return "AXIS_RULE_PRESET_INVALID";
#endif
    }
#endif
    auto file = makeJsonDocument();
    if (const char* error = robotAxesConfig(file.to<JsonObject>())) return error;
    const auto doc = file.as<JsonObjectConst>();
    if (file.overflowed() || doc["revision"] != b.revision || doc["version"] != 1) return "AXIS_REVISION_CHANGED";
    switch (b.kind) {
#if FASTBEE_ENABLE_PCNT
        case Kind::Counter:
            if (b.countPeriodUs >= 10000 && b.countPeriodUs <= b.counter.maxIntervalUs &&
                counterMatches(b, doc, b.id)) return nullptr;
            break;
#endif
#if FASTBEE_ENABLE_DC_MOTOR
        case Kind::Duty:
            if (motorMatches(b, doc, b.id)) return nullptr;
            break;
#endif
#if FASTBEE_ENABLE_PID_CONTROL
        case Kind::AdcPid:
            if (pidMatches(b, doc, b.adcPid, false) && b.adcPid.periodUs >= 100000 &&
                b.adcPid.periodUs < b.commandTimeoutUs && b.adcPid.minimum >= 0 &&
                b.adcPid.maximum <= 1000) return nullptr;
            break;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        case Kind::Speed: {
            const auto& c = b.speed;
            const auto& wheel = c.layout.wheel[0];
            if (!c.closedLoop || !MotionControl::valid(c) || c.layout.count != 1 ||
                c.commandTimeoutUs != b.commandTimeoutUs || c.leaseTimeoutUs != b.leaseTimeoutUs ||
                c.maxPermille > b.motor.maxPermille || b.counter.maxIntervalUs < MotionPeriodUs ||
                !pidMatches(b, doc, c.pid[0], true) || !motorMatches(b, doc, b.output) ||
                !counterMatches(b, doc, b.source) || !DrivePcnt::quadrature(b.counter.mode) ||
                uint64_t(b.counter.pulsesPerRev) * DrivePcnt::multiplier(b.counter.mode) != wheel.countsPerRev)
                break;
#if FASTBEE_ENABLE_CHASSIS
            if (c.layout.differential) break;
#endif
            return nullptr;
        }
#endif
        default: return "AXIS_NOT_COMPILED";
    }
    return "AXIS_BINDING_MISMATCH";
}

struct Session
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    final : MotionSink
#endif
{
    const Board& board;
    Authority& authority;
    const Kind admittedKind;
    uint64_t started = 0, lastCycle = 0, lastSample = 0, issued = 0, sequence = 0;
    float target = 0;
    bool held = false;
#if FASTBEE_ENABLE_DC_MOTOR
    DriveMotor motor;
#endif
#if FASTBEE_ENABLE_PCNT
    DrivePcnt counter;
    DriveSample sample{};
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    MotionPower* cutoff = nullptr; // retained for safe cleanup even after withdrawal
    MotionPid pid;
    MotionPwm pwm;
    String pwmId;
    uint32_t pwmMax = 0, adcMax = 0, lastAdcMs = 0;
    uint16_t adc = 0;
    uint64_t lastOperation = 0;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    MotionControl control;
    bool loopAcquired = false;
#if FASTBEE_ENABLE_CHASSIS
    MotionJogReview* jog = nullptr;
    uint64_t pulseEnd = 0;
#endif
#endif

    Session(const Board& b, Authority& a) : board(b), authority(a), admittedKind(b.kind) {}

    bool inTime(uint64_t now) const {
        return now >= started && now - started < board.leaseTimeoutUs &&
               (!sequence || (now >= issued && now - issued < board.commandTimeoutUs));
    }

    bool current(uint64_t now, [[maybe_unused]] bool writing = false) const {
        if (board.kind != admittedKind) return false;
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if ((writing || sequence) && admittedKind != Kind::Counter && !robotBatteryMotionAllowed()) return false;
#endif
#if FASTBEE_ENABLE_PID_CONTROL
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (jog) {
            uint64_t end;
            if (!jog->observe(board, authority, issued, end) ||
                (sequence && (now >= pulseEnd || end < pulseEnd || (writing && end != pulseEnd)))) return false;
        } else
#endif
        if (board.kind != Kind::Counter &&
            (!cutoff || reviewedAxisPower(board, authority) != cutoff || !cutoff->current())) return false;
        if (board.ruleEpoch && !RuleOutputIdentity::matches(board.ruleEpoch)) return false;
#endif
        return held && available() && inTime(now) && configCurrent(board) && authority.current(board);
    }

    // The local rule and direct board API share one latest target and one
    // sequence watermark. The caller holds the session and resource locks.
    const char* acceptTarget(uint64_t next, uint64_t stamp, float value, uint64_t now, bool stopped) {
        if (!next || next <= sequence || stamp < started || stamp < issued) return "AXIS_COMMAND_STALE";
        const auto reject = []() {
            revokeRobotAxes();
            return "AXIS_TARGET_REJECTED";
        };
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!robotBatteryMotionAllowed()) return reject();
#endif
        if (stamp > now || now - stamp >= board.commandTimeoutUs || !std::isfinite(value) ||
            (!sequence && !stopped)) return reject();
        bool accepted = false;
#if FASTBEE_ENABLE_DC_MOTOR
        if (board.kind == Kind::Duty)
            accepted = std::abs(value) <= board.motor.maxPermille && std::trunc(value) == value;
#endif
#if FASTBEE_ENABLE_PID_CONTROL
        if (board.kind == Kind::AdcPid) accepted = value >= 0 && value <= adcMax;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (board.kind == Kind::Speed) {
            if (!loopAcquired) return "AXIS_FEEDBACK_REQUIRED";
#if FASTBEE_ENABLE_CHASSIS
            if (jog) {
                uint64_t end;
                if (std::abs(value) != jog->jogMilliRpm() / 1000.0f ||
                    (sequence && (stamp <= issued || value != target)) ||
                    !jog->observe(board, authority, stamp, end) || end <= now || end <= pulseEnd ||
                    end - stamp > board.outputDeadlineUs || end - stamp > board.commandTimeoutUs ||
                    end - started > board.leaseTimeoutUs) return reject();
                pulseEnd = end;
            }
#endif
            accepted = control.submit(board.permit, next, uint32_t(stamp), uint32_t(now), &value, 1);
        }
#endif
        if (!accepted || !available()) return reject();
        issued = stamp;
        sequence = next;
        target = value;
        return nullptr;
    }

    bool mayWrite() const {
        const auto obs = authority.observe(board);
        const auto now = clockUs();
        return sequence && current(now, true) && approved(board, obs, now);
    }

#if FASTBEE_ENABLE_PID_CONTROL
    bool armOutput(uint32_t maxAgeUs) const {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (jog) {
            // No second arm and no worker renewal. A newer physical pulse
            // cannot be consumed by a previous setpoint.
            return mayWrite() && clockUs() < pulseEnd && clockUs() - lastSample < maxAgeUs;
        }
#endif
        if (!cutoff || reviewedAxisPower(board, authority) != cutoff) return false;
        uint64_t until = started + board.leaseTimeoutUs;
        if (issued + board.commandTimeoutUs < until) until = issued + board.commandTimeoutUs;
        return cutoff->arm(board.permit, until) && mayWrite() && clockUs() - lastSample < maxAgeUs;
    }
#endif

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    bool stop() override {
#if FASTBEE_ENABLE_CHASSIS
        if (jog) {
            const bool off = jog->inhibitPulse();
            return motor.stop() && off;
        }
#endif
        const bool off = cutoff && cutoff->stop();
        return motor.stop() && off;
    }
    bool write(const OrdinaryControl::Permit& permit, const int16_t* demand, uint8_t count) override {
        return count == 1 && demand && permit.generation == board.permit.generation &&
               permit.operation == board.permit.operation && OrdinaryControl::sameActor(permit.actor, board.permit.actor) &&
               mayWrite() && clockUs() - lastSample < board.speed.maxSampleAgeUs &&
               armOutput(board.speed.maxSampleAgeUs) && motor.setTarget(*demand) &&
               motor.tick(uint32_t(lastSample)) && mayWrite();
    }
#endif

    const char* open() {
#if FASTBEE_ENABLE_PID_CONTROL
        if (board.kind == Kind::AdcPid) {
            const String source(board.source);
            pwmId = board.output;
            if (source.length() != std::strlen(board.source) || pwmId.length() != std::strlen(board.output))
                return "AXIS_NO_MEMORY";
            auto& pm = PeripheralManager::getInstance();
            const auto* a = pm.getPeripheral(source);
            const auto* p = pm.getPeripheral(pwmId);
            const auto* input = pm.getRuntimeState(source);
            if (!input || input->memorySuspended || input->memoryCleanupPending ||
                (input->status != PeripheralStatus::PERIPHERAL_INITIALIZED &&
                 input->status != PeripheralStatus::PERIPHERAL_RUNNING)) return "AXIS_ADC_NOT_READY";
            if (!a || !a->enabled || a->pinCount != 1 ||
                (a->type != PeripheralType::GPIO_ANALOG_INPUT && a->type != PeripheralType::ADC) ||
                !p || !pwmBindingMatches(board, *p) || p->pins[0] == a->pins[0] ||
                a->params.adc.resolution < 9 || a->params.adc.resolution > 12 ||
                board.calibratedAdcBits != a->params.adc.resolution ||
                board.calibratedAdcPin == 0xff || board.calibratedAdcPin != a->pins[0])
                return "AXIS_PERIPHERAL_INVALID";
            adcMax = (1U << a->params.adc.resolution) - 1;
            for (const auto& p : board.rulePresets)
                if (p.source != MotionRuleSource::Disabled && (p.target < 0 || p.target > adcMax))
                    return "AXIS_RULE_PRESET_INVALID";
            const auto* state = pm.getRuntimeState(pwmId);
            if (!state || state->status != PeripheralStatus::PERIPHERAL_ENABLED ||
                state->memorySuspended || state->memoryCleanupPending ||
                state->ordinaryControl.phase != OrdinaryControl::Phase::Idle ||
                state->ordinaryControl.invocationActive || !pwm.reserve(board.output, board, authority))
                return "AXIS_PWM_BUSY";
            pwmMax = (1U << p->params.gpio.pwmResolution) - 1;
        }
#endif
        if (!authority.claim(board)) {
#if FASTBEE_ENABLE_PID_CONTROL
            pwm.release();
#endif
            return "AXIS_CLAIM_REJECTED";
        }
        held = true;
        if (!available() || !authority.current(board)) return "AXIS_REVOKED";
        started = lastCycle = clockUs();
#if FASTBEE_ENABLE_PCNT
        if ((board.kind == Kind::Counter || board.kind == Kind::Speed) &&
            !counter.begin(board.counter, *board.counterBackend, uint32_t(started))) return "AXIS_COUNTER_NOT_READY";
#endif
#if FASTBEE_ENABLE_DC_MOTOR
        if ((board.kind == Kind::Duty || board.kind == Kind::Speed) &&
            (!available() || !motor.begin(board.motor, *board.outputs))) return "AXIS_MOTOR_NOT_READY";
#endif
#if FASTBEE_ENABLE_PID_CONTROL
        if (board.kind == Kind::AdcPid) {
            if (!pid.begin(board.adcPid)) return "AXIS_PID_NOT_READY";
            // A revoke racing LEDC setup must trip the independent cutoff
            // immediately, even before initHardware returns to the binder.
            service.owner.store(&authority);
            if (!pwm.initialize()) return "AXIS_PWM_INIT_DENIED";
        }
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (board.kind == Kind::Speed && !control.begin(board.speed, *this, uint32_t(started)))
            return "AXIS_LOOP_NOT_READY";
#endif
        return nullptr;
    }

    bool close() {
        if (!held) return true;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (jog) jog->trip();
#endif
        if (admittedKind != Kind::Counter) authority.trip();
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (!control.end()) return false;
#endif
#if FASTBEE_ENABLE_PID_CONTROL
        pid.end();
        // The hard trip above dominates. Disconnect the signal even if
        // inhibition cannot be confirmed. Keep the claim on either failure.
        if (admittedKind == Kind::AdcPid && !pwm.retire()) {
            // The power path is independent of LEDC ownership. Inhibit it
            // even when the PM cannot release the channel. No retry or rearm.
            if (cutoff) (void)cutoff->stop(true);
            return false;
        }
#endif
        bool clean = true;
#if FASTBEE_ENABLE_DC_MOTOR
        if (!motor.end()) clean = false;
#endif
#if FASTBEE_ENABLE_PCNT
        if (!counter.end()) clean = false;
#endif
        if (!clean || !authority.release(board)) return false;
#if FASTBEE_ENABLE_PID_CONTROL
        pwm.release();
#endif
        return true;
    }

#if FASTBEE_ENABLE_PID_CONTROL
    const char* pollPidRule(bool stopped) {
        if (usesPresets(board)) return nullptr;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (board.kind == Kind::Speed && !loopAcquired) return nullptr;
#endif
        RobotAxisRuleTarget input;
        const auto state = authority.readPidRule(board, input);
        const auto now = clockUs();
        if (!current(now)) return "AXIS_AUTHORIZATION_LOST";
        if (state == RobotAxisRuleRead::Unchanged) return nullptr;
        if (state != RobotAxisRuleRead::Target || !exclusive(board, authority) || input.actor != board.permit.actor.identity ||
            input.ruleEpoch != board.ruleEpoch || input.ruleRevision != board.ruleRevision ||
            input.axisRevision != board.revision || input.approval != board.approval ||
            input.unit != (board.kind == Kind::Speed ? MotionRpmUnit : AxisAdcCounts) ||
            input.issuedUs <= started || input.issuedUs <= issued) return "AXIS_RULE_REJECTED";
        return acceptTarget(input.sequence, input.issuedUs, input.value, now, stopped);
    }

    bool analogStep(uint64_t now) {
        const auto& c = board.adcPid;
        if (now - lastCycle < c.periodUs) return true;
        if (now - lastCycle >= uint64_t(c.periodUs) * 2) return false;
        auto& pm = PeripheralManager::getInstance();
        AnalogReadSample s;
        if (!pm.readAnalogSampleByCStr(board.source, s) || !s.sampled ||
            s.quality != AnalogInputQuality::VALID || s.raw > adcMax) return false;
        const auto sampled = clockUs();
        const auto stampMs = uint32_t(s.sampledAtMs);
        const uint32_t ageMs = millis() - stampMs;
        if ((lastSample && (stampMs == lastAdcMs || stampMs - lastAdcMs > INT32_MAX)) ||
            uint64_t(ageMs) * 1000 >= c.maxAgeUs || sampled - now >= c.maxAgeUs ||
            sampled < uint64_t(ageMs) * 1000) return false;
        lastAdcMs = stampMs;
        lastCycle = sampled;
        lastSample = sampled - uint64_t(ageMs) * 1000;
        adc = s.raw;
        if (!sequence) return true;
        MotionPidSample input{c.sourceId, AxisAdcCounts, uint32_t(lastSample), float(adc), true};
        float output = 0;
        if (pid.step(uint32_t(sampled), c.owner, target, input, output) != MotionPidResult::Output ||
            !std::isfinite(output) || output < 0 || output > 1000 || !mayWrite()) return false;
        OrdinaryControlContext context;
        if (!authority.beginPwm(board, context)) return false;
        OrdinaryControlResult result;
        const uint32_t duty = uint32_t(std::lround(output * pwmMax / 1000.0f));
        const auto& request = context.request;
        const bool ok = request.operation > lastOperation && context.configEpoch && !context.modbusMaintenance &&
            (!board.ruleEpoch || (context.ruleBound && context.ruleEpoch == board.ruleEpoch)) &&
            !request.overrideConfirmed && !request.reviewedGeneration && !context.reviewedTargetId[0] &&
            request.intent == OrdinaryControl::Intent::Write &&
            OrdinaryControl::sameActor(request.actor, board.permit.actor) && mayWrite() &&
            clockUs() - lastSample < c.maxAgeUs && armOutput(c.maxAgeUs) &&
            pwm.write(context, [&] {
                return pm.submitOrdinaryScalar(pwmId, ScalarOutputCommand::Pwm, duty, context, result);
            }) &&
            result.accepted && result.operation == request.operation && mayWrite();
        pm.finishOrdinaryControl(context, !ok);
        lastOperation = request.operation;
        return ok && available();
    }
#endif

    const char* cycle() {
        const auto safety = authority.observe(board);
        if (safety.emergencyLatched) {
            emergencyRobotAxes();
            return "AXIS_ESTOP";
        }
        const auto now = clockUs();
        if (!current(now) || !approved(board, safety, now)) return "AXIS_AUTHORIZATION_LOST";
#if FASTBEE_ENABLE_PID_CONTROL
        if (board.kind == Kind::AdcPid) {
            if (board.ruleEpoch) {
                if (const char* error = pollPidRule(safety.stoppedConfirmed)) return error;
            }
            return analogStep(now) ? nullptr : "AXIS_ADC_PID_FAILED";
        }
#endif
#if FASTBEE_ENABLE_PCNT
        if (board.kind == Kind::Counter && now - lastCycle < board.countPeriodUs) return nullptr;
        if (board.kind == Kind::Speed || board.kind == Kind::Counter) {
            if (!counter.sample(uint32_t(now), sample)) return "AXIS_COUNTER_FAULT";
            lastSample = now;
        }
#endif
#if FASTBEE_ENABLE_DC_MOTOR
        if (board.kind == Kind::Duty) {
            const uint64_t dt = now - lastCycle;
            if (dt < MotorPeriod / 2 || dt >= MotorPeriod + MotorPeriod / 2) return "AXIS_TIMING";
            if (sequence && (!mayWrite() || !motor.setTarget(int16_t(target)) || !motor.tick(uint32_t(now))))
                return "AXIS_MOTOR_FAULT";
        }
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (board.kind == Kind::Speed) {
            MotionInputs inputs{};
            inputs.interlocksOk = safety.interlocksOk;
            inputs.permitCurrent = authority.current(board);
            inputs.stoppedConfirmed = safety.stoppedConfirmed;
            inputs.wheel[0] = {board.speed.layout.wheel[0].feedbackId, sample.stampUs, sample.elapsedUs,
                               sample.delta, sample.valid && sample.directionKnown};
            if (!control.tick(uint32_t(clockUs()), inputs) || control.status().locked ||
                (loopAcquired && !control.status().permit.generation)) return "AXIS_LOOP_FAULT";
            if (!loopAcquired && control.status().stoppedConfirmed) {
                if (!control.acquire(board.permit, uint32_t(clockUs()))) return "AXIS_PERMIT_REQUIRED";
                loopAcquired = true;
            }
            // Only evaluate the next speed setpoint after this tick has proved
            // feedback freshness. Do not re-stamp an old evaluation to start.
            if (board.ruleEpoch) {
                if (const char* error = pollPidRule(safety.stoppedConfirmed)) return error;
            }
        }
#endif
        lastCycle = now;
        return nullptr;
    }
};
static_assert(sizeof(Session) < SlowBudget, "Review single-axis memory budget");

// Requires service lock and PM. A failed release retains the owner and all
// uncertain resources. No automatic retry of an output or an unsafe teardown.
void finish(const char* reason) {
    auto* s = service.session;
    service.closing.store(true);
    if (!s->close()) {
        s->authority.trip();
        service.quarantine = true;
        service.reason = "AXIS_CLEANUP_PENDING";
        return;
    }
    service.owner.store(nullptr);
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    service.jogPower.store(nullptr);
#endif
    service.session = nullptr;
    s->~Session();
    heap_caps_free(s);
    service.reason = reason;
}

bool step(bool worker) {
    Lock lock(service.mutex, std::try_to_lock);
#if FASTBEE_ENABLE_DC_MOTOR
    if (!lock && worker) {
        vTaskDelay(1);
        (void)lock.try_lock(); // The common check below handles both acquisition attempts.
    }
#endif
    if (!lock) {
        if (worker) revokeRobotAxes();
        return false;
    }
    if (!service.session || service.quarantine || service.worker.load() != worker) return false;
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!transaction || !resources.isLocked()) {
        revokeRobotAxes();
        service.reason = "AXIS_CLEANUP_PENDING";
        if (++service.cleanupAttempts >= 3) service.quarantine = true;
        return false;
    }
    const char* error = nullptr;
    const auto before = clockUs();
    if (!available()) error = "AXIS_REVOKED";
    else if (!memoryReady(0)) error = "AXIS_MEMORY_LOW";
    else error = service.session->cycle();
#if FASTBEE_ENABLE_DC_MOTOR
    if (worker && !error && (clockUs() - before > MotorPeriod / 2 || uxTaskGetStackHighWaterMark(nullptr) < 1024))
        error = "AXIS_OVERRUN";
#else
    (void)before;
#endif
    if (error || service.closing.load()) {
        finish(error ? error : "AXIS_REVOKED");
        return false;
    }
    return true;
}

#if FASTBEE_ENABLE_DC_MOTOR
static_assert(sizeof(Session) + Stack < MotorBudget, "Review single motor memory budget");
void motorWorker(void*) {
    TickType_t anchor = xTaskGetTickCount();
    do {
        vTaskDelayUntil(&anchor, pdMS_TO_TICKS(MotorPeriod / 1000));
    } while (step(true));
    service.worker.store(false);
    vTaskDelete(nullptr);
}
#endif

}  // namespace

#if FASTBEE_ENABLE_PID_CONTROL
bool MotionPwm::current(bool requireArmed) const {
    auto* power = reviewedAxisPower(*board_, *authority_);
    if (!power || !available()) return false;
    if (!requireArmed) return power->idleSince(0) && available();
    const auto* s = service.session;
    return s && &s->pwm == this && attached_ && !retiring_ && s->mayWrite() && power->armed() &&
           clockUs() - s->lastSample < s->board.adcPid.maxAgeUs && available();
}

// PM calls this at its setup gates while holding its recursive lock.
// Require the exact PM-owned ID, the original reviewed session and
// no ordinary producer. Never treat an armed watchdog as an idle receipt.
bool MotionPwm::initializing(const char* id) {
    if (!owner_ || !id || owner_->initializing_ != id) return false;
    const auto* s = service.session;
    if (!s || &s->pwm != owner_ || !s->held || !s->current(clockUs())) return false;
    auto& pm = PeripheralManager::getInstance();
    const auto* cfg = pm.getPeripheral(s->pwmId);
    if (!cfg || cfg->id.c_str() != id || !pwmBindingMatches(s->board, *cfg) ||
        (1U << cfg->params.gpio.pwmResolution) - 1 != s->pwmMax) return false;
    const auto* state = pm.getRuntimeState(s->pwmId);
    if (!state || state->status != PeripheralStatus::PERIPHERAL_ENABLED || state->memorySuspended ||
        state->memoryCleanupPending || state->ordinaryControl.phase != OrdinaryControl::Phase::Idle ||
        state->ordinaryControl.invocationActive) return false;
    const auto safety = s->authority.observe(s->board);
    return approved(s->board, safety, clockUs()) && safety.stoppedConfirmed && available() &&
           owner_->current(false);
}

bool MotionPwm::attached(const char* id) {
    if (!owner_ || !id || owner_->initializing_ != id || owner_->attached_) return false;
    // Remember the PM lease before checking for a racing emergency. No
    // unverified duty is issued, and close() can still disconnect the pad.
    owner_->attached_ = true;
    return initializing(id);
}

bool MotionPwm::retire() {
    if (!attached_) return true;
    const auto* s = service.session;
    if (!s || &s->pwm != this || owner_ != this || !service.closing.load() ||
        initializing_ || writing_ || retiring_) return false;
    auto& pm = PeripheralManager::getInstance();
    const auto* cfg = pm.getPeripheral(s->pwmId);
    if (!cfg || cfg->id != s->pwmId || !protectedOutput(cfg->id.c_str())) return false;
    // Withdrawal has already invalidated admission. Cleanup must use the
    // retained owner and never depend on live rule/command authorization.
    retiring_ = cfg->id.c_str();
    const bool detached = pm.deinitHardware(cfg->id);
    retiring_ = nullptr;
    if (detached) attached_ = false;
    return detached;
}

// Registration excludes this channel from normal PM startup. Initialize it
// under the session, configuration and PM locks only after the board claim.
// The independent gate must report idle again after the actual LEDC setup.
bool MotionPwm::initialize() {
    const auto* s = service.session;
    if (!s || &s->pwm != this || owner_ != this || initializing_ || writing_ ||
        !protectedOutput(id_) || board_->kind != RobotAxisKind::AdcPid || !s->cutoff) return false;
    auto& pm = PeripheralManager::getInstance();
    const auto* cfg = pm.getPeripheral(s->pwmId);
    if (!cfg || cfg->id != s->pwmId) return false;
    {
        struct Reset {
            const char*& key;
            ~Reset() { key = nullptr; }
        } reset{initializing_};
        initializing_ = cfg->id.c_str();
        if (!pm.initHardware(cfg->id) || !attached_) return false;
    }
    const auto completed = clockUs();
    const auto* state = pm.getRuntimeState(s->pwmId);
    const auto safety = s->authority.observe(s->board);
    return state && state->status == PeripheralStatus::PERIPHERAL_INITIALIZED &&
           approved(s->board, safety, clockUs()) && safety.stoppedConfirmed &&
           s->current(clockUs()) && s->cutoff->idleSince(completed);
}
#endif

bool robotAxesBusy() {
    Lock lock(service.mutex, std::try_to_lock);
    return !lock || service.session || service.worker.load();
}

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
bool reviewJogAxes(const RobotAxisBoard* const* wheels, uint8_t count) {
    if (!wheels || !count || count > MotionMaxWheels) return false;
    auto file = makeJsonDocument();
    if (robotAxesConfig(file.to<JsonObject>()) || file.overflowed()) return false;
    const auto doc = file.as<JsonObjectConst>();
    if (doc["version"] != 1) return false;
    for (uint8_t i = 0; i < count; ++i) {
        const auto* b = wheels[i];
        if (!b || !b->revision || doc["revision"] != b->revision || !b->id[0] || b->id[31] ||
            b->source[31] || b->output[31] || usesPresets(*b) || !pidMatches(*b, doc, b->speed.pid[0], true) ||
            !motorMatches(*b, doc, b->output) || !counterMatches(*b, doc, b->source)) return false;
    }
    return true;
}

// Before the hardware can arm, require the exact live lease and a signed
// feedback baseline from the speed worker. No admission on a busy lock.
bool canArmMotionJog(const MotionJogReview& review, uint64_t actor, uint64_t generation,
                     uint64_t approval, uint64_t deadlineUs) {
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock || !service.session || service.quarantine || !service.worker.load()) return false;
    const auto& s = *service.session;
    const auto& b = s.board;
    if (s.jog != &review || !s.loopAcquired || b.approval != approval || b.permit.operation != approval ||
        b.permit.actor.identity != actor || b.permit.generation != generation ||
        deadlineUs <= s.pulseEnd || deadlineUs - s.started > b.leaseTimeoutUs) return false;
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!transaction || !resources.isLocked() || !exclusive(b, s.authority)) return false;
    const auto safety = s.authority.observe(b);
    const auto now = clockUs();
    return deadlineUs > now && deadlineUs - now <= b.outputDeadlineUs &&
           now - s.lastSample < b.speed.maxSampleAgeUs && (s.sequence || safety.stoppedConfirmed) &&
           s.current(now) && approved(b, safety, now);
}

void pollMotionJogReset() {
    auto event = service.emergency.load();
    if (!event || event == UINT32_MAX || robotAxesBusy() || !confirmMotionJogReset()) return;
    // A repeated emergency wins. The next poll restores any missing auxiliary
    // latch. Keep usedApproval, closing and all old targets retired.
    service.emergency.compare_exchange_strong(event, 0);
}
#endif

void revokeRobotAxes() {
    service.closing.store(true);
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (auto* power = service.jogPower.load()) power->trip();
#endif
    if (auto* owner = service.owner.load()) owner->trip();
}

void emergencyRobotAxes() {
    auto event = service.emergency.load();
    while (event != UINT32_MAX && !service.emergency.compare_exchange_weak(event, event + 1)) {}
    revokeRobotAxes();
}

bool resetRobotAxisEmergency(const Board& b, Authority& authority) {
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock || service.session || service.worker || !b.approval || b.approval <= service.usedApproval)
        return false;
    auto event = service.emergency.load();
    if (!event || event == UINT32_MAX) return false;
#if FASTBEE_ENABLE_PID_CONTROL
    // The latch covers the entire service. Neither an unrelated counter nor
    // a caller's physicalResetConfirmed() can clear a controlled output trip.
    auto* cutoff = reviewedAxisPower(b, authority);
    if (b.kind == Kind::Counter || !cutoff || !cutoff->current()) return false;
#elif FASTBEE_ENABLE_CHASSIS
    if (b.kind != Kind::Counter) return false;
#endif
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    if (!transaction || review(b)) return false;
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!resources.isLocked() || !configCurrent(b) || !authority.physicalResetConfirmed(b)) return false;
    const auto s = authority.observe(b);
    if (!approved(b, s, clockUs()) || !s.stoppedConfirmed || !service.emergency.compare_exchange_strong(event, 0))
        return false;
    service.usedApproval = b.approval;
    service.reason = "AXIS_BOARD_REQUIRED";
    return true;
}

const char* bindRobotAxis(const Board& b, Authority& authority) {
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock || service.session || service.worker || !exclusive(b, authority)) return "AXIS_BUSY";
    if (service.emergency.load()) return "AXIS_ESTOP";
    // An auxiliary jog lease proves ownership only. It must not substitute
    // for independent calibration or a reviewed physical cutoff. In combined
    // firmware a raw duty descriptor cannot take over the same output.
#if FASTBEE_ENABLE_PID_CONTROL
    MotionPower* cutoff = nullptr;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    MotionJogReview* jog = nullptr;
#endif
    if (b.kind != Kind::Counter) {
        cutoff = reviewedAxisPower(b, authority);
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (!cutoff && b.kind == Kind::Speed && robotAuxBusy()) jog = reviewedJog(b, authority);
        if (!jog && (!cutoff || !cutoff->current())) return "AXIS_STARTUP_REQUIRED";
#else
        if (!cutoff || !cutoff->current()) return "AXIS_STARTUP_REQUIRED";
#endif
    }
#elif FASTBEE_ENABLE_CHASSIS
    if (b.kind != Kind::Counter) return "AXIS_STARTUP_REQUIRED";
#endif
    if (!b.approval || b.approval <= service.usedApproval) return "AXIS_APPROVAL_EXPIRED";
    service.closing.store(false);
    if (!available()) return "AXIS_NOT_ADMITTED";
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    if (!transaction) return "CONFIG_BUSY";
    uint32_t budget = SlowBudget;
#if FASTBEE_ENABLE_DC_MOTOR
    const bool motor = b.kind == Kind::Duty || b.kind == Kind::Speed;
    if (motor) budget = MotorBudget;
#endif
    if (!memoryReady(budget)) return "AXIS_NO_MEMORY";
    if (const char* error = review(b)) return error;
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!resources.isLocked() || !configCurrent(b)) return "PERIPHERAL_CHANGED";
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (jog && !jog->canReserve(b, authority)) return "AXIS_APPROVAL_REQUIRED";
#endif
    const auto safety = authority.observe(b);
    if (!available() || !approved(b, safety, clockUs()) || !safety.stoppedConfirmed || !exclusive(b, authority))
        return "AXIS_APPROVAL_REQUIRED";
    void* storage = heap_caps_malloc(sizeof(Session), Internal);
    if (!storage) return "AXIS_NO_MEMORY";
    service.usedApproval = b.approval;
    service.cleanupAttempts = 0;
    service.session = new (storage) Session(b, authority);
#if FASTBEE_ENABLE_PID_CONTROL
    service.session->cutoff = cutoff;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    service.session->jog = jog;
#endif
#endif
    const char* error = service.session->open();
    if (!error) {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (jog) service.jogPower.store(jog);
#endif
        service.owner.store(&authority);
        if (!available() || !service.session->current(clockUs())) error = "AXIS_REVOKED";
        else if (!memoryReady(0)) error = "AXIS_NO_MEMORY";
    }
#if FASTBEE_ENABLE_DC_MOTOR
    if (!error && motor) {
        service.worker.store(true);
        if (xTaskCreate(motorWorker, "robot-axis", Stack, nullptr, 3, nullptr) != pdPASS) {
            service.worker.store(false);
            error = "AXIS_WORKER_UNAVAILABLE";
        }
    }
#endif
    if (error) {
        finish(error);
        return service.reason;
    }
    service.reason = nullptr;
    return nullptr;
}

void pollRobotAxes(bool allowed) {
    if (!service.owner.load()) return;
    if (!allowed) revokeRobotAxes();
    if (!service.worker.load()) step(false);
}

const char* submitRobotAxisTarget(const Board& b, Authority& authority,
                                  uint64_t sequence, uint64_t issuedUs, float value) {
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock) return "AXIS_BUSY";
    Session* s = service.session;
    if (!s || &b != &s->board || &authority != &s->authority || b.kind == Kind::Counter ||
        !available() || service.quarantine) return "AXIS_NOT_BOUND";
#if FASTBEE_ENABLE_PID_CONTROL
    if (b.ruleEpoch) return "AXIS_RULE_OWNED";
#endif
    if (!sequence || sequence <= s->sequence || issuedUs < s->started || issuedUs < s->issued)
        return "AXIS_COMMAND_STALE";
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    const auto safety = authority.observe(b);
    const auto now = clockUs();
    if (!transaction || !resources.isLocked() || !exclusive(b, authority) ||
        !s->current(now) || !approved(b, safety, now)) {
        revokeRobotAxes();
        return "AXIS_TARGET_REJECTED";
    }
    return s->acceptTarget(sequence, issuedUs, value, now, safety.stoppedConfirmed);
}

#if FASTBEE_ENABLE_PID_CONTROL
bool submitAdmittedPidRule(uint64_t actor, uint64_t revision, uint32_t epoch, size_t slot,
                           MotionRuleSource source, uint64_t triggeredUs) {
    if (!actor || !revision || !triggeredUs || slot >= MotionRuleSlots || source == MotionRuleSource::Disabled ||
        !RuleOutputIdentity::matches(epoch) || !service.owner.load()) return false;
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock || !service.session || service.quarantine || !available()) return false;
    auto& session = *service.session;
    const auto& board = session.board;
    const auto& preset = board.rulePresets[slot];
    if (board.ruleEpoch != epoch || board.ruleRevision != revision || preset.source != source ||
        board.permit.actor.source != OrdinaryControl::Source::Rule || board.permit.actor.identity != actor ||
        triggeredUs <= session.started || triggeredUs <= session.issued) return false;
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!transaction || !resources.isLocked() || !exclusive(board, session.authority)) {
        revokeRobotAxes();
        return false;
    }
    const auto safety = session.authority.observe(board);
    const auto now = clockUs();
    if (!session.current(now) || !approved(board, safety, now)) {
        revokeRobotAxes();
        return false;
    }
    // A microsecond timestamp is also the monotonic sequence for this sole
    // producer. A slow admission must never extend the original deadline.
    return !session.acceptTarget(triggeredUs, triggeredUs, preset.target, now, safety.stoppedConfirmed);
}
#endif

bool robotAxisBindingCurrent(uint32_t revision, uint64_t approval) {
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock || !service.session || service.quarantine) return false;
    const auto& s = *service.session;
    if (revision != s.board.revision || approval != s.board.approval) return false;
    Transaction transaction(ConfigTransaction::mutex(), std::try_to_lock);
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!transaction || !resources.isLocked()) return false;
    const auto safety = s.authority.observe(s.board);
    const auto now = clockUs();
    return s.current(now) && approved(s.board, safety, now);
}

void robotAxesStatus(JsonObject out) {
    auto axes = out["axes"].to<JsonObject>();
    axes["estop"] = bool(service.emergency.load());
    Lock lock(service.mutex, std::try_to_lock);
    if (!lock) {
        axes["state"] = "busy";
        return;
    }
    const auto* s = service.session;
    const uint64_t now = s ? clockUs() : 0;
    bool active = s && !service.quarantine && available() && s->inTime(now);
#if FASTBEE_ENABLE_PID_CONTROL
    if (active && s->board.ruleEpoch) active = RuleOutputIdentity::matches(s->board.ruleEpoch);
#endif
    axes["state"] = !s ? "unbound" : service.quarantine ? "quarantined" : !active ? "stopping" :
                    s->sequence ? "active" : "bound";
    if (service.reason) axes["reason"] = service.reason;
    if (!s) return;
    axes["id"] = JsonString(s->board.id);
    axes["revision"] = s->board.revision;
    axes["targetAccepted"] = active && s->sequence != 0;
#if FASTBEE_ENABLE_PID_CONTROL
    if (s->board.ruleEpoch && usesPresets(s->board)) {
        axes["targetSource"] = "rule";
        if (active && s->sequence) axes["targetAgeMs"] = (now - s->issued) / 1000;
    }
#endif
    if (!active || !s->lastSample) return;
    const uint64_t age = now - s->lastSample;
    axes["ageMs"] = age / 1000;
#if FASTBEE_ENABLE_PCNT
    if (s->board.kind == Kind::Counter || s->board.kind == Kind::Speed) {
        const auto limit = s->board.kind == Kind::Counter ? s->board.counter.maxIntervalUs : MotorPeriod;
        axes["valid"] = s->sample.valid && age < limit;
        if (s->sample.valid && age < limit) {
            axes["count"] = s->sample.count;
            axes["directionKnown"] = s->sample.directionKnown;
            axes["outputRpm"] = s->sample.rpm;
        }
    }
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    if (s->board.kind == Kind::AdcPid) {
        axes["valid"] = age < s->board.adcPid.maxAgeUs;
        if (age < s->board.adcPid.maxAgeUs) axes["adc"] = s->adc;
    }
#endif
}

}  // namespace FastBee::Robot
#endif
