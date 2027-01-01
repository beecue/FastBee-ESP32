#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAux.h"
#include "robot/RobotAuxYahboom.h"
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotMotion.h"
#include "core/AsyncExecTypes.h"
#include <Arduino.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace FastBee::Robot {
namespace {
using Use = RobotAuxUse;
constexpr uint32_t MaxAgeMs = 180;
constexpr uint32_t BeepGapMs = 1000;
constexpr uint64_t MaxJsGeneration = 9007199254740991ULL;

struct State {
    const RobotAuxBoard* board = nullptr;
    RobotAuxAuthority* authority = nullptr;
    std::mutex mutex;
    std::atomic<bool> allowed{false};
    std::atomic<bool> invalidated{false};
    std::atomic<uint32_t> jogEmergency{0};
    Use use = Use::Jog;
    uint64_t actor = 0;
    uint64_t generation = 0;
    uint32_t started = 0;
    uint32_t pulse = 0;
    uint32_t sequence = 0;
    uint32_t jogSerial = 0;
    uint32_t lastBeep = 0;
    bool beepSent = false;
    uint8_t wheel = 0;
    int8_t direction = 0;
};
State state;

// The independent stop path never waits on the command mutex or a motor write.
// Never invoke board callbacks inside a critical section.
struct Gate {
    uint64_t actor = 0;
    uint64_t generation = 0;
    uint32_t epoch = 0;
    bool jog = false;
    bool stopping = false;
    bool inhibited = false;
    bool ros = false;
};
portMUX_TYPE gateLock = portMUX_INITIALIZER_UNLOCKED;
Gate gate;
uint64_t jogEmergencyAtUs = 0;  // guarded by gateLock, survives actuator cleanup

Gate snapshot() {
    portENTER_CRITICAL(&gateLock);
    const Gate copy = gate;
    portEXIT_CRITICAL(&gateLock);
    return copy;
}

bool stop(uint64_t actor = 0, uint64_t generation = 0, bool ros = false) {
    portENTER_CRITICAL(&gateLock);
    // An emergency or revocation may arrive while a new owner is being
    // checked, before an active actuator exists to inhibit.
    if (!actor) ++gate.epoch;
    const bool matches = gate.actor && (!actor ||
        ((ros ? gate.ros : gate.jog) && actor == gate.actor && generation == gate.generation));
    const bool begin = matches && !gate.stopping;
    if (begin) gate.stopping = true;
    portEXIT_CRITICAL(&gateLock);
    if (begin) {
        state.authority->inhibit();
        portENTER_CRITICAL(&gateLock);
        gate.inhibited = true;
        portEXIT_CRITICAL(&gateLock);
    }
    return matches;
}

bool action(JsonObjectConst body, const char* name) {
    const auto value = body["action"].as<JsonString>();
    return value.c_str() && value.size() == std::strlen(name) && !std::strcmp(value.c_str(), name);
}

bool validAxis(const RobotAuxAxis& a) {
    return a.minDeg < a.centerDeg && a.centerDeg < a.maxDeg;
}

bool camera(const RobotAuxBoard& b) {
    const auto* ip = b.cameraIp;
    if (!(ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
          (ip[0] == 192 && ip[1] == 168)) || ip[3] == 255 || !ip[3]) return false;
    if (b.video != RobotAuxVideo::Jpeg) return Yahboom::matchesStream(b);
    if (!b.cameraPort || b.jpegPath[0] != '/' || !b.jpegPath[1]) return false;
    for (size_t i = 1; i < sizeof(b.jpegPath); ++i) {
        const char c = b.jpegPath[i];
        if (!c) return b.jpegPath[i - 1] != '/';
        if (c == '.' && (b.jpegPath[i - 1] == '.' || b.jpegPath[i - 1] == '/')) return false;
        if (c == '/' && b.jpegPath[i - 1] == '/') return false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' || c == '.')) return false;
    }
    return false;
}

bool ready(Use use) {
    return state.allowed.load() && !state.invalidated.load() && (use != Use::Jog || !state.jogEmergency.load()) &&
           state.authority->ready(use, state.board->revision);
}

bool axisAvailable() {
    if (!robotAxesBusy()) return true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    const Gate active = snapshot();
    return active.jog && !active.stopping && state.authority->axisCurrent();
#else
    return false;
#endif
}

bool current(uint32_t now) {
    const auto& b = *state.board;
    if (!ready(state.use)) return false;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (snapshot().ros)
        return now - state.started < (state.use == Use::Beep ? b.beepMs : b.gimbalMs) &&
               robotRosMotionCurrent(state.actor, state.generation);
#endif
    if (!state.authority->sessionActive(state.actor)) return false;
    if (state.use == Use::Jog) {
        return now - state.started < b.jogLeaseMs &&
            (!state.direction || now - state.pulse < b.jogPulseMs) &&
            axisAvailable() && !robotMotionBusy();
    }
    const uint16_t limit = state.use == Use::Beep ? b.beepMs : b.gimbalMs;
    return now - state.started < limit && robotMotionAuxCurrent(state.actor, state.generation);
}

bool claim(Use use, uint64_t actor, uint64_t generation, uint32_t now, uint32_t epoch, bool ros = false) {
    portENTER_CRITICAL(&gateLock);
    const bool acquired = gate.epoch == epoch && !gate.actor;
    if (acquired) gate = {actor, generation, epoch, use == Use::Jog, false, false, ros};
    portEXIT_CRITICAL(&gateLock);
    if (!acquired) return false;
    state.use = use;
    state.actor = actor;
    state.generation = generation;
    state.started = now;
    state.sequence = 0;
    state.direction = 0;
    return true;
}

const char* committed(bool ok) {
    if (ok && current(millis()) && !snapshot().stopping) return nullptr;
    stop();
    return "AUX_OUTPUT_UNCONFIRMED";
}

const char* handle(JsonObjectConst body, JsonObject out, uint32_t received, uint64_t actor) {
    if (!actor || !state.board) return "AUX_NOT_AUTHORIZED";
    const bool acquire = action(body, "jogAcquire");
    const bool jog = action(body, "jog");
    const auto generation = body["generation"].as<uint64_t>();
    const auto sequence = body["sequence"].as<uint32_t>();
    if (!acquire && (!body["generation"].is<uint64_t>() || !generation || generation > MaxJsGeneration ||
        !body["sequence"].is<uint32_t>() || !sequence)) {
        if (jog && generation) stop(actor, generation);
        return "AUX_SEQUENCE_INVALID";
    }
    if (action(body, "jogStop")) {
        if (body.size() != 3 || !stop(actor, generation)) return "JOG_NOT_OWNER";
        return nullptr;
    }
    const auto& b = *state.board;
    std::unique_lock<std::mutex> lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return "AUX_BUSY";
    const Gate active = snapshot();
    const uint32_t now = millis();
    if (now - received >= MaxAgeMs || !state.allowed.load() ||
        !state.authority->sessionActive(actor)) {
        if (jog) stop(actor, generation);
        return "AUX_NOT_AUTHORIZED";
    }
    if (active.stopping) return "AUX_CLEANUP_PENDING";
    if (jog) {
        if (!active.jog || active.generation != generation || active.actor != actor) return "JOG_NOT_OWNER";
        const int8_t sign = body["direction"].as<int8_t>();
        if (body.size() != 4 || !body["direction"].is<int8_t>() || (sign != 1 && sign != -1) ||
            (state.direction && state.direction != sign) || sequence <= state.sequence ||
            !current(now) || now - received >= b.jogPulseMs || snapshot().stopping) {
            stop(actor, generation);
            return "JOG_EXPIRED_OR_INVALID";
        }
        const uint32_t issued = millis();
        if (issued - state.started >= b.jogLeaseMs || issued - received >= b.jogPulseMs ||
            (state.direction && issued - state.pulse >= b.jogPulseMs)) {
            stop(actor, generation);
            return "JOG_EXPIRED_OR_INVALID";
        }
        const uint32_t left = b.jogLeaseMs - (issued - state.started);
        const uint16_t duration = left < b.jogPulseMs ? uint16_t(left) : b.jogPulseMs;
        state.sequence = sequence;
        state.pulse = issued;
        state.direction = sign;
        out["generation"] = generation;
        return committed(state.authority->jog(actor, generation, state.wheel,
                                              int16_t(sign * b.jogMilliRpm), duration));
    }
    if (active.actor) return "AUX_BUSY";
    if (acquire) {
        const auto wheel = body["wheel"].as<uint8_t>();
        if (body.size() != 2 || !body["wheel"].is<uint8_t>() || wheel >= b.wheelCount ||
            state.jogSerial >= 0x1fffff || robotAxesBusy() || robotMotionBusy() ||
            !ready(Use::Jog)) return "JOG_NOT_AVAILABLE";
        const uint64_t id = (uint64_t(++state.jogSerial) << 32) | esp_random();
        state.wheel = wheel;
        if (!claim(Use::Jog, actor, id, now, active.epoch)) return "AUX_NOT_AUTHORIZED";
        if (!current(millis()) || snapshot().stopping || millis() - received >= MaxAgeMs) {
            stop();
            return "JOG_NOT_AVAILABLE";
        }
        const char* error = committed(state.authority->reserveJog(actor, id, wheel, b.jogLeaseMs));
        if (!error) {
            out["generation"] = id;
            out["leaseMs"] = b.jogLeaseMs;
            out["pulseMs"] = b.jogPulseMs;
        }
        return error;
    }
    const bool gimbal = action(body, "gimbal");
    const auto use = gimbal ? Use::Gimbal : Use::Beep;
    const auto pan = body["panDeg"].as<int16_t>(), tilt = body["tiltDeg"].as<int16_t>();
    if (gimbal) {
        if (!b.gimbalMs || body.size() != 5 || !body["panDeg"].is<int16_t>() ||
            !body["tiltDeg"].is<int16_t>() || pan < b.pan.minDeg || pan > b.pan.maxDeg ||
            tilt < b.tilt.minDeg || tilt > b.tilt.maxDeg) return "GIMBAL_LIMIT";
    } else if (!action(body, "beep") || body.size() != 3 || !b.beepMs ||
               (state.beepSent && now - state.lastBeep < BeepGapMs)) return "BEEP_NOT_AVAILABLE";
    if (!ready(use) || !robotMotionAuthorizeAux(actor, generation, sequence)) return "AUX_NOT_AUTHORIZED";
    if (!claim(use, actor, generation, now, active.epoch)) return "AUX_NOT_AUTHORIZED";
    if (!current(millis()) || snapshot().stopping || millis() - received >= MaxAgeMs) {
        stop();
        return "AUX_NOT_AUTHORIZED";
    }
    out["generation"] = generation;
    if (gimbal)
        return committed(state.authority->gimbal(actor, generation, pan, tilt, b.gimbalMs));
    state.lastBeep = now;
    state.beepSent = true;
    return committed(state.authority->beep(actor, generation, b.beepMs));
}
}  // namespace

const char* bindRobotAux(const RobotAuxBoard& b, RobotAuxAuthority& authority) {
    if (state.board) return "AUX_ALREADY_BOUND";
    if (!b.revision || !(b.gimbalMs || b.beepMs || b.wheelCount || b.cameraPort) ||
        (b.gimbalMs && (b.gimbalMs > 1000 || !validAxis(b.pan) || !validAxis(b.tilt))) ||
        b.beepMs > 250 || (b.cameraPort ? !camera(b) : b.video != RobotAuxVideo::Jpeg))
        return "AUX_PROFILE_INVALID";
    constexpr unsigned maxWheels = (FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5) ? 2 : 4;
    if (b.wheelCount && (b.wheelCount > maxWheels || !b.jogMilliRpm ||
        b.jogMilliRpm > 5000 || b.jogPulseMs < 100 || b.jogPulseMs > 200 ||
        b.jogLeaseMs <= b.jogPulseMs || b.jogLeaseMs > 3000)) return "JOG_PROFILE_INVALID";
    state.authority = &authority;
    state.board = &b;
    return nullptr;
}

bool isRobotAuxAction(JsonObjectConst body) {
    return action(body, "gimbal") || action(body, "beep") || action(body, "jogAcquire") ||
           action(body, "jog") || action(body, "jogStop");
}

const char* robotAuxCommand(JsonObjectConst body, JsonObject out, uint32_t nowMs, uint64_t actor) {
    const char* error = handle(body, out, nowMs, actor);
    out["accepted"] = !error;
    if (error) {
        out.remove("generation");
        out["reason"] = error;
    }
    return error;
}

void revokeRobotAux() { stop(); }

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
void releaseRobotRosAux(uint64_t actor, uint64_t lease) {
    if (actor && lease) stop(actor, lease, true);
}

bool robotRosPulse(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t issuedUs,
                   RobotRosPulse channel, int32_t value) {
    if (!actor || !lease || !sequence || !issuedUs || !state.board) return false;
    std::unique_lock<std::mutex> lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    const auto active = snapshot();
    if (active.actor || active.stopping || uint64_t(esp_timer_get_time()) - issuedUs >= 100000) return false;
    const auto& b = *state.board;
    const auto now = millis();
    const bool horn = channel == RobotRosPulse::Beep;
    const auto use = horn ? Use::Beep : Use::Gimbal;
    const auto duration = horn ? b.beepMs : b.gimbalMs;
    if (!duration || !ready(use)) return false;
    if (horn) {
        // Exactly one short pulse. Never interpret a code as milliseconds.
        if (value != 1 || (state.beepSent && now - state.lastBeep < BeepGapMs)) return false;
    } else {
        if (channel != RobotRosPulse::Pan && channel != RobotRosPulse::Tilt) return false;
        const auto& limits = channel == RobotRosPulse::Pan ? b.pan : b.tilt;
        if (value < limits.minDeg || value > limits.maxDeg) return false;
    }
    if (!robotRosMotionCurrent(actor, lease, sequence) || !claim(use, actor, lease, now, active.epoch, true))
        return false;
    if (!current(millis()) || snapshot().stopping || uint64_t(esp_timer_get_time()) - issuedUs >= 100000) {
        stop(actor, lease, true);
        return false;
    }
    if (horn) {
        state.lastBeep = now;
        state.beepSent = true;
    }
    return !committed(state.authority->rosPulse(actor, lease, channel, int16_t(value), duration));
}
#endif

void invalidateRobotAux() {
    if (!state.board) return;
    state.invalidated.store(true);
    state.allowed.store(false);
    stop();
}

bool emergencyRobotAux() {
    const bool jog = state.board && state.board->wheelCount;
    if (jog) {
        const auto stamp = esp_timer_get_time();
        portENTER_CRITICAL(&gateLock);
        const auto event = state.jogEmergency.load();
        if (stamp > 0 && uint64_t(stamp) > jogEmergencyAtUs) jogEmergencyAtUs = uint64_t(stamp);
        state.jogEmergency.store(stamp > 0 && event != UINT32_MAX ? event + 1 : UINT32_MAX);
        portEXIT_CRITICAL(&gateLock);
    }
    stop();
    return jog;
}

bool resetRobotAuxJogEmergency(RobotAuxAuthority& authority) {
    if (&authority != state.authority) return false;
    std::unique_lock<std::mutex> lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock() || snapshot().actor) return false;
    portENTER_CRITICAL(&gateLock);
    auto event = state.jogEmergency.load();
    const auto after = jogEmergencyAtUs;
    portEXIT_CRITICAL(&gateLock);
    return event && event != UINT32_MAX && after && authority.confirmJogReset(after) &&
           state.jogEmergency.compare_exchange_strong(event, 0);
}

bool robotAuxBusy() {
    return state.board && (snapshot().actor != 0 || state.jogEmergency.load());
}

bool robotAuxCleanupPending() {
    return state.board && snapshot().actor != 0;
}

bool robotAuxOwnsAxis(const RobotAxisBoard& board, const RobotAxisAuthority& owner) {
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    const Gate active = snapshot();
    return active.jog && !active.stopping && state.allowed.load() && !state.jogEmergency.load() &&
           state.authority->ownsAxis(board, owner) &&
           board.permit.actor.source == OrdinaryControl::Source::Http &&
           active.actor == board.permit.actor.identity && active.generation == board.permit.generation;
#else
    (void)board;
    (void)owner;
    return false;
#endif
}

void pollRobotAux(bool allowed) {
    if (!state.board) return;
    allowed = allowed && !state.invalidated.load();
    state.allowed.store(allowed);
    if (!allowed) stop();
    if (!snapshot().actor) return;
    std::unique_lock<std::mutex> lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    if (!snapshot().stopping && !current(millis())) stop();
    if (!snapshot().inhibited || !state.authority->finishStop()) return;
    portENTER_CRITICAL(&gateLock);
    gate = {0, 0, gate.epoch};
    portEXIT_CRITICAL(&gateLock);
}

void robotAuxStatus(JsonObject out) {
    if (!state.board || !state.allowed.load() || state.invalidated.load()) return;
    std::unique_lock<std::mutex> lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    const auto& b = *state.board;
    const auto active = snapshot();
    auto aux = out["aux"].to<JsonObject>();
    aux["revision"] = b.revision;
    aux["busy"] = active.actor != 0;
    aux["cleanupPending"] = active.stopping;
    if (b.wheelCount) aux["jogLocked"] = bool(state.jogEmergency.load());
    if (b.gimbalMs && ready(Use::Gimbal)) {
        auto axes = aux["gimbal"].to<JsonObject>();
        auto axis = [&](const char* name, const RobotAuxAxis& a) {
            auto value = axes[name].to<JsonArray>();
            value.add(a.minDeg);
            value.add(a.centerDeg);
            value.add(a.maxDeg);
        };
        axis("pan", b.pan);
        axis("tilt", b.tilt);
    }
    if (b.beepMs && ready(Use::Beep)) aux["beepMs"] = b.beepMs;
    if (b.wheelCount && ready(Use::Jog) && axisAvailable() && !robotMotionBusy()) {
        auto jog = aux["jog"].to<JsonObject>();
        jog["count"] = b.wheelCount;
        jog["milliRpm"] = b.jogMilliRpm;
        jog["leaseMs"] = b.jogLeaseMs;
        jog["pulseMs"] = b.jogPulseMs;
        jog["reserved"] = active.jog && !active.stopping;
    }
    if (b.cameraPort && ready(Use::Video)) {
        auto video = aux["video"].to<JsonObject>();
        auto address = video["ip"].to<JsonArray>();
        for (auto octet : b.cameraIp) address.add(octet);
        video["port"] = b.cameraPort;
        video["tls"] = b.cameraTls;
        video["path"] = b.jpegPath;
        if (Yahboom::matchesStream(b)) video["format"] = "mjpeg";
    }
}
}  // namespace FastBee::Robot
#endif
