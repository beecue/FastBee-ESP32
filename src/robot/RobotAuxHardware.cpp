#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAuxHardware.h"
#include "robot/RobotAuxYahboom.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/RobotSensors.h"
#endif
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotMotion.h"
#include "core/AsyncExecTypes.h"
#include "core/BoardProfile.h"
#include "core/PeripheralManager.h"
#include "core/SensorConfigEpoch.h"
#include "security/AuthManager.h"
#include <WiFi.h>
#include <esp_timer.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <optional>

namespace FastBee::Robot {
namespace {
using Use = RobotAuxUse;
using Wiring = RobotAuxHardware;
using PM = PeripheralManager;
using Result = OrdinaryControlResult;
namespace OC = OrdinaryControl;

uint64_t nowUs() {
    const auto stamp = esp_timer_get_time();
    return stamp > 0 ? uint64_t(stamp) : 0;
}

bool fresh(const Wiring& h, const RobotAuxObservation& s) {
    const auto now = nowUs();
    return s.verified && s.approval == h.approval && s.revision == h.board.revision &&
           s.stampUs && s.stampUs <= now && now - s.stampUs < h.maxSafetyAgeUs;
}

// The browser fetches this module's exact approved image endpoint.
// Never discover a module by scanning a subnet.
template <typename Address>
uint32_t ipv4(const Address& ip) {
    return (uint32_t(ip[0]) << 24) | (uint32_t(ip[1]) << 16) | (uint32_t(ip[2]) << 8) | ip[3];
}

bool paired(const Wiring& h, const RobotAuxObservation& s) {
    if (!h.videoModule || s.videoModule != h.videoModule || WiFi.status() != WL_CONNECTED ||
        s.moduleProfile != h.board.video ||
        (h.board.video != RobotAuxVideo::Jpeg &&
         (!s.staStreamVerified || ipv4(s.moduleStaIp) != ipv4(h.board.cameraIp) || !s.moduleStampUs ||
          s.moduleStampUs > s.stampUs || nowUs() - s.moduleStampUs >= h.maxSafetyAgeUs)) ||
        WiFi.getMode() != WIFI_MODE_STA) return false;
    const auto station = WiFi.localIP(), subnet = WiFi.subnetMask(), gateway = WiFi.gatewayIP();
    if (station.type() != IPv4 || subnet.type() != IPv4) return false;
    const uint32_t local = ipv4(station), mask = ipv4(subnet), hosts = ~mask;
    const uint32_t peer = ipv4(h.board.cameraIp);
    return local && mask && hosts >= 3 && !(hosts & (hosts + 1)) && peer != local &&
           peer != ipv4(gateway) && !((peer ^ local) & mask) && (peer & hosts) && (peer & hosts) != hosts;
}

bool configuration(PM& pm, const Wiring& h) {
    return !pm.configurationImportPending() && pm.getConfigurationReviewVersion() == h.peripheralVersion;
}

bool operational(const PeripheralRuntimeState* state) {
    return state && !state->memorySuspended && !state->memoryCleanupPending &&
           (state->status == PeripheralStatus::PERIPHERAL_INITIALIZED ||
            state->status == PeripheralStatus::PERIPHERAL_RUNNING);
}

int angle(const RobotAuxServo& servo, const RobotAuxAxis& limits, int16_t degrees) {
    return int(servo.centerDeg) + servo.sign * (int(degrees) - limits.centerDeg);
}

bool local(const PeripheralConfig* c, PeripheralType type) {
    return c && c->enabled && c->type == type && c->pinCount == 1 &&
           !c->isModbusPeripheral() && !c->isExpanderChannel();
}

bool servoValid(const PeripheralConfig* c, const RobotAuxServo& servo, const RobotAuxAxis& limits) {
    if (!local(c, PeripheralType::PWM_SERVO) || !isServoConfigValid(*c) ||
        (servo.sign != 1 && servo.sign != -1)) return false;
    const auto& p = c->params.servo;
    const int a = angle(servo, limits, limits.minDeg), b = angle(servo, limits, limits.maxDeg);
    if (!p.releaseAfterMove || p.initialAngle != servo.centerDeg ||
        a < p.minAngle || a > p.maxAngle || b < p.minAngle || b > p.maxAngle) return false;
    using Port = RobotAuxServoPort;
    if (servo.port == Port::Custom) return true;
    if (servo.port != Port::YahboomS1 && servo.port != Port::YahboomS2) return false;
    using Ref = Yahboom::FourMotorReference;
    const auto& range = servo.port == Port::YahboomS1 ? Ref::s1Command : Ref::s2Command;
    if (p.frequency != Ref::servoHz || limits.minDeg < range.minDeg || limits.maxDeg > range.maxDeg ||
        limits.centerDeg != range.centerDeg) return false;

    // The measured installation may narrow the range. Independently check
    // the entire monotonic PM mapping including inversion and LEDC rounding.
    const auto duty = [&](int logical) {
        const auto pulse = servoAngleToPulseUs(logical, p.minAngle, p.maxAngle,
                                              p.minPulse, p.maxPulse, p.inverted);
        return servoPulseUsToDuty(pulse, p.frequency, p.pwmResolution, p.minPulse, p.maxPulse);
    };
    const uint32_t first = duty(a), rest = duty(servo.centerDeg), last = duty(b);
    if (!((first < rest && rest < last) || (last < rest && rest < first))) return false;
    const uint64_t scale = (1ULL << p.pwmResolution) * p.frequency;
    return uint64_t(first < last ? first : last) * 1000000 >= scale * Ref::pulseUs(range.minDeg) &&
           uint64_t(first > last ? first : last) * 1000000 <= scale * Ref::pulseUs(range.maxDeg);
}

bool targets(PM& pm, const Wiring& h, const String& pan, const String& tilt, const String& horn,
             const String& cameraUart, bool viewing) {
    if (!configuration(pm, h)) return false;
    const auto& b = h.board;
    const auto* x = b.gimbalMs ? pm.getPeripheral(pan) : nullptr;
    const auto* y = b.gimbalMs ? pm.getPeripheral(tilt) : nullptr;
    const auto* z = b.beepMs ? pm.getPeripheral(horn) : nullptr;
    if (b.gimbalMs && (!servoValid(x, h.pan, b.pan) || !servoValid(y, h.tilt, b.tilt) ||
        x->getPrimaryPin() == y->getPrimaryPin() ||
        x->params.servo.pwmChannel == y->params.servo.pwmChannel)) return false;
    if (b.beepMs) {
        if (!local(z, PeripheralType::GPIO_DIGITAL_OUTPUT) || z->params.gpio.passive ||
            z->params.gpio.initialState != (h.hornOn ? GPIOState::STATE_LOW : GPIOState::STATE_HIGH) ||
            (x && (x->getPrimaryPin() == z->getPrimaryPin() || y->getPrimaryPin() == z->getPrimaryPin())))
            return false;
    }
    if (cameraUart.length()) {
        // The photographs identify two signal wires but not their direction.
        // Use the existing reviewed footprint regardless of pin order. A
        // UART offline condition only removes video, not local motion.
        const auto* port = pm.getPeripheral(cameraUart);
        if (!port || port->id != cameraUart || !port->enabled || port->type != PeripheralType::UART ||
            port->pinCount != 2 || port->pins[0] == port->pins[1] || port->pins[0] == UINT8_MAX ||
            port->pins[1] == UINT8_MAX || port->isModbusPeripheral() || port->isExpanderChannel() ||
            (x && (port->usesPin(x->getPrimaryPin()) || port->usesPin(y->getPrimaryPin()))) ||
            (z && port->usesPin(z->getPrimaryPin()))) return false;
        if (viewing) {
            const auto* live = pm.getRuntimeState(cameraUart);
            if (!operational(live) || !live->state.comm.isConnected) return false;
        }
    }
    return true;
}

bool idle(PM& pm, const String& id) {
    Result r;
    return pm.getOrdinaryControlSnapshot(id, r) && r.phase == OC::Phase::Idle &&
           r.cleanupConfirmed && r.reason && !std::strcmp(r.reason, "CONTROL_STATUS");
}

bool validId(const char (&id)[41]) {
    return id[0] && !id[40];
}

bool review(const Wiring& h, const RobotConfig& config) {
    const auto& b = h.board;
    if (h.controller != RobotAuxController::ReviewedS3 ||
        ((b.beepMs || b.gimbalMs || b.wheelCount) && !h.interlockId) ||
        !h.approval || !h.peripheralVersion || !h.maxSafetyAgeUs || h.maxSafetyAgeUs > 1000000 ||
        getCompiledBoardProfile().id != BoardProfileId::ESP32_S3_GENERIC ||
        h.capacityProfile != FASTBEE_ROBOT_PROFILE || !b.revision || b.revision != config.revision ||
        bool(b.cameraPort) != bool(h.videoModule)) return false;
    // PM releases a releaseAfterMove servo at 500 ms. Do not accept a
    // commissioning profile which promises a longer driven interval.
    if (b.gimbalMs && (b.gimbalMs > 500 || !validId(h.pan.id) || !validId(h.tilt.id) ||
        !std::strcmp(h.pan.id, h.tilt.id))) return false;
    using Port = RobotAuxServoPort;
    if (b.gimbalMs && !(h.pan.port == Port::Custom && h.tilt.port == Port::Custom) &&
        !(h.pan.port == Port::YahboomS1 && h.tilt.port == Port::YahboomS2)) return false;
    if (b.beepMs && (!validId(h.hornId) || (h.hornOn != 0 && h.hornOn != 1))) return false;
    if (h.cameraUartId[0] && (!validId(h.cameraUartId) || !Yahboom::matchesStream(b))) return false;
    if (b.video == RobotAuxVideo::YahboomStream && !h.cameraFirmware.valid()) return false;
    if (!b.wheelCount) return true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (!h.axisAuthority || b.wheelCount != config.drive.wheelCount ||
        (b.wheelCount != 2 && b.wheelCount != 4) || config.drive.model[5] ||
        std::strcmp(config.drive.model, b.wheelCount == 2 ? "diff2" : "diff4")) return false;
    for (uint8_t i = 0; i < b.wheelCount; ++i) {
        const auto* axis = h.wheels[i];
        const auto& wheel = config.drive.wheels[i];
        if (!axis || axis->kind != RobotAxisKind::Speed || !axis->revision || !axis->outputs ||
            !axis->counterBackend || axis->peripheralVersion != h.peripheralVersion ||
            axis->capacityProfile != h.capacityProfile || axis->ruleEpoch || axis->ruleRevision ||
            axis->output[31] || axis->source[31] || wheel.motor[31] || wheel.encoder[31] ||
            !wheel.motor[0] || !wheel.encoder[0] || std::strcmp(axis->output, wheel.motor) ||
            std::strcmp(axis->source, wheel.encoder) || !axis->speed.closedLoop ||
            axis->speed.layout.count != 1 || axis->speed.layout.differential ||
            !axis->outputDeadlineUs || axis->outputDeadlineUs > axis->commandTimeoutUs ||
            axis->commandTimeoutUs > 1000U * b.jogPulseMs ||
            axis->leaseTimeoutUs != 1000U * b.jogLeaseMs) return false;
        const auto& motor = axis->speed.layout.wheel[0];
        if (!std::isfinite(motor.maxRpm) || motor.maxRpm < b.jogMilliRpm / 1000.0f ||
            wheel.reversed != ((motor.driveSign < 0) != axis->motor.reversed)) return false;
        for (uint8_t j = 0; j < i; ++j) {
            const auto* prior = h.wheels[j];
            if (prior->motorSlot == axis->motorSlot || prior->counterSlot == axis->counterSlot ||
                !std::strcmp(prior->output, axis->output) || !std::strcmp(prior->source, axis->source))
                return false;
        }
    }
    return true;
#else
    return false;
#endif
}

class Managed final : public RobotAuxAuthority {
public:
    Managed(const Wiring& hardware, AuthManager& auth, RobotAuxInterlock& safety)
        : h(hardware), sessions(auth), interlock(safety),
          pan(h.board.gimbalMs ? h.pan.id : ""), tilt(h.board.gimbalMs ? h.tilt.id : ""),
          horn(h.board.beepMs ? h.hornId : ""), cameraUart(h.cameraUartId),
          cameraModule(h.videoModule), cameraFirmware(h.cameraFirmware),
          cameraAddress(ipv4(h.board.cameraIp)), cameraProfile(h.board.video) {}

    bool reviewInstances(std::optional<Use> requested = std::nullopt) const {
        if ((h.board.gimbalMs && (pan != h.pan.id || tilt != h.tilt.id)) ||
            (h.board.beepMs && horn != h.hornId) || cameraUart != h.cameraUartId) return false;
        auto& pm = PM::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked() || !targets(pm, h, pan, tilt, horn, cameraUart, requested == Use::Video))
            return false;
        return !requested || outputsReady(pm, *requested, !issued);
    }

    bool sessionActive(uint64_t actor) const override {
        return actor && sessions.isSessionActorActive(actor);
    }

    bool ready(Use use, uint32_t revision) const override {
        if (cut.load() || revision != h.board.revision) return false;
        const auto s = interlock.observe(h, use);
        if (!fresh(h, s) || !s.authorized || !reviewInstances(use)) return false;
        if (use == Use::Video) {
            // Never adopt a changed profile or a newly reported image as
            // the reviewed one. Keep independent actuators out of this gate.
            if (cameraProfile != h.board.video || cameraModule != h.videoModule ||
                cameraAddress != ipv4(h.board.cameraIp)) return false;
            if (cameraProfile == RobotAuxVideo::YahboomStream &&
                (!Yahboom::matchesStream(h.board) || !s.staCorsVerified || !cameraFirmware.matches(h.cameraFirmware) ||
                 !cameraFirmware.matches(s.moduleFirmware))) return false;
            return paired(h, s);
        }
        if (!gateCurrent(s, use)) return false;
        if (use != Use::Jog) return true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (bound.load()) return s.jogApproval == lastApproval && axisCurrent();
        return s.stopped && s.inhibited && s.jogApproval && s.jogApproval > lastApproval;
#else
        return false;
#endif
    }

    bool gimbal(uint64_t actor, uint64_t generation, int16_t x, int16_t y, uint16_t ms) override {
        use = Use::Gimbal;
        auto& pm = PM::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked() || !idle(pm, pan) || !idle(pm, tilt) || !outputsReady(pm, Use::Gimbal, true) ||
            !begin(pm, Use::Gimbal, actor, generation, ms)) return false;
        Result a, b;
        return pm.writeServoAngle(pan, angle(h.pan, h.board.pan, x), &context, &a) && accepted(a) &&
               canCommit(Use::Gimbal, actor, generation) &&
               pm.writeServoAngle(tilt, angle(h.tilt, h.board.tilt, y), &context, &b) && accepted(b);
    }

    bool beep(uint64_t actor, uint64_t generation, uint16_t ms) override {
        use = Use::Beep;
        auto& pm = PM::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked() || !idle(pm, horn) || !outputsReady(pm, Use::Beep, true) ||
            !begin(pm, Use::Beep, actor, generation, ms)) return false;
        Result r;
        const bool written = pm.submitOrdinaryDigital(horn, level(true), 0, context, r);
        hornAttempted = r.attempted;
        return written && accepted(r);
    }

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    bool rosPulse(uint64_t actor, uint64_t generation, RobotRosPulse channel, int16_t value, uint16_t ms) override {
        const bool beep = channel == RobotRosPulse::Beep;
        use = beep ? Use::Beep : Use::Gimbal;
        auto& pm = PM::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked() || !outputsReady(pm, use, true) ||
            (beep ? !idle(pm, horn) : (!idle(pm, pan) || !idle(pm, tilt))) ||
            !begin(pm, use, actor, generation, ms, true)) return false;
        Result r;
        if (beep) {
            const bool written = pm.submitOrdinaryDigital(horn, level(true), 0, context, r);
            hornAttempted = r.attempted;
            return written && accepted(r);
        }
        // Do not synthesize a second angle or move the other servo.
        const bool x = channel == RobotRosPulse::Pan;
        const auto position = x ? angle(h.pan, h.board.pan, value) : angle(h.tilt, h.board.tilt, value);
        return pm.writeServoAngle(x ? pan : tilt, position, &context, &r) && accepted(r);
    }
#endif

    bool reserveJog(uint64_t actor, uint64_t generation, uint8_t wheel, uint16_t leaseMs) override {
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        use = Use::Jog;
        if (wheel >= h.board.wheelCount || leaseMs != h.board.jogLeaseMs ||
            robotMotionBusy() || robotAxesBusy() || !sessionActive(actor) || cut.load()) return false;
        const auto s = interlock.observe(h, Use::Jog);
        if (!fresh(h, s) || !s.authorized || !s.stopped || !s.inhibited ||
            !gateCurrent(s, Use::Jog) || s.jogApproval <= lastApproval) return false;
        // One boot-lifetime storage slot. RT holds its address through worker
        // retirement. Never mutate the reviewed wheel template or reuse approval.
        axis = *h.wheels[wheel];
        axis.approval = lastApproval = s.jogApproval;
        axis.permit = {{OC::Source::Http, actor}, s.jogApproval, generation};
        selected = wheel;
        sequence = 0;
        const auto stamp = nowUs();
        if (!stamp) return false;
        reservedUntil = stamp + uint64_t(leaseMs) * 1000;
        lending.store(true);
        if (cut.load() || bindRobotAxis(axis, *h.axisAuthority)) return false;
        bound.store(true);
        if (cut.load()) {
            revokeRobotAxes();
            return false;
        }
        return axisCurrent();
#else
        (void)actor; (void)generation; (void)wheel; (void)leaseMs;
        return false;
#endif
    }

    bool jog(uint64_t actor, uint64_t generation, uint8_t wheel, int16_t rpm, uint16_t ms) override {
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        const auto stamp = nowUs();
        if (!stamp || stamp >= reservedUntil || !ms || ms > h.board.jogPulseMs ||
            (rpm != h.board.jogMilliRpm && rpm != -int(h.board.jogMilliRpm)) ||
            wheel != selected || actor != axis.permit.actor.identity || generation != axis.permit.generation ||
            !sessionActive(actor) || !ready(Use::Jog, h.board.revision) || !axisCurrent() ||
            robotMotionBusy() || sequence == UINT64_MAX) return false;
        const uint32_t pulseUs = uint32_t(ms) * 1000;
        const uint64_t expiry = stamp + (pulseUs < axis.outputDeadlineUs ? pulseUs : axis.outputDeadlineUs);
        const auto deadline = expiry < reservedUntil ? expiry : reservedUntil;
        if ((sequence && nowUs() >= until) || !armGate(Use::Jog, actor, generation, deadline) ||
            !ready(Use::Jog, h.board.revision) || robotMotionBusy() ||
            !sessionActive(actor) || cut.load() || nowUs() >= deadline) return false;
        return !submitRobotAxisTarget(axis, *h.axisAuthority, ++sequence, stamp, rpm / 1000.0f) &&
               !cut.load() && nowUs() < until;
#else
        (void)actor; (void)generation; (void)wheel; (void)rpm; (void)ms;
        return false;
#endif
    }

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    bool ownsAxis(const RobotAxisBoard& b, const RobotAxisAuthority& authority) const override {
        return lending.load() && !cut.load() && &b == &axis && &authority == h.axisAuthority;
    }

    bool axisCurrent() const override {
        const auto now = nowUs();
        return bound.load() && !cut.load() && now && now < reservedUntil && (!sequence || now < until) &&
               robotAxisBindingCurrent(axis.revision, axis.approval);
    }
#endif

    // May race the synchronous writers. Never take PM, call a driver or
    // inspect the transaction state on the dominant inhibit path.
    void inhibit() override {
        cut.store(true);
        interlock.trip();
        trippedAt = nowUs();
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (bound.load()) revokeRobotAxes();
#endif
    }

    bool finishStop() override {
        if (!cut.load() || !trippedAt) return false;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (lending.load()) {
            if (robotAxesBusy()) return false;
            bound.store(false);
            lending.store(false);
        }
#endif
        if (context.request.operation && !retire()) return false;
        const auto s = interlock.observe(h, use);
        if (!fresh(h, s) || s.gate.stampUs <= trippedAt || !safeOff(s) || !s.stopped) return false;
        // Keep checking quiet outputs while waiting for independent feedback.
        // The finished flag prevents a second retirement or mute command.
        context = {};
        finished = hornAttempted = muted = false;
        issued = until = armedActor = armedGeneration = 0;
        cut.store(false);
        return true;
    }

    bool confirmJogReset(uint64_t emergencyAtUs) override {
        const auto s = interlock.observe(h, Use::Jog);
        return !cut.load() && !robotMotionBusy() && !robotAxesBusy() &&
               fresh(h, s) && safeOff(s) && gateCurrent(s, Use::Jog) && s.stopped && s.authorized &&
               s.gate.localResetUs > emergencyAtUs && s.gate.localResetUs > trippedAt &&
               s.gate.localResetUs <= s.gate.stampUs && nowUs() - s.gate.localResetUs < h.maxSafetyAgeUs &&
               interlock.confirmJogReset();
    }

    const Wiring& h;
    AuthManager& sessions;
    RobotAuxInterlock& interlock;

private:
    const String pan, tilt, horn, cameraUart;
    const uint64_t cameraModule;
    const RobotAuxCameraFirmware cameraFirmware;
    const uint32_t cameraAddress;
    const RobotAuxVideo cameraProfile;
    std::atomic<bool> cut{false};
    uint64_t trippedAt = 0;
    Use use = Use::Jog;
    OrdinaryControlContext context{};
    bool hornAttempted = false, muted = false;
    bool finished = false;
    uint64_t issued = 0, until = 0, armedActor = 0, armedGeneration = 0;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    RobotAxisBoard axis{};
    std::atomic<bool> lending{false}, bound{false};
    uint64_t lastApproval = 0, reservedUntil = 0, sequence = 0;
    uint8_t selected = 0;
#endif

    bool gateSample(const RobotAuxObservation& s) const {
        const auto& g = s.gate;
        const auto now = nowUs();
        return g.valid && g.interlockId == h.interlockId && g.stampUs && g.stampUs <= s.stampUs &&
               g.stampUs <= now && now - g.stampUs < h.maxSafetyAgeUs;
    }

    bool safeOff(const RobotAuxObservation& s) const {
        return gateSample(s) && s.inhibited && !s.gate.armed;
    }

    bool gateCurrent(const RobotAuxObservation& s, Use kind) const {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!robotBatteryMotionAllowed()) return false;
#endif
        const auto& g = s.gate;
        if (!s.interlocksOk || !g.watchdogHealthy || !g.emergencyReleased) return false;
        if (!issued) return safeOff(s);
        return gateSample(s) && g.armed && !s.inhibited &&
               g.use == kind && kind == use && g.actor == armedActor && g.generation == armedGeneration &&
               g.deadlineUs == until && g.stampUs > issued && nowUs() < until;
    }

    bool armGate(Use kind, uint64_t actor, uint64_t generation, uint64_t deadline) {
        const auto stamp = nowUs();
        if (!actor || !generation || !stamp || stamp >= deadline || cut.load() ||
            (issued && (stamp >= until || deadline <= until)) ||
            !interlock.arm(kind, actor, generation, deadline)) return false;
        issued = stamp;
        until = deadline;
        armedActor = actor;
        armedGeneration = generation;
        // Both callers re-read the independent feedback via ready() before
        // submitting any command. A trip racing arm() always wins.
        return !cut.load() && nowUs() < deadline;
    }

    bool canCommit(Use kind, uint64_t actor, uint64_t generation, bool ros = false) const {
        const auto now = nowUs();
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        if (ros) return now && now < until && ready(kind, h.board.revision) &&
            robotRosMotionCurrent(actor, generation) && !cut.load() && nowUs() < until;
#else
        (void)ros;
#endif
        return now && now < until && sessionActive(actor) && robotMotionAuxCurrent(actor, generation) &&
               ready(kind, h.board.revision) && !cut.load();
    }

    bool begin(PM& pm, Use kind, uint64_t actor, uint64_t generation, uint16_t ms, bool ros = false) {
        const auto s = interlock.observe(h, kind);
        if (!fresh(h, s) || !safeOff(s) || !gateCurrent(s, kind) || !s.authorized) return false;
        const auto stamp = nowUs();
        until = stamp + uint64_t(ms) * 1000;
        if (!stamp || !canCommit(kind, actor, generation, ros)) return false;
        // Keep this exact invocation active until cleanup. The additional
        // grace is for retiring the PM lease, never for keeping power on.
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        const auto source = ros ? OC::Source::Ros : OC::Source::Http;
#else
        constexpr auto source = OC::Source::Http;
#endif
        if (!pm.beginOrdinaryControl(source, actor, ros ? 0 : ms + 1000U, false, 0, "",
                                    SensorConfigEpoch::current(), {}, context)) return false;
        return outputsReady(pm, kind, true) && armGate(kind, actor, generation, until) &&
               canCommit(kind, actor, generation, ros);
    }

    bool accepted(const Result& r) const {
        return r.evaluated && r.accepted && r.attemptKnown && r.attempted && r.generation &&
               r.operation == context.request.operation && OC::sameActor(r.actor, context.request.actor) &&
               r.phase == OC::Phase::Executing && !cut.load() && nowUs() < until;
    }

    DigitalOutputCommand level(bool on) const {
        return on == bool(h.hornOn) ? DigitalOutputCommand::High : DigitalOutputCommand::Low;
    }

    bool silent(PM& pm) const {
        return pm.readPin(horn) == (h.hornOn ? GPIOState::STATE_LOW : GPIOState::STATE_HIGH);
    }

    // Called under the PM lock. An idle lease can coexist with an initial
    // servo pulse. Require quiet outputs before arming and after retirement,
    // but allow our own signal between the first write and the trip.
    bool outputsReady(PM& pm, Use kind, bool quiet) const {
        if (kind == Use::Beep)
            return operational(pm.getRuntimeState(horn)) && (!quiet || silent(pm));
        if (kind != Use::Gimbal) return true;
        const auto* x = pm.getRuntimeState(pan);
        const auto* y = pm.getRuntimeState(tilt);
        return operational(x) && operational(y) &&
               (!quiet || (!x->state.servo.signalAttached && !y->state.servo.signalAttached));
    }

    bool retire() {
        auto& pm = PM::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        if (!lock.isLocked()) return false;
        if (!finished) {
            // Retiring an ordinary digital invocation does not change the
            // physical level. Never issue a new operation to replace a new owner.
            if (hornAttempted && configuration(pm, h)) {
                Result r;
                if (pm.getOrdinaryControlSnapshot(horn, r) && r.phase == OC::Phase::Executing &&
                    OC::sameActor(r.actor, context.request.actor) && r.operation == context.request.operation) {
                    muted = pm.submitOrdinaryDigital(horn, level(false), 0, context, r) &&
                            r.evaluated && r.attemptKnown && r.attempted && r.accepted &&
                            r.operation == context.request.operation && OC::sameActor(r.actor, context.request.actor);
                }
            }
            pm.finishOrdinaryControl(context, true);
            finished = true;
        }
        if (!configuration(pm, h) || !outputsReady(pm, use, true)) return false;
        if (use == Use::Beep) {
            if (!idle(pm, horn) || (hornAttempted && !muted)) return false;
        } else if (!idle(pm, pan) || !idle(pm, tilt)) return false;
        return true;
    }
};

std::optional<Managed>& instance() {
    static std::optional<Managed> installed;
    return installed;
}
}  // namespace

const char* bindManagedRobotAux(const Wiring& h, const RobotConfig& config,
                                AuthManager& sessions, RobotAuxInterlock& interlock) {
    auto& installed = instance();
    if (installed) return "AUX_ALREADY_BOUND";
    // Even the matching N4R2 development capacity carries no reviewed
    // PCB revision or independent inhibit circuit.
    if (h.controller == RobotAuxController::YahboomMicroRosN4R2)
        return "AUX_YAHBOOM_N4R2_UNVERIFIED";
    if (!review(h, config)) return "AUX_HARDWARE_MISMATCH";
    auto& adapter = installed.emplace(h, sessions, interlock);
    const char* error = adapter.reviewInstances() ? bindRobotAux(h.board, adapter) : "AUX_INSTANCE_MISMATCH";
    if (error) installed.reset();
    return error;
}

bool resetManagedRobotJog(RobotAuxInterlock& interlock) {
    auto& installed = instance();
    return installed && &installed->interlock == &interlock && resetRobotAuxJogEmergency(*installed);
}
}  // namespace FastBee::Robot
#endif
