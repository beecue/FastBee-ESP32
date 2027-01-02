#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotMotion.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/RobotSensors.h"
#endif

// Web driving requires signed feedback. CHASSIS alone still provides the local
// kinematics, but never silently substitutes an open-loop Web controller.
#if !FASTBEE_ENABLE_PCNT || !(FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
namespace FastBee::Robot {
bool robotMotionPinClaimed(uint8_t) { return false; }
void pollRobotMotion(bool) {}
void revokeRobotMotion() {}
bool robotMotionBusy() { return false; }
bool robotMotionCleanupPending() { return false; }
bool robotMotionAuthorizeAux(uint64_t, uint64_t, uint32_t) { return false; }
bool robotMotionAuxCurrent(uint64_t, uint64_t) { return false; }
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
bool robotRosAcquire(uint64_t, uint64_t, uint64_t&) { return false; }
bool robotRosDrive(uint64_t, uint64_t, uint32_t, uint64_t, float, float) { return false; }
bool robotRosMotionCurrent(uint64_t, uint64_t, uint32_t) { return false; }
bool robotRosLeaseOwned(uint64_t, uint64_t) { return false; }
void releaseRobotRosMotion(uint64_t, uint64_t) {}
#endif
void robotMotionStatus(JsonObject out) {
    out["canAcquire"] = false;
    out["feedbackValid"] = false;
    out["owner"] = "none";
    if (out["reason"].isNull()) out["reason"] = "MOTION_FEEDBACK_REQUIRED";
}
const char* robotMotionCommand(JsonObjectConst, JsonObject out, uint32_t, uint64_t) {
    out["accepted"] = false;
    out["reason"] = "MOTION_FEEDBACK_REQUIRED";
    return "MOTION_FEEDBACK_REQUIRED";
}
} // namespace FastBee::Robot
#else
#include "RobotMotionHardware.h"
#include "MotionReport.h"
#include "robot/MotionAdmission.h"
#include "robot/MotionPower.h"
#include "robot/RobotAux.h"
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotAxes.h"
#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#include "core/WorkerPoolBudget.h"
#include "systems/ConfigTransaction.h"
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>

namespace FastBee::Robot {
namespace {
using MotionService::Group;
using OrdinaryControl::Actor;
using OrdinaryControl::Source;
constexpr uint32_t StackBytes = 4096;
constexpr uint32_t MotionBudget = 16 * 1024;
static_assert(sizeof(Group) + StackBytes < MotionBudget, "Review motion group budget");
constexpr uint32_t Internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

// One slot for priority stop/release, independent of the control and PM locks.
// Critical sections only copy scalars. No JSON, clock calls, driver I/O or
// callbacks inside. An old or foreign request cannot preempt a new grant.
struct Mailbox {
    Actor actor{};
    uint64_t generation = 0;
    uint64_t requestedUs = 0;
    uint32_t sequence = 0;
    bool stop = false;
    bool release = false;
};
portMUX_TYPE mailboxLock = portMUX_INITIALIZER_UNLOCKED;
Mailbox mailbox;
std::atomic<bool> pending{false};

struct Service {
    std::mutex mutex;
    const RobotMotionBoard* board = nullptr;
    std::atomic<RobotMotionAuthority*> authority{nullptr};
    uint64_t boundAtUs = 0;
    std::atomic<bool> closing{false};
    std::atomic<uint32_t> emergency{0};
    uint32_t handledEmergency = 0;
    Group* group = nullptr;
    std::atomic<bool> worker{false};
    std::atomic<bool> quarantine{false};
    const char* reason = "MOTION_BOARD_REQUIRED";
    uint32_t generation = 0; // never reuse after teardown
    uint64_t operation = 0;
    uint32_t cycles = 0;
    uint32_t worstUs = 0;
    uint32_t stackFree = 0;
} service;

void publishOwner(const OrdinaryControl::Permit& owner) {
    portENTER_CRITICAL(&mailboxLock);
    if (owner.generation != mailbox.generation) {
        mailbox = {owner.actor, owner.generation};
        pending.store(false);
    }
    portEXIT_CRITICAL(&mailboxLock);
}

bool submitSequence(Actor actor, uint64_t generation, uint32_t sequence, bool stop, bool release) {
    const uint64_t received = stop ? esp_timer_get_time() : 0;
    portENTER_CRITICAL(&mailboxLock);
    const bool ok = generation && mailbox.generation == generation && OrdinaryControl::sameActor(mailbox.actor, actor) &&
        sequence > mailbox.sequence && !mailbox.release && (stop || !mailbox.stop);
    if (ok) {
        if (!mailbox.stop) mailbox.requestedUs = received;
        mailbox.sequence = sequence;
        mailbox.stop = stop;
        mailbox.release = release;
        pending.store(stop);
    }
    portEXIT_CRITICAL(&mailboxLock);
    return ok;
}

bool applyStop(Group& group) {
    portENTER_CRITICAL(&mailboxLock);
    const auto request = mailbox;
    mailbox.stop = false;
    pending.store(false);
    portEXIT_CRITICAL(&mailboxLock);
    auto& control = group.control;
    const auto owner = control.status().permit;
    if (!request.stop || request.generation != owner.generation ||
        !OrdinaryControl::sameActor(request.actor, owner.actor)) return true;
    const bool stopped = request.release ? control.revoke(owner) : control.stop(owner, request.sequence);
    return stopped && uint64_t(esp_timer_get_time()) - request.requestedUs <= group.board.outputDeadlineUs;
}

void trip() {
    auto event = service.emergency.load();
    while (event != UINT32_MAX && !service.emergency.compare_exchange_weak(event, event + 1)) {}
    if (auto* authority = service.authority.load()) authority->trip();
}

const char* faultName(MotionFault fault) {
    switch (fault) {
        case MotionFault::None: return nullptr;
        case MotionFault::Emergency: return "MOTION_ESTOP";
        case MotionFault::Interlock: return "MOTION_INTERLOCK";
        case MotionFault::Timing: return "MOTION_TIMING";
        case MotionFault::Feedback: return "MOTION_FEEDBACK";
        case MotionFault::Reversed: return "MOTION_REVERSED";
        case MotionFault::Stall: return "MOTION_STALL";
        case MotionFault::InvalidTarget: return "MOTION_TARGET_INVALID";
        case MotionFault::Output: return "MOTION_OUTPUT";
        case MotionFault::PermitLost: return "MOTION_PERMIT_LOST";
        case MotionFault::CommandExpired: return "MOTION_COMMAND_EXPIRED";
        case MotionFault::LeaseExpired: return "MOTION_LEASE_EXPIRED";
    }
    return "MOTION_FAULT";
}

bool admitted(const RobotMotionBoard& board, RobotMotionAuthority& authority) {
    auto* power = reviewedChassisPower(board, authority);
    if (!power || !power->current()) return false;
    const auto s = authority.observe(board);
    return MotionService::approved(board, s, esp_timer_get_time()) && s.interlocksOk && s.stoppedConfirmed;
}

// Caller already owns PM. A full-file import can be pending reboot without
// advancing its live graph version. Never wait for a transaction holding flash.
bool configurationCurrent(const RobotMotionBoard& board) {
    auto& pm = PeripheralManager::getInstance();
    std::unique_lock<std::recursive_mutex> transaction(ConfigTransaction::mutex(), std::try_to_lock);
    return transaction.owns_lock() && !pm.configurationImportPending() &&
        pm.getConfigurationReviewVersion() == board.peripheralVersion;
}

void clearBinding(const char* reason) {
    publishOwner({});
    service.authority.store(nullptr);
    service.board = nullptr;
    service.reason = reason;
    service.closing.store(false);
}

// Called only while holding the service lock and PM recursive mutex.
void finish(const char* reason) {
    publishOwner({});
    Group* group = service.group;
    if (group && group->control.status().locked && !service.emergency.load()) trip();
    if (group && !group->close()) {
        service.quarantine = true;
        service.reason = "MOTION_CLEANUP_PENDING";
        trip();
    } else {
        if (group) {
            group->~Group();
            heap_caps_free(group);
            service.group = nullptr;
        }
        clearBinding(reason);
    }
    service.worker = false;
}

enum class Step { Busy, Continue, Finished };

Step cycle() {
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return Step::Busy;
    auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard resources(pm.getMutex(), 0);
    if (!resources.isLocked()) return Step::Busy;
    if (service.closing.load()) {
        finish("MOTION_REVOKED");
        return Step::Finished;
    }
    if (!service.group) {
        auto& authority = *service.authority.load();
        if (!admitted(*service.board, authority) || !configurationCurrent(*service.board)) {
            finish("MOTION_APPROVAL_REQUIRED");
            return Step::Finished;
        }
        void* allocation = heap_caps_malloc(sizeof(Group), Internal);
        if (!allocation) {
            finish("MOTION_NO_MEMORY");
            return Step::Finished;
        }
        service.group = new (allocation) Group(*service.board, authority);
        if (const char* error = service.group->open()) {
            finish(error);
            return Step::Finished;
        }
        if (heap_caps_get_free_size(Internal) < WorkerPoolBudget::POST_WORKER_FREE ||
            heap_caps_get_largest_free_block(Internal) < WorkerPoolBudget::POST_WORKER_LARGEST) {
            finish("MOTION_NO_MEMORY");
            return Step::Finished;
        }
        service.reason = "MOTION_WAITING_FEEDBACK";
        return Step::Continue;
    }
    Group& g = *service.group;
    const uint64_t start = esp_timer_get_time();
    const auto s = g.authority.observe(g.board);
    if (s.emergencyLatched && !service.emergency.load()) trip();
    const auto event = service.emergency.load();
    if (event && (event != service.handledEmergency || !g.control.status().estop)) {
        g.control.emergencyStop();
        service.handledEmergency = event;
    }
    if (pending.load() && !applyStop(g)) {
        trip();
        g.control.emergencyStop();
    }
    if (!MotionService::approved(g.board, s, esp_timer_get_time()) || !configurationCurrent(g.board)) {
        trip();
        finish("MOTION_APPROVAL_LOST");
        return Step::Finished;
    }
    g.tick(esp_timer_get_time());
    const auto& status = g.control.status();
    if (status.outputUnknown || !g.healthy()) {
        trip();
        finish("MOTION_DRIVER_FAULT");
        return Step::Finished;
    }
    publishOwner(status.permit);
    service.reason = faultName(status.fault);
    service.stackFree = uxTaskGetStackHighWaterMark(nullptr);
    const uint64_t elapsed = esp_timer_get_time() - start;
    if (elapsed > service.worstUs) service.worstUs = elapsed > UINT32_MAX ? UINT32_MAX : uint32_t(elapsed);
    if (service.cycles < UINT32_MAX) ++service.cycles;
    if (elapsed > MotionPeriodUs / 2 || service.stackFree < 1024) {
        trip();
        finish(elapsed > MotionPeriodUs / 2 ? "MOTION_OVERRUN" : "MOTION_STACK_LOW");
        return Step::Finished;
    }
    return Step::Continue;
}

void worker(void*) {
    TickType_t anchor = xTaskGetTickCount();
    bool starting = true;
    uint8_t cleanupAttempts = 0;
    for (;;) {
        auto step = cycle();
        if (step == Step::Busy) {
            // No indefinite wait on PM, and no catch-up drive after a missed
            // cycle. The independent hardware latch also covers blocked cleanup.
            vTaskDelay(1);
            step = cycle();
            if (step == Step::Busy) {
                if (!cleanupAttempts) trip();
                service.closing.store(true);
                if (++cleanupAttempts == 3) {
                    // Hardware inhibition is latched. Do not keep spinning or
                    // tear down an object still referenced by a stalled owner.
                    service.quarantine.store(true);
                    publishOwner({});
                    service.worker.store(false);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
        }
        if (step == Step::Finished) break;
        if (starting) {
            anchor = xTaskGetTickCount();
            starting = false;
        }
        vTaskDelayUntil(&anchor, pdMS_TO_TICKS(MotionPeriodUs / 1000));
    }
    vTaskDelete(nullptr);
}
} // namespace

bool MotionService::stopRequested() {
    return service.closing.load() || service.emergency.load() || pending.load();
}

const char* bindRobotMotionBoard(const RobotMotionBoard& board, RobotMotionAuthority& authority,
                                 const RobotConfig& active) {
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock() || service.worker || service.board || service.quarantine ||
        robotAxesBusy() || robotAuxBusy()) return "MOTION_BUSY";
    if (!reviewedChassisPower(board, authority)) return service.reason = "MOTION_STARTUP_REQUIRED";
    const char* error = MotionService::review(board, active);
    if (!error) error = reviewRobotAxes(board);
    if (!error && !admitted(board, authority)) error = "MOTION_APPROVAL_REQUIRED";
    if (error) return service.reason = error;
    service.board = &board;
    service.boundAtUs = esp_timer_get_time();
    service.authority.store(&authority);
    service.reason = "MOTION_WAITING_ADMISSION";
    service.cycles = service.stackFree = service.worstUs = 0;
    return nullptr;
}

void revokeRobotMotion() {
    auto* authority = service.authority.load();
    if (!authority) return;
    service.closing.store(true);
    // A managed cutoff cannot wait for PM or the worker's next cycle.
    if (authority->watchdog()) authority->trip();
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (lock.owns_lock() && !service.worker && !service.quarantine) clearBinding("MOTION_REVOKED");
}

void pollRobotMotion(bool allowed) {
    if (!service.authority.load()) return;
    if (!allowed) {
        revokeRobotMotion();
        return;
    }
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock() || !service.board || service.worker || service.quarantine) return;
    if (service.closing.load()) return clearBinding("MOTION_REVOKED");
    if (!admitted(*service.board, *service.authority.load())) return clearBinding("MOTION_APPROVAL_REQUIRED");
    {
        RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
        if (!resources.isLocked() || !configurationCurrent(*service.board)) return clearBinding("MOTION_PM_UNAVAILABLE");
    }
    if (!WorkerPoolBudget::canAdd(heap_caps_get_free_size(Internal), heap_caps_get_largest_free_block(Internal),
                                   MotionBudget, true, 0, 1, false)) return clearBinding("MOTION_NO_MEMORY");
    service.worker = true;
    service.reason = "MOTION_STARTING";
    if (xTaskCreate(worker, "robot-motion", StackBytes, nullptr, 3, nullptr) != pdPASS) {
        service.worker = false;
        clearBinding("MOTION_TASK_FAILED");
    }
}

bool robotMotionCleanupPending() {
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    return !lock.owns_lock() || service.board || service.worker || service.quarantine;
}

bool robotMotionBusy() {
    return service.emergency.load() || robotMotionCleanupPending();
}

#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
bool readMotionOdometry(MotionOdomFrame& frame) {
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock() || !service.group || service.quarantine || MotionService::stopRequested()) return false;
    const auto& group = *service.group;
    const auto& state = group.control.status();
    const auto& pose = group.control.pose();
    const uint64_t now = esp_timer_get_time();
    if (!group.board.motion.odometry || state.locked || !state.feedbackValid || state.outputUnknown ||
        now - group.lastSample >= group.board.motion.maxSampleAgeUs || !MotionReport::current(pose, uint32_t(now)))
        return false;
    const auto& ref = group.board.odomReference;
    if (!ref.frame[0] || !ref.childFrame[0] || ref.frame[31] || ref.childFrame[31] ||
        !std::strcmp(ref.frame, ref.childFrame)) return false;
    for (uint8_t i = 0; i < 6; ++i)
        if (!(ref.poseVariance[i] > 0) || !std::isfinite(ref.poseVariance[i]) ||
            !(ref.twistVariance[i] > 0) || !std::isfinite(ref.twistVariance[i])) return false;
    const auto age = uint32_t(now) - pose.stampUs;
    if (age > now || now - age <= service.boundAtUs) return false;
    frame = {pose, ref, now - age, service.boundAtUs};
    return true;
}
#endif

void robotMotionStatus(JsonObject out) {
    MotionStatus snapshot;
    MotionLayout layout;
#if FASTBEE_ENABLE_ODOMETRY
    MotionPose pose;
#endif
    const char* reason = "MOTION_BUSY";
    uint64_t age = UINT64_MAX;
    bool fresh = false, unknown = true;
    uint32_t cycles = 0, worst = 0, stack = 0;
    {
        std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
        if (lock.owns_lock()) {
            reason = service.quarantine ? "MOTION_CLEANUP_PENDING" : service.reason;
            cycles = service.cycles;
            worst = service.worstUs;
            stack = service.stackFree;
            if (service.group && !service.quarantine) {
                const auto& g = *service.group;
                snapshot = g.control.status();
                layout = g.board.motion.layout;
#if FASTBEE_ENABLE_ODOMETRY
                if (g.board.motion.odometry) pose = g.control.pose();
#endif
                age = uint64_t(esp_timer_get_time()) - g.lastSample;
                fresh = age < g.board.motion.maxSampleAgeUs && snapshot.feedbackValid;
                unknown = snapshot.outputUnknown || !fresh;
                if (!fresh && !reason) reason = "MOTION_FEEDBACK_STALE";
            }
        }
    }
    const bool emergency = service.emergency.load() || snapshot.estop;
    if (emergency && !reason) reason = "MOTION_ESTOP";
    const bool retiring = service.closing.load() || pending.load();
    out["owner"] = !snapshot.permit.generation ? "none" :
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        snapshot.permit.actor.source == Source::Ros ? "ros" :
#endif
        snapshot.permit.actor.source == Source::Http ? "web" : "local";
    out["estop"] = emergency;
    out["feedbackValid"] = fresh;
    out["canAcquire"] = fresh && !retiring && !emergency && !unknown && !snapshot.locked &&
#if FASTBEE_ENABLE_ROBOT_BATTERY
        robotBatteryMotionAllowed() &&
#endif
        !snapshot.permit.generation && snapshot.stoppedConfirmed;
    out["stoppedConfirmed"] = fresh && !retiring && (!emergency || snapshot.estop) && snapshot.stoppedConfirmed;
    out["outputUnknown"] = unknown;
    out["targetActive"] = !retiring && !emergency && snapshot.targetActive;
    out["stopPending"] = retiring;
    out["appliedSequence"] = snapshot.appliedSequence;
    if (fresh) {
        out["speedMps"] = snapshot.speedMps;
        out["yawRadps"] = snapshot.yawRadps;
        out["ageMs"] = uint32_t(age / 1000);
        MotionReport::wheels(out, snapshot, layout);
#if FASTBEE_ENABLE_ODOMETRY
        MotionReport::odometry(out, pose, uint32_t(esp_timer_get_time()));
#endif
    }
    if (cycles) {
        out["motionCycles"] = cycles;
        out["motionWorstUs"] = worst;
        out["motionStackFree"] = stack;
    }
    if (reason) {
        out["motionReason"] = reason;
        if (out["reason"].isNull()) out["reason"] = reason;
    }
}

namespace {
bool checkAux(uint64_t actor, uint64_t generation, uint32_t sequence, Source source = Source::Http) {
    if (!actor || !generation) return false;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (!robotBatteryMotionAllowed()) return false;
#endif
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock() || !service.group || service.quarantine || MotionService::stopRequested()) return false;
    auto& g = *service.group;
    const auto& status = g.control.status();
    const auto& owner = status.permit;
    if (owner.actor.source != source || owner.actor.identity != actor ||
        owner.generation != generation || status.locked || status.estop || status.outputUnknown ||
        !status.feedbackValid) return false;
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!resources.isLocked() || !configurationCurrent(g.board) || !g.healthy() ||
        !g.authority.actorActive(owner.actor)) return false;
    const auto safety = g.authority.observe(g.board);
    const uint64_t now = esp_timer_get_time();
    if (!MotionService::approved(g.board, safety, now) || !safety.interlocksOk || safety.emergencyLatched ||
        now - g.lastSample >= g.board.motion.maxSampleAgeUs || !g.control.permitLive(uint32_t(now)) ||
        MotionService::stopRequested()) return false;
    return !sequence || submitSequence(owner.actor, generation, sequence, false, false);
}

bool actionIs(JsonString action, const char* name) {
    return action.c_str() && action.size() == std::strlen(name) && !std::strcmp(action.c_str(), name);
}

struct Target {
    Actor actor;
    uint64_t id;
    uint32_t sequence;
    float speed, yaw;
    uint32_t receivedMs;
    RobotMotionAuthority* local = nullptr;
    uint64_t stampUs = 0;
    uint64_t previousUs = 0;
};

const char* acceptTarget(const Target& target, bool acquire, bool reset, uint64_t& generation);

const char* handle(JsonObjectConst body, uint32_t nowMs, uint64_t actor, uint64_t& generation) {
    const auto action = body["action"].as<JsonString>();
    if (actionIs(action, "estop")) {
        if (!service.authority.load()) return "MOTION_BOARD_REQUIRED";
        trip();
        return nullptr; // request latched, never a statement that wheels stopped
    }
    if (!actor) return "CONTROL_NOT_AUTHORIZED";
    if (service.quarantine.load()) return "MOTION_CLEANUP_PENDING";
    const bool stop = actionIs(action, "stop");
    const bool release = actionIs(action, "release");
    const bool acquire = actionIs(action, "acquire");
    const bool reset = actionIs(action, "reset");
    const bool drive = actionIs(action, "drive");
    if (!(acquire || reset || stop || release || drive) || body.size() != (drive ? 5U : stop || release ? 3U : 1U))
        return "ACTION_INVALID";
    const uint64_t id = body["generation"].as<uint64_t>();
    const uint32_t sequence = body["sequence"].as<uint32_t>();
    if ((drive || stop || release) && (!id || !sequence || !body["generation"].is<uint64_t>() ||
                                       !body["sequence"].is<uint32_t>())) return "MOTION_SEQUENCE_INVALID";
    if (stop || release) {
        if (!submitSequence({Source::Http, actor}, id, sequence, true, release)) return "MOTION_STALE_OWNER";
        generation = release ? 0 : id;
        return nullptr;
    }
    if (drive && (!body["speedMps"].is<float>() || !body["yawRadps"].is<float>())) return "MOTION_TARGET_INVALID";
    return acceptTarget({{Source::Http, actor}, id, sequence, body["speedMps"].as<float>(),
                         body["yawRadps"].as<float>(), nowMs}, acquire, reset, generation);
}

const char* acceptTarget(const Target& target, bool acquire, bool reset, uint64_t& generation) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (!reset && (acquire || target.speed || target.yaw) && !robotBatteryMotionAllowed())
        return "BATTERY_INHIBIT";
#endif
    if (acquire && (robotAxesBusy() || robotAuxBusy())) return "MOTION_BUSY";
    std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
    if (!lock.owns_lock()) return "MOTION_BUSY";
    if (service.quarantine.load()) return "MOTION_CLEANUP_PENDING";
    if (!service.group) return service.reason ? service.reason : "MOTION_UNAVAILABLE";
    if (service.closing.load() || pending.load()) return "MOTION_STOPPING";
    auto& g = *service.group;
    if (target.local && (reset || target.local != &g.authority || target.stampUs <= service.boundAtUs))
        return "MOTION_APPROVAL_REQUIRED";
    auto& control = g.control;
    const auto& status = control.status();
    const auto& b = g.board;
    RecursiveMutexGuard resources(PeripheralManager::getInstance().getMutex(), 0);
    if (!resources.isLocked()) return "MOTION_BUSY";
    const auto safety = g.authority.observe(b);
    const uint64_t now = esp_timer_get_time();
    const uint64_t ageUs = target.stampUs ? now - target.stampUs : uint64_t(millis() - target.receivedMs) * 1000;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (target.actor.source == Source::Ros && (target.stampUs <= service.boundAtUs || ageUs >= 100000))
        return "MOTION_STALE";
    if (target.actor.source == Source::Ros &&
        !(std::abs(target.speed) + std::abs(target.yaw) * b.motion.layout.trackM * 0.5f <=
          b.motion.layout.maxSpeedMps)) return "MOTION_TARGET_INVALID";
#endif
    if (!MotionService::approved(b, safety, now) || !safety.interlocksOk ||
        !g.authority.actorActive(target.actor) || !configurationCurrent(b) || !g.healthy()) return "MOTION_APPROVAL_REQUIRED";
    if (!status.feedbackValid || now - g.lastSample >= b.motion.maxSampleAgeUs ||
        (target.local && !acquire && now - target.previousUs >= b.motion.commandTimeoutUs) ||
        ageUs >= b.motion.commandTimeoutUs) return "MOTION_STALE";
    if (reset) {
        auto event = service.emergency.load();
        if (!status.locked || status.permit.generation || status.outputUnknown || !status.stoppedConfirmed ||
            !safety.stoppedConfirmed || event == UINT32_MAX ||
            (event && (!status.estop || event != service.handledEmergency))) return "MOTION_RESET_DENIED";
        // An emergency arriving during the local reset review always wins.
        if (!g.authority.resetConfirmed(target.actor.identity) || !service.emergency.compare_exchange_strong(event, 0) ||
            !control.reset()) {
            trip();
            return "MOTION_RESET_DENIED";
        }
        service.handledEmergency = 0;
        service.reason = nullptr;
        return nullptr;
    }
    if (service.emergency.load() || safety.emergencyLatched || status.locked) return "MOTION_LOCKED";
    if (acquire) {
        if (!status.stoppedConfirmed || !safety.stoppedConfirmed || status.permit.generation ||
            service.generation >= 0x1fffff || service.operation == UINT64_MAX) return "MOTION_ACQUIRE_DENIED";
        // Keep the monotonic grant within Number.MAX_SAFE_INTEGER. A fresh
        // low word separates browser instances, including after a device reboot.
        // Authorization still requires the exact live, server-issued actor.
        const uint64_t next = (uint64_t(++service.generation) << 32) | esp_random();
        const OrdinaryControl::Permit grant{target.actor, ++service.operation, next};
        uint32_t commandLimit = 0;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        if (target.actor.source == Source::Ros && b.motion.commandTimeoutUs > 100000)
            commandLimit = 100000;
#endif
        if (!control.acquire(grant, uint32_t(now), commandLimit)) return "MOTION_ACQUIRE_DENIED";
        publishOwner(grant);
        service.reason = nullptr;
        generation = grant.generation;
        return nullptr;
    }
    if (!std::isfinite(target.speed) || !std::isfinite(target.yaw)) return "MOTION_TARGET_INVALID";
    const auto grant = status.permit;
    if (!OrdinaryControl::sameActor(grant.actor, target.actor) || grant.generation != target.id ||
        !submitSequence(target.actor, target.id, target.sequence, false, false)) return "MOTION_STALE_OWNER";
    if (!control.drive(grant, target.sequence, uint32_t(now - ageUs), uint32_t(now), target.speed, target.yaw)) {
        publishOwner(status.permit);
        service.reason = faultName(status.fault);
        return "MOTION_DRIVE_DENIED";
    }
    generation = target.id;
    return nullptr;
}

void releaseLocal(Source source, uint64_t actor, uint64_t& generation) {
    // Reserve the last sequence for release, independently of the service/PM locks.
    if (generation) submitSequence({source, actor}, generation, UINT32_MAX, true, true);
    generation = 0;
}

bool localTarget(RobotMotionAuthority* authority, Source source, uint64_t identity, bool begin,
                 uint64_t stamp, uint64_t previous, float speed, float yaw,
                 uint64_t& owner, uint64_t& generation, uint32_t& sequence) {
    // A new edge acquires only. Motion requires a later live sample, and a
    // missed/rejected update releases the grant instead of replaying on recovery.
    if (!authority || !identity || !std::isfinite(speed) || !std::isfinite(yaw) ||
        begin != (generation == 0) || (!begin && (identity != owner || sequence >= UINT32_MAX - 1))) return false;
    if (begin) sequence = 0;
    else ++sequence;
    const Target target{{source, identity}, generation, sequence, speed, yaw, 0, authority, stamp, previous};
    if (acceptTarget(target, begin, false, generation)) return false;
    owner = identity;
    return true;
}
} // namespace

bool RobotMotionRulePort::poll(void* context, Current current) {
    auto* authority = service.authority.load();
    RobotMotionRuleSample sample{};
    if (authority && current && authority->readLocalRule(sample) &&
        sample.stampUs > lastStamp_ && sample.stampUs <= uint64_t(esp_timer_get_time())) {
        const auto previous = lastStamp_;
        lastStamp_ = sample.stampUs;
        const uint64_t actor = (uint64_t(sample.epoch) << 32) | sample.actor;
        if (!MotionService::stopRequested() && sample.actor && sample.actor <= UINT32_MAX && sample.revision &&
            RuleOutputIdentity::matches(sample.epoch) && (sample.begin || sample.revision == revision_) &&
            current(context, sample) && localTarget(authority, Source::Rule, actor, sample.begin,
                sample.stampUs, previous, sample.speedMps, sample.yawRadps, actor_, generation_, sequence_)) {
            revision_ = sample.revision;
            return true;
        }
    }
    releaseLocal(Source::Rule, actor_, generation_);
    return false;
}

#if FASTBEE_ENABLE_SCREEN_UI
bool RobotMotionTouchPort::pressed(const RobotMotionContact& contact, uint64_t sampledUs, bool begin) {
    auto* authority = service.authority.load();
    const uint64_t actor = (uint64_t(contact.revision) << 32) | contact.ordinal;
    float speed = 0, yaw = 0;
    if (authority && !MotionService::stopRequested() && sampledUs > lastStamp_ &&
        sampledUs <= uint64_t(esp_timer_get_time()) && ScreenOutputIdentity::matches(actor) &&
        contact.pageId && contact.pageId[0] && contact.cardId && contact.cardId[0] &&
        contact.controlRef && !strcmp(contact.controlRef, "robot.hold") &&
        contact.title && !strcmp(contact.title, "按住驾驶")) {
        const auto previous = lastStamp_;
        lastStamp_ = sampledUs;
        if (authority->screenTarget(contact, speed, yaw) && localTarget(authority, Source::Screen, actor,
                begin, sampledUs, previous, speed, yaw, actor_, generation_, sequence_)) return true;
    }
    cancel();
    return false;
}

void RobotMotionTouchPort::cancel() {
    releaseLocal(Source::Screen, actor_, generation_);
}
#endif

bool robotMotionAuthorizeAux(uint64_t actor, uint64_t generation, uint32_t sequence) {
    return sequence && checkAux(actor, generation, sequence);
}

bool robotMotionAuxCurrent(uint64_t actor, uint64_t generation) {
    return checkAux(actor, generation, 0);
}

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
bool robotRosAcquire(uint64_t actor, uint64_t armedUs, uint64_t& lease) {
    if (!armedUs || lease || !robotRosActorCurrent(actor)) return false;
    const Target target{{Source::Ros, actor}, 0, 0, 0, 0, 0, nullptr, armedUs};
    return !acceptTarget(target, true, false, lease);
}

bool robotRosDrive(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t issuedUs, float speed, float yaw) {
    if (!actor || !issuedUs || !lease || !sequence || sequence == UINT32_MAX) return false;
    const Target target{{Source::Ros, actor}, lease, sequence, speed, yaw, 0, nullptr, issuedUs};
    if (!acceptTarget(target, false, false, lease)) return true;
    // A failed zero target still gets a priority stop, even when PM is busy.
    // Return failure so the caller inhibits and releases the whole grant.
    if (!speed && !yaw) submitSequence({Source::Ros, actor}, lease, sequence, true, false);
    return false;
}

bool robotRosMotionCurrent(uint64_t actor, uint64_t lease, uint32_t sequence) {
    return sequence != UINT32_MAX && checkAux(actor, lease, sequence, Source::Ros);
}

bool robotRosLeaseOwned(uint64_t actor, uint64_t lease) {
    // Read-only liveness hint between packets. Never use this as write
    // authorization. Polling XRCE must not contend with the 10 ms motor task.
    portENTER_CRITICAL(&mailboxLock);
    const bool owned = lease && mailbox.generation == lease && !mailbox.release &&
        mailbox.actor.source == Source::Ros && mailbox.actor.identity == actor;
    portEXIT_CRITICAL(&mailboxLock);
    return owned && !service.closing.load() && !service.emergency.load() && !service.quarantine.load();
}

void releaseRobotRosMotion(uint64_t actor, uint64_t lease) {
    releaseLocal(Source::Ros, actor, lease);
}
#endif

#if FASTBEE_ENABLE_ODOMETRY
static const char* previewGeometry(JsonObjectConst body, JsonObject out, uint64_t actor) {
    if (!actor) return "CONTROL_NOT_AUTHORIZED";
    MotionLayout layout;
    uint32_t revision;
    {
        std::unique_lock<std::mutex> lock(service.mutex, std::try_to_lock);
        if (!lock.owns_lock() || MotionService::stopRequested()) return "MOTION_BUSY";
        if (!service.group || service.quarantine.load()) return "MOTION_BOARD_REQUIRED";
        const auto& g = *service.group;
        if (!g.authority.sessionActive(actor)) return "CONTROL_NOT_AUTHORIZED";
        const auto& status = g.control.status();
        const uint64_t now = esp_timer_get_time();
        if (!g.board.motion.odometry || !MotionReport::current(g.control.pose(), uint32_t(now)) ||
            !status.feedbackValid || now - g.lastSample >= g.board.motion.maxSampleAgeUs) return "MOTION_STALE";
        if (status.locked || status.estop || status.outputUnknown || status.targetActive ||
            status.permit.generation || !status.stoppedConfirmed)
            return "MOTION_BUSY";
        layout = g.board.motion.layout;
        revision = g.board.configRevision;
    }
    // No arm, driver access, configuration write, or lease renewal.
    return MotionReport::preview(body, out, layout, revision);
}
#endif

const char* robotMotionCommand(JsonObjectConst body, JsonObject out, uint32_t nowMs, uint64_t outputActor) {
#if FASTBEE_ENABLE_ODOMETRY
    if (actionIs(body["action"].as<JsonString>(), "estimateGeometry")) {
        const char* error = previewGeometry(body, out, outputActor);
        out["accepted"] = !error;
        if (error) out["reason"] = error;
        return error;
    }
#endif
    uint64_t generation = 0;
    const char* error = handle(body, nowMs, outputActor, generation);
    out["accepted"] = !error;
    out["generation"] = generation;
    if (error) out["reason"] = error;
    else out["owner"] = generation ? "web" : "none";
    return error;
}

} // namespace FastBee::Robot
#endif
#endif
