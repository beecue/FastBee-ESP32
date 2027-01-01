#include "robot/MotionStartup.h"
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
#include "robot/MotionHardware.h"
#include "robot/MotionAdmission.h"
#include <esp_mac.h>
#include "core/AsyncExecTypes.h"
#include "core/BoardProfile.h"
#include "core/PeripheralManager.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/MotionPwm.h"
#include "core/PeriphExecManager.h"
#include "core/RuleOutputIdentity.h"
#include "core/SensorConfigEpoch.h"
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "security/AuthManager.h"
#include "robot/RobotMotion.h"
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#include "robot/RobotAuxHardware.h"
#include "robot/RobotAxes.h"
#include "RobotMotionReview.h"
#include "core/WorkerPoolBudget.h"
#include <esp_heap_caps.h>
#include <memory>
#include <new>
#endif
#endif
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>

namespace FastBee::Robot {
namespace {
// Individual boot checks remain distinguishable after a later step rejects
// the profile. None of these receipts indicates live power or physical motion.
struct BootChecks {
    bool boardRegistered = false;
    bool calibrationReviewed = false;
    bool interlockObserved = false;
};

// The safety circuit still owns the watchdog, receipt, deadline and hard trip.
// A local auxiliary contact can veto a receipt, never create one. Selection is
// verified once under PM. Reads check the same live configuration without
// allocating, waiting for a competing PM operation, or refreshing the gate.
class ContactInterlock final : public MotionInterlock {
public:
    ContactInterlock(MotionInterlock& device, const MotionContacts& inputs, uint64_t version)
        : device_(device), inputs_(inputs), version_(version) {}

    bool review() {
        auto& pm = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        return lock.isLocked() && sameConfiguration(pm) &&
               inputs_.emergencyReleased.pin != inputs_.inhibited.pin &&
               localInput(pm, inputs_.emergencyReleased, releasedHigh_) &&
               localInput(pm, inputs_.inhibited, inhibitedHigh_);
    }
    MotionGateFeedback read() const override {
        auto s = device_.read();
        if (!s.valid) return s;
        auto& pm = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        s.valid = lock.isLocked() && sameConfiguration(pm) &&
            agrees(pm, inputs_.emergencyReleased.id, releasedHigh_, s.emergencyReleased) &&
            agrees(pm, inputs_.inhibited.id, inhibitedHigh_, s.inhibited);
        return s;
    }
    bool arm(const OrdinaryControl::Permit& owner, uint64_t deadline) override {
        return device_.arm(owner, deadline);
    }
    bool inhibit() override { return device_.inhibit(); }
    void trip() override { device_.trip(); } // independent of PM, even during contention

private:
    MotionInterlock& device_;
    const MotionContacts& inputs_;
    const uint64_t version_;
    bool releasedHigh_ = false, inhibitedHigh_ = false;

    bool sameConfiguration(PeripheralManager& pm) const {
        return version_ && !pm.configurationImportPending() && pm.getConfigurationReviewVersion() == version_;
    }
    static bool localInput(PeripheralManager& pm, const MotionContact& input, bool& logicalHigh) {
        if (!input.id[0] || input.id[40] || input.pin == 0xff ||
            (input.assertedLevel != 0 && input.assertedLevel != 1)) return false;
        const String id(input.id);
        if (id.length() != std::strlen(input.id)) return false;
        const auto* config = pm.getPeripheral(id);
        if (!config || !config->enabled || config->isExpanderChannel() ||
            config->pinCount != 1 || config->pins[0] != input.pin ||
            (config->type != PeripheralType::GPIO_DIGITAL_INPUT &&
             config->type != PeripheralType::GPIO_DIGITAL_INPUT_PULLUP &&
             config->type != PeripheralType::GPIO_DIGITAL_INPUT_PULLDOWN)) return false;
        logicalHigh = bool(input.assertedLevel) != bool(config->params.gpio.invertLogic);
        return true;
    }
    static bool agrees(PeripheralManager& pm, const char* id, bool logicalHigh, bool asserted) {
        const auto level = pm.readPinByCStr(id);
        return level == (asserted == logicalHigh ? GPIOState::STATE_HIGH : GPIOState::STATE_LOW);
    }
};

bool archiveId(const char (&digest)[65]) {
    bool nonzero = false;
    for (unsigned i = 0; i < 64; ++i) {
        const char c = digest[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        nonzero |= c != '0';
    }
    return nonzero && !digest[64];
}

// Same identifier conventions as the offline board review. A placeholder is
// never a PCB revision even when a controller's eFuse identity matches.
bool knownRevision(const char (&value)[96]) {
    if (!value[0] || value[95]) return false;
    char lower[96]{};
    for (size_t i = 0; value[i]; ++i) {
        const char c = value[i];
        if (c >= 'A' && c <= 'Z') lower[i] = char(c + ('a' - 'A'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 (i && (c == '_' || c == '-' || c == '.'))) lower[i] = c;
        else return false;
    }
    static constexpr const char* placeholders[] = {"unknown", "unverified", "todo", "none", "null", "not_run", "tbd"};
    for (const auto* text : placeholders) if (!std::strcmp(lower, text)) return false;
    return true;
}

const char* reviewEvidence(const MotionStopEvidence& s, uint64_t approval, uint32_t revision,
                           uint64_t interlockId, uint32_t commandUs, uint32_t outputUs,
                           uint32_t stopUs, uint32_t distanceMm, bool moving) {
    if (!approval || !revision || s.approval != approval || s.revision != revision ||
        !interlockId || s.interlockId != interlockId || !knownRevision(s.pcbRevision))
        return "MOTION_BOARD_REVIEW_REQUIRED";
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK || (mac[0] & 1) ||
        !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) ||
        std::memcmp(mac, s.factoryMac, sizeof(mac))) return "MOTION_BOARD_ID_MISMATCH";
    if (!archiveId(s.scopeSha256) || !archiveId(s.sourceSha256) ||
        !std::strcmp(s.scopeSha256, s.sourceSha256) || !s.trials || !s.trialCount || s.trialCount > 16)
        return "MOTION_EVIDENCE_REQUIRED";
    static constexpr const char* methods[] = {
        "optical", "tachometer", "motionCapture", "externalEncoder", "instrumentedBench"
    };
    bool known = false;
    if (!s.feedbackMethod[23])
        for (const auto* method : methods) known |= !std::strcmp(s.feedbackMethod, method);
    if (!known || !commandUs || !outputUs || !stopUs || (moving && !distanceMm))
        return "MOTION_STOP_REVIEW_REQUIRED";
    // S8 fault names, including the six cases specific to powered motion.
    // The standalone scalar PID has no wheel or Web command source.
    enum : uint8_t { Estop = 1, Expiry = 2, Feedback = 4, Brownout = 8, WebLoss = 16, Contention = 32 };
    static constexpr struct { const char* name; uint8_t requiredBit; } cases[] = {
        {"estop", Estop}, {"commandExpiry", Expiry}, {"feedbackLoss", Feedback},
        {"brownout", Brownout}, {"webLoss", WebLoss}, {"contention", Contention},
        {"allocation", 0}, {"queueFull", 0}, {"sensorLoss", 0}, {"reconfigure", 0},
        {"transportLoss", 0}, {"agentRestart", 0}, {"latePacket", 0}
    };
    uint8_t observed = 0;
    // Compare every trial independently. Division rounds the permitted window
    // down to the instrument's resolution and avoids timestamp overflow.
    for (uint8_t i = 0; i < s.trialCount; ++i) {
        const auto& t = s.trials[i];
        if (t.fault[sizeof(t.fault) - 1] || !archiveId(t.sourceSha256) ||
            std::memcmp(t.scopeSha256, s.scopeSha256, sizeof(s.scopeSha256)) ||
            !std::strcmp(t.sourceSha256, s.scopeSha256) || !std::strcmp(t.sourceSha256, s.sourceSha256))
            return "MOTION_EVIDENCE_REQUIRED";
        for (uint8_t j = 0; j < i; ++j)
            if (!std::strcmp(t.sourceSha256, s.trials[j].sourceSha256)) return "MOTION_EVIDENCE_REQUIRED";
        const auto* fault = cases;
        const auto* end = cases + sizeof(cases) / sizeof(cases[0]);
        while (fault != end && std::strcmp(t.fault, fault->name)) ++fault;
        if (fault == end) return "MOTION_EVIDENCE_REQUIRED";
        observed |= fault->requiredBit;
        if (!t.independentStop || !t.outputSafe || !t.physicallyStopped ||
            t.replayed || t.beforeMs >= t.faultMs || t.clearedMs >= t.afterMs ||
            t.lastCommandMs > t.faultMs || t.faultMs - t.lastCommandMs > commandUs / 1000 ||
            (fault->requiredBit == Expiry && (t.faultMs - t.lastCommandMs) * 1000 != commandUs) ||
            t.safeOutputMs < t.faultMs || t.safeOutputMs >= t.clearedMs ||
            t.safeOutputMs - t.faultMs > outputUs / 1000 ||
            t.stoppedMs < t.faultMs || t.stoppedMs >= t.clearedMs ||
            t.stoppedMs - t.faultMs > stopUs / 1000 ||
            (moving && !(t.distanceMm >= 0 && t.distanceMm <= distanceMm)))
            return "MOTION_STOP_REVIEW_REQUIRED";
    }
    // Require explicit estop and deadline observations even for scalar PID.
    const uint8_t required = Estop | Expiry | (moving ? Feedback | Brownout | WebLoss | Contention : 0);
    if ((observed & required) != required) return "MOTION_EVIDENCE_REQUIRED";
    return nullptr;
}

// Only called after reviewEvidence has validated the stop archive and rows.
// A fault receipt cannot double as independent calibration evidence.
bool measurementSource(const MotionMeasurementSource& trace, const MotionStopEvidence& stop) {
    if (!archiveId(trace.sourceSha256) ||
        std::memcmp(trace.scopeSha256, stop.scopeSha256, sizeof(stop.scopeSha256)) ||
        !std::strcmp(trace.sourceSha256, stop.scopeSha256) ||
        !std::strcmp(trace.sourceSha256, stop.sourceSha256)) return false;
    for (uint8_t i = 0; i < stop.trialCount; ++i)
        if (!std::strcmp(trace.sourceSha256, stop.trials[i].sourceSha256)) return false;
    return true;
}

bool measuredResponse(const MotionResponse& r, const MotionStopEvidence& stop,
                      uint32_t source, uint32_t output, float rpm) {
    if (!measurementSource(r.trace, stop) || !source || !output || r.sourceId != source || r.outputId != output ||
        !std::isfinite(r.errorLimit) || r.errorLimit <= 0 || !std::isfinite(r.overshootLimit) ||
        !(r.peakOvershoot >= 0 && r.peakOvershoot <= r.overshootLimit) ||
        !r.settlingUs || r.settlingUs > r.settlingLimitUs) return false;
    for (unsigned i = 0; i < 3; ++i) {
        const auto ref = r.reference[i], value = r.measured[i];
        if (!std::isfinite(ref) || !std::isfinite(value) || std::abs(value - ref) > r.errorLimit ||
            (i && ref <= r.reference[i - 1]) || (rpm && ref && (ref > 0 ? value <= 0 : value >= 0)) ||
            (!rpm && (ref < 0 || value < 0))) return false;
    }
    return !rpm || (rpm > 0 && r.reference[0] <= -rpm && r.reference[2] >= rpm);
}

#if FASTBEE_ENABLE_PID_CONTROL
bool triggerMatches(const MotionTriggerBinding& binding, const ExecTrigger& trigger, MotionRuleSource source) {
    if (source == MotionRuleSource::Interval)
        return trigger.triggerType == uint8_t(ExecTriggerType::TIMER_TRIGGER) && !trigger.timerMode &&
               binding.intervalSec && binding.intervalSec == trigger.intervalSec &&
               !binding.button[0] && !binding.event[0];
    return source == MotionRuleSource::Button && !binding.intervalSec &&
           binding.button[0] && !binding.button[40] && binding.event[0] && !binding.event[40] &&
           trigger.triggerType == uint8_t(ExecTriggerType::EVENT_TRIGGER) &&
           trigger.triggerPeriphId == binding.button && trigger.eventId == binding.event;
}

// Inspect a live rule without waiting or copying its actions under the lock.
// This lock is released before entering PM or the axis runtime.
// A matching ID alone cannot turn a changed trigger into a reviewed setpoint.
bool resolveRule(const MotionPidHardware& h, RobotAxisBoard& b) {
    if (!h.ruleId[0] || h.ruleId[40] || b.ruleEpoch || b.ruleRevision ||
        b.permit.actor.source != OrdinaryControl::Source::Rule || b.permit.actor.identity ||
        !b.output[0] || b.output[31]) return false;
    auto& manager = PeriphExecManager::getInstance();
    const String id(h.ruleId);
    if (!manager.isInitialized() || id.length() != std::strlen(h.ruleId)) return false;
    MutexGuard lock(manager.getRulesMutex(), 0);
    if (!lock.isLocked() || manager.hasConfigurationLoadError() || manager.isConfigurationRestartPending())
        return false;
    const auto epoch = RuleOutputIdentity::currentEpoch();
    const auto* live = manager.getRule(id);
    if (!epoch || !live || live->id != id || !live->enabled || !live->outputActor ||
        !live->runtimeRevision || live->runtimeRevision == UINT64_MAX ||
        live->triggers.size() > MotionRuleSlots || live->actions.size() > MAX_ACTIONS_PER_RULE) return false;
    const auto& rule = *live;
    bool any = false;
    for (size_t i = 0; i < MotionRuleSlots; ++i) {
        const auto& p = b.rulePresets[i];
        if (p.source == MotionRuleSource::Disabled) continue;
        if (i >= rule.triggers.size() || !triggerMatches(h.trigger[i], rule.triggers[i], p.source) ||
            !std::isfinite(p.target) || p.target < h.response.reference[0] || p.target > h.response.reference[2])
            return false;
        any = true;
    }
    for (const auto& action : rule.actions)
        if (action.targetPeriphId == b.output) return false;
    if (!any) return false;
    b.ruleEpoch = epoch;
    b.ruleRevision = rule.runtimeRevision;
    b.permit.actor.identity = rule.outputActor;
    return true;
}

class ManagedPid final : public RobotAxisAuthority {
public:
    ManagedPid(const MotionPidHardware& h, MotionInterlock& device)
        : board(*h.board), base(*h.authority),
          power(device, h.interlockId, board.approval, board.maxSafetyAgeUs, board.outputDeadlineUs) {}
    RobotAxisBoard board; // one boot-lifetime copy, owned by the service
    MotionPower* watchdog() override { return &power; }
    RobotAxisSafety observe(const RobotAxisBoard& b) const override {
        auto s = base.observe(b);
        s.interlocksOk = s.interlocksOk && &b == &board && power.current();
        return s;
    }
    bool claim(const RobotAxisBoard& b) override {
        return &b == &board && RuleOutputIdentity::matches(b.ruleEpoch) && power.current() && base.claim(b);
    }
    bool current(const RobotAxisBoard& b) const override {
        return &b == &board && RuleOutputIdentity::matches(b.ruleEpoch) && base.current(b) && power.current();
    }
    void trip() override {
        power.trip();
        base.trip();
    }
    bool release(const RobotAxisBoard& b) override {
        return &b == &board && power.stop(b.kind == RobotAxisKind::AdcPid) && base.release(b);
    }
    bool physicalResetConfirmed(const RobotAxisBoard& b) const override {
        return &b == &board && base.physicalResetConfirmed(b) && power.current();
    }
    bool beginPwm(const RobotAxisBoard& b, OrdinaryControlContext& context) override {
        if (b.kind != RobotAxisKind::AdcPid || !current(b)) return false;
        if (!PeripheralManager::getInstance().beginOrdinaryControl(OrdinaryControl::Source::Rule,
                b.permit.actor.identity, 0, false, 0, String(), SensorConfigEpoch::current(), {}, context))
            return false;
        context.ruleBound = true;
        context.ruleEpoch = b.ruleEpoch;
        return true;
    }
private:
    RobotAxisAuthority& base;
    MotionPower power;
};

// Publish only a fully reviewed boot-lifetime adapter, immediately before
// service admission. The worker may run before bindRobotAxis returns.
std::atomic<ManagedPid*> reviewedPid{nullptr};

const char* bindPid(const MotionPidHardware& h, ManagedPid& adapter, BootChecks& checks) {
    auto& b = adapter.board;
    const bool speed = b.kind == RobotAxisKind::Speed;
    uint32_t source = b.adcPid.sourceId, output = b.adcPid.outputId;
    float rpm = 0;
    uint32_t periodUs = b.adcPid.periodUs;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (speed) {
        source = b.speed.layout.wheel[0].feedbackId;
        output = b.speed.layout.wheel[0].motorId;
        rpm = b.speed.layout.wheel[0].maxRpm;
        periodUs = MotionPeriodUs;
    }
#else
    if (speed) return "PID_KIND_INVALID";
#endif
    if (!speed) {
        if (b.kind != RobotAxisKind::AdcPid) return "PID_KIND_INVALID";
        if (!b.output[0] || b.output[31] || !MotionPwm::protectedOutput(b.output)) return "PID_BOARD_REJECTED";
        if (b.calibratedAdcBits < 9 || b.calibratedAdcBits > 12) return "PID_CALIBRATION_REQUIRED";
        const auto limit = (1U << b.calibratedAdcBits) - 1;
        for (unsigned i = 0; i < 3; ++i)
            if (h.response.reference[i] > limit || h.response.measured[i] > limit)
                return "PID_CALIBRATION_REQUIRED";
    }
    if (b.outputDeadlineUs <= periodUs) return "PID_WATCHDOG_WINDOW";
    if (const char* error = reviewEvidence(h.stopped, b.approval, b.revision, h.interlockId, b.commandTimeoutUs,
                                           b.outputDeadlineUs, b.stoppingTimeUs, h.stoppingDistanceMm, speed))
        return error;
    if (!measuredResponse(h.response, h.stopped, source, output, rpm)) return "PID_CALIBRATION_REQUIRED";
    checks.calibrationReviewed = true;
    if (!resolveRule(h, b)) return "PID_RULE_REVIEW_REQUIRED";
    if (!adapter.watchdog()->current()) return "PID_INHIBIT_REQUIRED";
    checks.interlockObserved = true;
    reviewedPid.store(&adapter);
    const char* error = bindRobotAxis(b, adapter);
    if (error) reviewedPid.store(nullptr);
    return error;
}
#endif

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
// The managed service borrows boot-lifetime addresses. Allocate this fixed
// block only for an admitted commissioning profile, and unwind failed binds.
struct JogBinding {
    RobotAuxHardware aux{};
    RobotAxisBoard axes[MotionMaxWheels]{};
};
struct ReleaseJog {
    void operator()(JogBinding* p) const {
        p->~JogBinding();
        heap_caps_free(p);
    }
};
#endif

class ManagedChassis final : public RobotMotionAuthority
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    , public MotionJogReview, public RobotAuxInterlock
#endif
{
public:
    ManagedChassis(const MotionChassisHardware& h, MotionInterlock& device, AuthManager& auth)
        : board(*h.board), base(*h.authority), sessions(auth), channel(device),
          power(device, h.interlockId, board.approval, board.motion.maxSampleAgeUs, board.outputDeadlineUs) {}
    MotionPower* watchdog() override { return &power; }
    RobotMotionSafety observe(const RobotMotionBoard& b) const override {
        auto s = base.observe(b);
        s.interlocksOk = s.interlocksOk && &b == &board && power.current();
        return s;
    }
    bool sessionActive(uint64_t actor) const override {
        return actor && sessions.isSessionActorActive(actor) && base.sessionActive(actor);
    }
    bool localActive(const OrdinaryControl::Actor& actor) const override { return base.localActive(actor); }
    bool readLocalRule(RobotMotionRuleSample& sample) override { return base.readLocalRule(sample); }
#if FASTBEE_ENABLE_SCREEN_UI
    bool screenTarget(const RobotMotionContact& c, float& v, float& w) const override {
        return base.screenTarget(c, v, w);
    }
#endif
    bool dedicated(uint8_t pin) const override { return base.dedicated(pin); }
    bool restoreIdle(uint8_t first, uint8_t second) override { return base.restoreIdle(first, second); }
    void trip() override {
        power.trip();
        base.trip();
        portENTER_CRITICAL(&tripLock);
        trippedAt = esp_timer_get_time();
        portEXIT_CRITICAL(&tripLock);
    }
    bool resetConfirmed(uint64_t actor) override {
        if (!sessionActive(actor)) return false;
        const auto edge = power.resetEdge();
        if (!freshEdge(edge) || !base.resetConfirmed(actor) || power.resetEdge() != edge || !freshEdge(edge))
            return false;
        lastResetEdge = edge;
        return true;
    }
    bool freshEdge(uint64_t edge) const {
        return edge > latestTripUs() && edge > lastResetEdge;
    }
    uint64_t lastResetEdge = 0; // serialized by the owner in either boot mode
    const RobotMotionBoard board; // retain the reviewed configuration, not a mutable caller alias
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    std::unique_ptr<JogBinding, ReleaseJog> binding;
    const char* commission(const MotionChassisHardware&, const RobotConfig&);
    RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const override;
    bool arm(RobotAuxUse, uint64_t actor, uint64_t generation, uint64_t deadlineUs) override;
    bool confirmJogReset() override;
    uint16_t jogMilliRpm() const override { return binding->aux.board.jogMilliRpm; }
    bool validGate(const RobotAuxObservation& s, uint64_t now) const;
    bool canReserve(const RobotAxisBoard&, const RobotAxisAuthority&) const override;
    bool inhibitPulse() override { return power.stop(); }
    bool observe(const RobotAxisBoard&, const RobotAxisAuthority&, uint64_t issued,
                 uint64_t& deadline) const override;
#endif
private:
    uint64_t latestTripUs() const {
        portENTER_CRITICAL(&tripLock);
        const auto tripTime = trippedAt;
        portEXIT_CRITICAL(&tripLock);
        return tripTime;
    }
    mutable portMUX_TYPE tripLock = portMUX_INITIALIZER_UNLOCKED;
    uint64_t trippedAt = 0;
    RobotMotionAuthority& base;
    AuthManager& sessions;
    MotionInterlock& channel;
    MotionPower power;
};

std::atomic<ManagedChassis*> reviewedGroup{nullptr};

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
std::atomic<ManagedChassis*> reviewedCommissioning{nullptr};

// The auxiliary service copies one immutable wheel template, replacing only
// the one-use approval and the HTTP permit. Match the physical and calibrated
// fields explicitly. Padding and pointers in the template are not evidence.
bool sameWheel(const RobotMotionBoard& b, const RobotAxisBoard& axis, uint8_t i) {
    const auto& hw = b.wheels[i];
    const auto& speed = axis.speed;
    const auto& m = b.motion.layout.wheel[i];
    const auto& w = speed.layout.wheel[0];
    const auto& p = b.motion.pid[i];
    const auto& q = speed.pid[0];
    const auto& c = hw.counter;
    const auto& e = axis.counter;
    const auto& drive = axis.motor;
    return axis.kind == RobotAxisKind::Speed && axis.id[0] && !axis.id[31] &&
        axis.revision && axis.outputs && axis.counterBackend &&
        axis.capacityProfile == b.capacityProfile && axis.peripheralVersion == b.peripheralVersion &&
        axis.maxSafetyAgeUs && axis.maxSafetyAgeUs <= b.motion.maxSampleAgeUs &&
        axis.outputDeadlineUs == b.outputDeadlineUs && axis.stoppingTimeUs == b.stoppingTimeUs &&
        axis.commandTimeoutUs == b.motion.commandTimeoutUs && axis.commandTimeoutUs == speed.commandTimeoutUs &&
        axis.outputDeadlineUs <= axis.commandTimeoutUs && !axis.ruleEpoch && !axis.ruleRevision &&
        !axis.source[31] && !axis.output[31] && !std::strcmp(axis.source, hw.encoderId) &&
        !std::strcmp(axis.output, hw.pwm.consumerId) && axis.motorSlot == hw.pwm.group * 3 + hw.pwm.slot &&
        axis.counterSlot == hw.counterSlot && drive.bridge == hw.motor.bridge &&
        drive.reversed == hw.motor.reversed && drive.startPermille == hw.motor.startPermille &&
        drive.maxPermille == hw.motor.maxPermille && drive.slewPermillePerSec == hw.motor.slewPermillePerSec &&
        drive.deadTimeUs == hw.motor.deadTimeUs && drive.maxIntervalUs == hw.motor.maxIntervalUs &&
        c.pinA == e.pinA && c.pinB == e.pinB && c.mode == e.mode && c.reversed == e.reversed &&
        c.glitchNs == e.glitchNs && c.pulsesPerRev == e.pulsesPerRev && c.gearRatio == e.gearRatio &&
        c.maxCountsPerSec == e.maxCountsPerSec && c.maxIntervalUs == e.maxIntervalUs &&
        speed.closedLoop && speed.layout.count == 1 && !speed.layout.differential &&
        speed.maxSampleAgeUs == b.motion.maxSampleAgeUs && speed.maxPermille == b.motion.maxPermille &&
        speed.stallTimeoutUs == b.motion.stallTimeoutUs && speed.stallTargetRpm == b.motion.stallTargetRpm &&
        speed.movingRpm == b.motion.movingRpm && w.motorId == m.motorId && w.feedbackId == m.feedbackId &&
        w.countsPerRev == m.countsPerRev && w.gearRatio == m.gearRatio && w.driveSign == m.driveSign &&
        w.feedbackSign == m.feedbackSign && w.maxRpm == m.maxRpm && w.maxMeasuredRpm == m.maxMeasuredRpm &&
        w.maxRpmPerSecond == std::min(m.maxRpmPerSecond,
            MotionChassis::rpmPerMps(b.motion.layout, i) * b.motion.layout.maxAccelMps2) &&
        q.sourceId == p.sourceId && q.outputId == p.outputId &&
        q.owner == p.owner && q.unit == p.unit && q.periodUs == p.periodUs && q.maxAgeUs == p.maxAgeUs && q.kp == p.kp &&
        q.ki == p.ki && q.kd == p.kd && q.minimum == p.minimum && q.maximum == p.maximum &&
        q.integralLimit == p.integralLimit;
}

// This is the only production adapter for commissioning. Never fill a
// receipt with fields cached from arm(). The arm, read, inhibit and hard
// trip all reach the exact same channel, including optional PM contacts.
RobotAuxObservation ManagedChassis::observe(const RobotAuxHardware& h, RobotAuxUse use) const {
    RobotAuxObservation s{};
    if (!binding || &h != &binding->aux || use != RobotAuxUse::Jog) return s;
    const auto p = base.observe(board);
    const auto v = channel.read();
    // One reader can advance while the other still reports the previous
    // pulse. Both samples must follow the latest trip, including a later
    // worker trip during cleanup. The enclosing snapshot time cannot prove it.
    const auto tripTime = latestTripUs();
    const uint64_t now = esp_timer_get_time();
    if (!p.hardwareVerified || p.approval != board.approval || p.stampUs <= tripTime || p.stampUs > now ||
        now - p.stampUs >= h.maxSafetyAgeUs || !v.valid || !v.jogFeedbackValid ||
        v.id != h.interlockId || v.approval != board.approval || v.stampUs <= tripTime || v.stampUs > now ||
        now - v.stampUs >= h.maxSafetyAgeUs || v.armed != v.jogPulse || v.inhibited == v.armed) return s;
    const auto& owner = v.owner;
    if (v.armed) {
        if (!v.jogApproval || owner.operation != v.jogApproval || !owner.generation ||
            owner.actor.source != OrdinaryControl::Source::Http || !owner.actor.identity ||
            now >= v.deadlineUs || v.deadlineUs - now > board.outputDeadlineUs) return s;
    } else if (owner.operation || owner.generation || owner.actor.identity ||
               owner.actor.source != OrdinaryControl::Source::None || v.deadlineUs) return s;
    s.stampUs = std::max(p.stampUs, v.stampUs);
    s.approval = v.approval;
    s.revision = board.configRevision;
    s.jogApproval = v.jogApproval;
    s.verified = true;
    s.authorized = p.humanAuthorized;
    s.interlocksOk = p.interlocksOk && !p.emergencyLatched;
    s.inhibited = v.inhibited && v.idleSignalConfirmed;
    s.stopped = p.stoppedConfirmed;
    auto& g = s.gate;
    g.valid = v.valid;
    g.interlockId = v.id;
    g.watchdogHealthy = v.watchdogHealthy;
    g.emergencyReleased = v.emergencyReleased;
    g.armed = v.armed;
    if (v.jogPulse) g.use = RobotAuxUse::Jog;
    g.actor = owner.actor.identity;
    g.generation = owner.generation;
    g.deadlineUs = v.deadlineUs;
    g.stampUs = v.stampUs;
    if (v.localResetConfirmed) g.localResetUs = v.localResetUs;
    return s;
}

bool ManagedChassis::validGate(const RobotAuxObservation& s, uint64_t now) const {
    const auto& g = s.gate;
    return s.verified && s.interlocksOk && s.authorized && g.valid && g.watchdogHealthy &&
           g.emergencyReleased && g.stampUs && g.stampUs <= s.stampUs && s.stampUs <= now &&
           now - g.stampUs < board.motion.maxSampleAgeUs && (g.armed || (s.inhibited && s.stopped));
}

bool ManagedChassis::arm(RobotAuxUse use, uint64_t actor, uint64_t generation, uint64_t deadline) {
    if (use != RobotAuxUse::Jog || reviewedCommissioning.load() != this || !sessionActive(actor)) return false;
    const auto s = observe(binding->aux, use);
    const uint64_t now = esp_timer_get_time();
    if (!validGate(s, now) || !s.jogApproval || deadline <= now || deadline - now > board.outputDeadlineUs ||
        !canArmMotionJog(*this, actor, generation, s.jogApproval, deadline)) return false;
    const OrdinaryControl::Permit permit{{OrdinaryControl::Source::Http, actor}, s.jogApproval, generation};
    if (channel.arm(permit, deadline) && power.confirmsPulse(permit, now, deadline) &&
        reviewedCommissioning.load() == this && sessionActive(actor)) return true;
    trip();
    return false;
}

bool ManagedChassis::confirmJogReset() {
    if (!lastResetEdge || reviewedCommissioning.load() != this) return false;
    const auto s = observe(binding->aux, RobotAuxUse::Jog);
    return validGate(s, esp_timer_get_time()) && !s.gate.armed && s.gate.localResetUs == lastResetEdge &&
           lastResetEdge <= s.gate.stampUs && power.resetEdge() == lastResetEdge;
}

bool ManagedChassis::canReserve(const RobotAxisBoard& axis, const RobotAxisAuthority& owner) const {
    // RobotAxisRuntime holds PM through this check and the real hardware claim.
    uint64_t mask, deadline;
    return MotionService::idlePins(PeripheralManager::getInstance(), board, *this, mask) &&
           observe(axis, owner, 0, deadline) && !deadline;
}

bool ManagedChassis::observe(const RobotAxisBoard& axis, const RobotAxisAuthority& owner,
                             uint64_t issued, uint64_t& deadline) const {
    deadline = 0;
    if (reviewedCommissioning.load() != this || binding->aux.axisAuthority != &owner ||
        !robotAuxOwnsAxis(axis, owner) || !sessionActive(axis.permit.actor.identity)) return false;
    const auto s = observe(binding->aux, RobotAuxUse::Jog);
    const auto& g = s.gate;
    const uint64_t now = esp_timer_get_time();
    if (!validGate(s, now) || s.jogApproval != axis.approval || now - g.stampUs >= axis.maxSafetyAgeUs) return false;
    if (!g.armed) return power.current();
    if (s.inhibited || g.use != RobotAuxUse::Jog || g.stampUs < issued || g.actor != axis.permit.actor.identity ||
        g.generation != axis.permit.generation || !power.confirmsPulse(axis.permit, issued, g.deadlineUs)) return false;
    deadline = g.deadlineUs;
    return true;
}

const char* ManagedChassis::commission(const MotionChassisHardware& h, const RobotConfig& saved) {
    const auto& j = *h.jogOnly;
    const auto& b = board;
    if (!j.authority || j.controller != RobotAuxController::ReviewedS3 || !j.axisRevision ||
        !j.milliRpm || j.milliRpm > 5000 || j.pulseMs < 100 || j.pulseMs > 200 ||
        j.leaseMs <= j.pulseMs || j.leaseMs > 3000 || !b.motion.closedLoop ||
        j.leaseMs * 1000U > b.motion.leaseTimeoutUs || b.motion.commandTimeoutUs > j.pulseMs * 1000U ||
        b.outputDeadlineUs > b.motion.commandTimeoutUs) return "MOTION_JOG_BOARD_REQUIRED";
    if (const char* error = MotionService::review(b, saved)) return error;
    if (const char* error = reviewRobotAxes(b)) return error;
    constexpr auto caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (!WorkerPoolBudget::canAdd(heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps),
                                 sizeof(JogBinding), true, 0, 1, false)) return "AXIS_NO_MEMORY";
    void* memory = heap_caps_malloc(sizeof(JogBinding), caps);
    if (!memory) return "AXIS_NO_MEMORY";
    binding.reset(new (memory) JogBinding{});
    auto& aux = binding->aux;
    aux.controller = j.controller;
    aux.board.revision = b.configRevision;
    aux.board.wheelCount = b.motion.layout.count;
    aux.board.jogMilliRpm = j.milliRpm;
    aux.board.jogPulseMs = j.pulseMs;
    aux.board.jogLeaseMs = j.leaseMs;
    aux.axisAuthority = j.authority;
    aux.interlockId = h.interlockId;
    aux.approval = b.approval;
    aux.peripheralVersion = b.peripheralVersion;
    aux.capacityProfile = b.capacityProfile;
    aux.maxSafetyAgeUs = b.motion.maxSampleAgeUs;
    for (uint8_t i = 0; i < aux.board.wheelCount; ++i) {
        const auto& port = j.wheels[i];
        const auto& hw = b.wheels[i];
        const auto& m = b.motion.layout.wheel[i];
        const auto scale = MotionChassis::rpmPerMps(b.motion.layout, i);
        if (!port.pidId[0] || port.pidId[31] || !port.outputs || !port.counter ||
            port.motorId != m.motorId || port.feedbackId != m.feedbackId ||
            j.milliRpm / 1000.0f > std::min(m.maxRpm, scale * b.motion.layout.maxSpeedMps))
            return "MOTION_JOG_WHEEL_MISMATCH";
        for (uint8_t n = 0; n < i; ++n) {
            if (port.outputs == j.wheels[n].outputs || port.counter == j.wheels[n].counter)
                return "MOTION_JOG_WHEEL_MISMATCH";
        }
        auto& a = binding->axes[i];
        aux.wheels[i] = &a;
        a.kind = RobotAxisKind::Speed;
        a.revision = j.axisRevision;
        a.capacityProfile = b.capacityProfile;
        a.peripheralVersion = b.peripheralVersion;
        std::strcpy(a.id, port.pidId);
        std::strcpy(a.output, saved.drive.wheels[i].motor);
        std::strcpy(a.source, saved.drive.wheels[i].encoder);
        a.outputs = port.outputs;
        a.motorSlot = hw.pwm.group * 3 + hw.pwm.slot;
        a.motor = hw.motor;
        a.counterBackend = port.counter;
        a.counterSlot = hw.counterSlot;
        a.counter = hw.counter;
        a.maxSafetyAgeUs = b.motion.maxSampleAgeUs;
        a.stoppingTimeUs = b.stoppingTimeUs;
        a.outputDeadlineUs = b.outputDeadlineUs;
        a.commandTimeoutUs = b.motion.commandTimeoutUs;
        a.leaseTimeoutUs = j.leaseMs * 1000U;
        auto& speed = a.speed;
        speed = b.motion;
        speed.leaseTimeoutUs = a.leaseTimeoutUs;
        speed.layout = MotionLayout{};
        speed.layout.count = 1;
        speed.layout.wheel[0] = m;
        speed.layout.wheel[0].maxRpmPerSecond = std::min(m.maxRpmPerSecond, scale * b.motion.layout.maxAccelMps2);
        for (auto& p : speed.pid) p = {};
        speed.pid[0] = b.motion.pid[i];
#if FASTBEE_ENABLE_ODOMETRY
        speed.odometry = false;
#endif
        if (!sameWheel(b, a, i) || !MotionControl::valid(speed)) return "MOTION_JOG_WHEEL_MISMATCH";
    }
    if (!reviewJogAxes(aux.wheels, aux.board.wheelCount)) return "MOTION_JOG_WHEEL_MISMATCH";
    {
        auto& pm = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        uint64_t mask;
        if (!lock.isLocked() || !MotionService::idlePins(pm, b, *this, mask)) return "MOTION_JOG_PIN_CONFLICT";
        const auto idle = observe(aux, RobotAuxUse::Jog);
        if (!validGate(idle, esp_timer_get_time()) || idle.gate.armed || !power.current())
            return "MOTION_JOG_INHIBIT_REQUIRED";
    }
    if (const auto* err = bindManagedRobotAux(aux, saved, sessions, *this)) return err;
    reviewedCommissioning.store(this);
    return nullptr;
}
#endif

const char* bindChassis(const MotionChassisHardware& h, ManagedChassis& adapter, BootChecks& checks,
                        bool auxiliaryRegistered) {
    const auto& b = adapter.board;
    const auto& l = b.motion.layout;
    if (b.outputDeadlineUs <= MotionPeriodUs) return "MOTION_WATCHDOG_WINDOW";
    if (!MotionChassis::valid(l)) return "MOTION_LAYOUT_MISMATCH";
    if (const char* error = reviewEvidence(h.stopped, b.approval, b.configRevision, h.interlockId,
                                           b.motion.commandTimeoutUs, b.outputDeadlineUs, b.stoppingTimeUs,
                                           b.stoppingDistanceMm, true)) return error;
    for (uint8_t i = 0; i < l.count; ++i) {
        const auto& w = l.wheel[i];
        if (!measuredResponse(h.wheel[i], h.stopped, w.feedbackId, w.motorId, w.maxRpm))
            return "MOTION_WHEEL_REVIEW_REQUIRED";
    }
#if FASTBEE_ENABLE_ODOMETRY
    if (b.motion.odometry) {
        MotionCalibration check;
        if (!measurementSource(h.geometryTrace, h.stopped) ||
            l.diameterM != h.diameterM || l.trackM != h.trackM ||
            !(h.distanceToleranceM > 0) || !(h.turnToleranceRad > 0) ||
            !MotionCalibration::estimate(l, h.straight, 4, h.turns, 4, check) ||
            !check.within(h.distanceToleranceM, h.turnToleranceRad)) return "MOTION_GEOMETRY_REVIEW_REQUIRED";
    }
#endif
    checks.calibrationReviewed = true;
    RobotConfig saved;
    if (const char* error = loadRobotConfig(saved)) return error;
    if (!saved.revision || saved.revision != b.configRevision) return "MOTION_REVISION_CHANGED";
    if (!adapter.watchdog()->current()) return "MOTION_INHIBIT_REQUIRED";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (h.jogOnly) {
        if (auxiliaryRegistered) return "MOTION_JOG_AUX_CONFLICT";
        const auto* error = adapter.commission(h, saved);
        if (error) adapter.binding.reset();
        checks.interlockObserved = !error;
        return error;
    }
#else
    (void)auxiliaryRegistered;
#endif
    checks.interlockObserved = true;
    reviewedGroup.store(&adapter);
    const char* error = bindRobotMotionBoard(b, adapter, saved);
    if (error) reviewedGroup.store(nullptr);
    return error;
}
#endif

void withdrawAdmission() {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (auto* jog = reviewedCommissioning.exchange(nullptr)) {
        jog->trip();
        revokeRobotAxes();
    }
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    if (reviewedPid.exchange(nullptr)) revokeRobotAxes();
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    if (reviewedGroup.exchange(nullptr)) revokeRobotMotion();
#endif
}

// Registration can precede global service setup. After sealing, RobotService's
// request mutex serializes the one attempt, status and shutdown. Adapters must
// survive even a quarantined cleanup, so never reset a previously used slot.
struct Startup {
    std::mutex registration;
    AuthManager* sessions = nullptr;
    const BoardProfile* controller = nullptr;
    BootChecks checks;
    MotionInterlock* device = nullptr;
    const MotionContacts* contacts = nullptr;
    uint64_t peripheralVersion = 0;
    std::optional<ContactInterlock> monitored;
    bool sealed = false, pending = false;
    const char* mode = nullptr;
    const char* reason = nullptr;
    bool acceptRegistration(bool valid, const char* error) {
        if (sealed || reason) return false;
        if (device) reason = "MOTION_BOARD_CONFLICT";
        else if (!valid) reason = error;
        return !reason;
    }
#if FASTBEE_ENABLE_PID_CONTROL
    const MotionPidHardware* pid = nullptr;
    std::optional<ManagedPid> axis;
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    const MotionChassisHardware* chassis = nullptr;
    std::optional<ManagedChassis> group;
#endif
};
Startup& startup() {
    static Startup value;
    return value;
}
}  // namespace

#if FASTBEE_ENABLE_PID_CONTROL
MotionPower* reviewedAxisPower(const RobotAxisBoard& board, RobotAxisAuthority& authority) {
    auto* adapter = reviewedPid.load();
    return adapter && &authority == adapter && &board == &adapter->board ? adapter->watchdog() : nullptr;
}

bool registerRobotPidHardware(const MotionPidHardware& h, MotionInterlock& device) {
    auto& state = startup();
    std::lock_guard<std::mutex> lock(state.registration);
    if (!state.sealed && !state.reason && !state.device && h.board && h.board->kind == RobotAxisKind::AdcPid)
        MotionPwm::protect(h.board->output, h.board->calibratedPwmPin);
    if (!state.acceptRegistration(h.board && h.authority && h.interlockId, "PID_BOARD_REJECTED")) return false;
    state.pid = &h;
    state.contacts = h.contacts;
    state.peripheralVersion = h.board->peripheralVersion;
    state.device = &device;
    state.mode = "pid";
    return true;
}
#endif

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
bool motionJogReviewed() { return reviewedCommissioning.load() != nullptr; }

bool motionJogRequested() {
    auto& s = startup();
    std::lock_guard<std::mutex> lock(s.registration);
    return s.sealed && s.chassis && s.chassis->jogOnly;
}

uint32_t motionJogRevision() {
    const auto* a = reviewedCommissioning.load();
    return a ? a->board.configRevision : 0;
}

bool confirmMotionJogReset() {
    auto* a = reviewedCommissioning.load();
    if (!a || robotMotionBusy() || robotAuxCleanupPending()) return false;
    // An emergency reported by the low-level driver may precede the HTTP
    // emergency path. Latch both domains before accepting any reset edge.
    if (!robotAuxBusy()) {
        emergencyRobotAux();
        return false;
    }
    {
        auto& pm = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked() || pm.configurationImportPending() ||
            pm.getConfigurationReviewVersion() != a->board.peripheralVersion) return false;
        const auto s = a->observe(a->board);
        if (!MotionService::approved(a->board, s, esp_timer_get_time()) || !s.interlocksOk ||
            s.emergencyLatched || !s.stoppedConfirmed) return false;
    }
    // The managed adapter enforces a verified local edge newer than both
    // the last trip and the last emergency. No PM or axis lock may be held.
    const auto sample = a->observe(a->binding->aux, RobotAuxUse::Jog);
    const auto edge = sample.gate.localResetUs;
    const uint64_t now = esp_timer_get_time();
    if (!a->validGate(sample, now) || sample.gate.armed || !sample.authorized ||
        !a->freshEdge(edge) || edge > sample.gate.stampUs || now - edge >= a->board.motion.maxSampleAgeUs)
        return false;
    a->lastResetEdge = edge;
    return resetManagedRobotJog(*a) && reviewedCommissioning.load() == a;
}

MotionJogReview* reviewedJog(const RobotAxisBoard& axis, const RobotAxisAuthority& owner) {
    auto* a = reviewedCommissioning.load();
    if (!a || a->binding->aux.axisAuthority != &owner || !robotAuxOwnsAxis(axis, owner) ||
        !axis.approval || axis.permit.operation != axis.approval ||
        axis.permit.actor.source != OrdinaryControl::Source::Http || !axis.permit.generation ||
        !axis.id[0] || axis.id[31]) return nullptr;
    for (uint8_t i = 0; i < a->board.motion.layout.count; ++i) {
        const auto& ref = a->binding->axes[i];
        if (!std::strcmp(ref.id, axis.id) && ref.revision == axis.revision &&
            ref.outputs == axis.outputs && ref.counterBackend == axis.counterBackend &&
            ref.leaseTimeoutUs == axis.leaseTimeoutUs && ref.maxSafetyAgeUs == axis.maxSafetyAgeUs &&
            sameWheel(a->board, axis, i)) return a;
    }
    return nullptr;
}
#endif
MotionPower* reviewedChassisPower(const RobotMotionBoard& board, RobotMotionAuthority& authority) {
    auto* adapter = reviewedGroup.load();
    return adapter && &authority == adapter && &board == &adapter->board ? adapter->watchdog() : nullptr;
}

bool registerRobotChassisHardware(const MotionChassisHardware& h, MotionInterlock& device) {
    auto& state = startup();
    std::lock_guard<std::mutex> lock(state.registration);
    if (!state.acceptRegistration(h.board && h.authority && h.interlockId, "MOTION_BOARD_REJECTED")) return false;
    state.chassis = &h;
    state.contacts = h.contacts;
    state.peripheralVersion = h.board->peripheralVersion;
    state.device = &device;
    state.mode = "chassis";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (h.jogOnly) state.mode = "jog";
#endif
    return true;
}
#endif

bool startMotionStartup(AuthManager& sessions) {
    auto& s = startup();
    std::lock_guard<std::mutex> lock(s.registration);
    if (s.sealed) {
        withdrawAdmission();
        s.reason = "MOTION_REVIEW_REQUIRED";
        s.pending = false;
        return false;
    }
    s.sealed = true;
    s.sessions = &sessions;
    // The compiled controller describes resources only. It carries no proof
    // of an attached drive board, its load, watchdog or measured calibration.
    s.controller = &getCompiledBoardProfile();
    if (s.controller->id != BoardProfileId::ESP32_S3_GENERIC) s.reason = "MOTION_CONTROLLER_UNSUPPORTED";
    else if (!s.reason && !s.device) s.reason = "MOTION_BOARD_REQUIRED";
    s.pending = !s.reason;
    s.checks.boardRegistered = s.pending;
    return s.pending;
}

void pollMotionStartup(bool allowed, bool auxiliaryRegistered) {
    auto& s = startup();
    if (!s.pending) return;
    s.pending = false;
    if (!allowed) {
        s.reason = "ROBOT_NOT_ADMITTED";
        return;
    }
    if (s.contacts) {
        auto& monitor = s.monitored.emplace(*s.device, *s.contacts, s.peripheralVersion);
        if (!monitor.review()) {
            s.reason = "MOTION_CONTACT_REVIEW_REQUIRED";
            return;
        }
        s.device = &monitor;
    }
#if FASTBEE_ENABLE_PID_CONTROL
    if (s.pid) {
        s.reason = bindPid(*s.pid, s.axis.emplace(*s.pid, *s.device), s.checks);
        return;
    }
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    if (s.chassis)
        s.reason = bindChassis(*s.chassis, s.group.emplace(*s.chassis, *s.device, *s.sessions), s.checks,
                               auxiliaryRegistered);
#else
    (void)auxiliaryRegistered;
#endif
}

void motionStartupStatus(JsonObject out) {
    auto& s = startup();
    std::lock_guard<std::mutex> lock(s.registration);
    if (!s.sealed) return;
    auto status = out["motionStartup"].to<JsonObject>();
    if (s.controller) status["controller"] = s.controller->key;
    status["capacityProfile"] = FASTBEE_ROBOT_PROFILE;
    status["boardRegistered"] = s.checks.boardRegistered;
    status["calibrationReviewed"] = s.checks.calibrationReviewed;
    status["interlockObserved"] = s.checks.interlockObserved;
    status["profile"] = s.mode ? s.mode : "none";
    status["pending"] = s.pending;
    // The live axis/group fields, not this boot receipt, report current state.
    status["reviewAccepted"] = s.checks.boardRegistered && !s.pending && !s.reason;
    if (s.reason) status["reason"] = s.reason;
}

void shutdownMotionStartup() {
    auto& s = startup();
    std::lock_guard<std::mutex> lock(s.registration);
    withdrawAdmission();
    s.sealed = true;
    s.pending = false;
    s.reason = "MOTION_REVIEW_REQUIRED";
}
}  // namespace FastBee::Robot
#endif
