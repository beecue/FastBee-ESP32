#include "robot/RobotBoard.h"
#if defined(FASTBEE_ROBOT_BLE_PREVIEW) && FASTBEE_ROBOT_BLE_PREVIEW
#include "robot/RobotBleService.h"
#endif
#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "core/BoardProfile.h"
#include "robot/MotionHardware.h"
#include "robot/RobotAuxHardware.h"
#include "robot/RobotAuxYahboom.h"
#include "robot/RobotBoardYahboom.h"
#if FASTBEE_ENABLE_PCNT
#include "robot/RobotAxisRuntime.h"
#endif
#include "robot/RobotRosControl.h"
#include "robot/RobotSerialPort.h"
#include "robot/RobotService.h"
#include <esp_flash.h>
#include <esp_mac.h>
#include <esp_psram.h>
#include <initializer_list>
#include <mutex>

namespace FastBee::Robot {
namespace {
using Four = Yahboom::FourMotorReference;
constexpr auto Profile = FASTBEE_ROBOT_PROFILE;
constexpr uint32_t MiB = 1u << 20;
constexpr uint32_t FlashMiB = Profile <= 2 ? 8 : Profile <= 4 ? 16 : 4;
constexpr uint32_t PsramMiB = Profile == 6 ? 2 : FASTBEE_USE_PSRAM ? 8 : 0;
#if !FASTBEE_USE_PSRAM
constexpr uint8_t PsramLines = 0;
#elif CONFIG_SPIRAM_MODE_OCT
constexpr uint8_t PsramLines = 8;
#elif CONFIG_SPIRAM_MODE_QUAD
constexpr uint8_t PsramLines = 4;
#else
constexpr uint8_t PsramLines = 0xff;
#endif
constexpr char Quarantined[] = "AUX_YAHBOOM_N4R2_UNVERIFIED";

struct Startup {
    std::mutex registration;
    const RobotBoardProfile* staged = nullptr;
    const char* reason = nullptr;
    uint32_t flash = 0, psram = 0;
    bool sealed = false, registered = false, capacityObserved = false;
#if defined(FASTBEE_LOCAL_ROBOT_BSP) && FASTBEE_LOCAL_ROBOT_BSP
    bool collecting = false;
#endif
#if FASTBEE_ENABLE_PCNT
    bool counterAttempted = false;
    const char* counterReason = nullptr;
#endif
};

Startup& state() {
    static Startup startup;
    return startup;
}

const char* check(const RobotBoardProfile& board, const Startup& boot) {
    const auto& approved = board.commissioned;
#if FASTBEE_ROBOT_PROFILE == 6
    if (board.yahboom) {
        if (approved.kind != RobotBoardKind::YahboomFourMotorN4R2 || !approved.wiringReview ||
            !board.observe || std::strncmp(approved.pcbRevision, Four::photographedPcb, sizeof(approved.pcbRevision)))
            return "YB_REVISION_REQUIRED";
        if (!boot.capacityObserved || board.capacityProfile != Profile ||
            !Four::matchesMemory(boot.flash, boot.psram, approved.flashLines, approved.psramLines) ||
            approved.psramLines != PsramLines || getCompiledBoardProfile().id != BoardProfileId::ESP32_S3_GENERIC)
            return "BOARD_CAPACITY_MISMATCH";
        uint8_t mac[6]{};
        RobotBoardIdentity actual{};
        if (esp_efuse_mac_get_default(mac) != ESP_OK || (mac[0] & 1) ||
            !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) ||
            std::memcmp(mac, board.factoryMac, sizeof(mac))) return "BOARD_ID_MISMATCH";
        if (!board.observe(actual) || actual.kind != approved.kind || actual.wiringReview != approved.wiringReview ||
            std::strncmp(actual.pcbRevision, approved.pcbRevision, sizeof(actual.pcbRevision)) ||
            actual.flashLines != approved.flashLines || actual.psramLines != approved.psramLines)
            return "BOARD_REVIEW_MISMATCH";
        // A diagnostic can only narrow the reason for quarantine. Never reach install().
        const char* diagnostic = board.yahboom->inspect();
        return diagnostic ? diagnostic : Quarantined;
    }
#endif
    if (approved.kind == RobotBoardKind::YahboomFourMotorN4R2) return Quarantined;
    if (approved.kind != RobotBoardKind::ReviewedS3 || !approved.wiringReview || !board.observe ||
        !reviewedRobotRevision(approved.pcbRevision) ||
        getCompiledBoardProfile().id != BoardProfileId::ESP32_S3_GENERIC) return "BOARD_UNVERIFIED";
    if (!boot.capacityObserved || board.capacityProfile != Profile ||
        boot.flash != FlashMiB * MiB || boot.psram != PsramMiB * MiB ||
        approved.flashLines != 4 || PsramLines == 0xff || approved.psramLines != PsramLines)
        return "BOARD_CAPACITY_MISMATCH";
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK || (mac[0] & 1) ||
        !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) ||
        std::memcmp(mac, board.factoryMac, sizeof(mac))) return "BOARD_ID_MISMATCH";
    RobotBoardIdentity actual;
    if (!board.observe(actual) || actual.kind != approved.kind || actual.wiringReview != approved.wiringReview ||
        !reviewedRobotRevision(actual.pcbRevision) || std::strcmp(actual.pcbRevision, approved.pcbRevision) ||
        actual.flashLines != approved.flashLines || actual.psramLines != approved.psramLines)
        return "BOARD_REVIEW_MISMATCH";

    bool selected = false;
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    const MotionStopEvidence* proof = nullptr;
#if FASTBEE_ENABLE_PID_CONTROL
    if (const auto* pid = board.pid) {
        if (!pid->board || !pid->authority || !pid->interlockId || pid->board->capacityProfile != Profile ||
            (pid->board->kind != RobotAxisKind::AdcPid && pid->board->kind != RobotAxisKind::Speed))
            return "PID_BOARD_REJECTED";
        proof = &pid->stopped;
    }
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    if (const auto* group = board.chassis) {
        if (proof) return "MOTION_BOARD_CONFLICT";
        if (!group->board || !group->authority || !group->interlockId || group->board->capacityProfile != Profile)
            return "MOTION_BOARD_REJECTED";
        if (board.aux && (board.aux->board.revision != group->board->configRevision ||
                          board.aux->peripheralVersion != group->board->peripheralVersion))
            return "AUX_REVIEW_REQUIRED";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (group->jogOnly && board.aux) return "MOTION_JOG_AUX_CONFLICT";
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        if (group->jogOnly && board.ros) return "BOARD_ROS_CONFLICT";
#endif
#endif
        proof = &group->stopped;
    }
#endif
    if (bool(proof) != bool(board.motionSafety)) return "BOARD_INTERLOCK_REQUIRED";
    if (proof && (std::memcmp(proof->factoryMac, mac, sizeof(mac)) ||
                  !reviewedRobotRevision(proof->pcbRevision) ||
                  std::strcmp(proof->pcbRevision, approved.pcbRevision))) return "BOARD_REVIEW_MISMATCH";
    selected = proof != nullptr;
#endif
#if FASTBEE_ENABLE_PCNT
    if (bool(board.counter) != bool(board.counterAuthority)) return "AXIS_BOARD_REQUIRED";
    if (const auto* counter = board.counter) {
        if (selected) return "MOTION_BOARD_CONFLICT";
        if (counter->kind != RobotAxisKind::Counter || counter->capacityProfile != Profile ||
            !counter->counterBackend) return "AXIS_BOARD_REQUIRED";
        selected = true;
    }
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (bool(board.aux) != bool(board.auxSafety)) return "BOARD_INTERLOCK_REQUIRED";
    if (const auto* aux = board.aux) {
        if (aux->controller == RobotAuxController::YahboomMicroRosN4R2) return Quarantined;
        if (aux->capacityProfile != Profile || aux->controller != RobotAuxController::ReviewedS3 ||
            aux->board.wheelCount) return "AUX_REVIEW_REQUIRED"; // jogging goes through MotionStartup
        selected = true;
    }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    selected |= board.verifySensor != nullptr;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    selected |= board.battery != nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    selected |= board.serial != nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#if FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    if (board.ros && !board.chassis) return "BOARD_ROS_CONFLICT";
#else
    if (board.ros) return "BOARD_ROS_CONFLICT";
#endif
#endif
    return selected ? nullptr : "BOARD_BINDING_REQUIRED";
}

// Nothing in this stage claims peripherals or energizes outputs. The normal
// services still verify their individual approvals, revisions and live state.
const char* install([[maybe_unused]] const RobotBoardProfile& board) {
#if FASTBEE_ENABLE_PID_CONTROL
    if (board.pid && !registerRobotPidHardware(*board.pid, *board.motionSafety)) return "PID_BOARD_REJECTED";
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    if (board.chassis && !registerRobotChassisHardware(*board.chassis, *board.motionSafety))
        return "MOTION_BOARD_REJECTED";
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (board.aux && !registerRobotAuxHardware(*board.aux, *board.auxSafety)) return "AUX_ALREADY_BOUND";
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    if (board.verifySensor && !installRobotSensorVerifier(board.verifySensor)) return "BOARD_SENSOR_CONFLICT";
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (board.battery && !installRobotBatteryInterlock(*board.battery)) return "BOARD_BATTERY_CONFLICT";
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    if (board.serial && !bindManagedRobotSerial(*board.serial)) return "BOARD_SERIAL_CONFLICT";
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (board.ros && !installRobotRosAuthority(*board.ros)) return "BOARD_ROS_CONFLICT";
#endif
    return nullptr;
}
} // namespace

bool stageRobotBoard(const RobotBoardProfile& profile) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.registration);
    if (s.sealed) return false;
    if (s.staged) {
        s.reason = "BOARD_CONFLICT";
        return false;
    }
    s.staged = &profile;
    return true;
}

bool registerStartupRobotBoard() {
    auto& s = state();
#if defined(FASTBEE_LOCAL_ROBOT_BSP) && FASTBEE_LOCAL_ROBOT_BSP
    // Select one source of truth before PM starts. Never run local board
    // code under the registration mutex or fall back to a pre-staged board.
    {
        std::lock_guard<std::mutex> lock(s.registration);
        if (s.sealed) return false;
        if (s.collecting || s.staged) {
            s.reason = "BOARD_CONFLICT";
            s.sealed = true;
            return false;
        }
        s.collecting = true;
    }
    const auto* local = localRobotBoardProfile();
    if (!local || !stageRobotBoard(*local)) {
        std::lock_guard<std::mutex> lock(s.registration);
        if (!s.reason) s.reason = "BOARD_UNVERIFIED";
        s.sealed = true;
        return false;
    }
#endif
    {
        std::lock_guard<std::mutex> lock(s.registration);
        if (s.sealed) return false;
        s.sealed = true;
    }
    s.capacityObserved = esp_flash_get_physical_size(nullptr, &s.flash) == ESP_OK && s.flash;
    if (esp_psram_is_initialized()) s.psram = esp_psram_get_size();
    if (s.reason) return false;
    if (!s.staged) {
        s.reason = "BOARD_UNVERIFIED";
        return true; // allow diagnostics without registering an actuator
    }
    s.reason = check(*s.staged, s);
    if (!s.reason) s.reason = install(*s.staged);
    s.registered = !s.reason;
    return s.registered;
}

#if FASTBEE_ENABLE_PCNT
void startRobotBoardCounter(bool allowed) {
    auto& s = state();
    if (!s.registered || !s.staged->counter || s.counterAttempted) return;
    s.counterAttempted = true;
    const auto& counter = *s.staged->counter;
    if (!allowed) s.counterReason = "ROBOT_NOT_ADMITTED";
    else if (counter.kind != RobotAxisKind::Counter) s.counterReason = "AXIS_BOARD_REQUIRED";
    else s.counterReason = bindRobotAxis(counter, *s.staged->counterAuthority);
}
#endif

void robotBoardStatus(JsonObject out) {
    const auto& s = state(); // immutable before the Web service starts
    auto board = out["board"].to<JsonObject>();
    board["profile"] = Profile;
    board["registered"] = s.registered;
#if FASTBEE_ENABLE_PCNT
    if (s.counterAttempted) board["counterBoundAtBoot"] = !s.counterReason;
    if (s.counterReason) board["counterReason"] = s.counterReason;
#endif
    if (s.reason) board["reason"] = s.reason;
    if (s.capacityObserved) board["flashBytes"] = s.flash;
    if (s.psram) board["psramBytes"] = s.psram;
    auto y = board["yahboom"].to<JsonObject>();
    y["id"] = Four::model;
    y["module"] = Four::module;
    y["verified"] = false;
    y["reason"] = Quarantined;
    y["capacityMatch"] = Profile == 6 && s.capacityObserved &&
        s.flash == Four::flashMiB * MiB && s.psram == Four::psramMiB * MiB;
    auto pins = y["pins"].to<JsonObject>();
    const auto add = [&](const char* name, std::initializer_list<uint8_t> examples) {
        auto list = pins[name].to<JsonArray>();
        for (uint8_t pin : examples) list.add(pin);
    };
    constexpr const char* wheels[] = {"m1", "m2", "m3", "m4"};
    for (unsigned i = 0; i < 4; ++i) {
        const auto& m = Four::motors[i];
        add(wheels[i], {m.pwmA, m.pwmB, m.encoderA, m.encoderB});
    }
    add("imu", {Four::imuSda, Four::imuScl, Four::imuInt});
    add("lidar", {Four::lidarTx, Four::lidarRx});
    add("servo", {Four::s1, Four::s2});
    add("battery", {Four::battery});
    add("beep", {Four::activeBuzzer});
    add("consoleOrAgent", {Four::consoleTx, Four::consoleRx});
    add("expansion", {Four::expansionA, Four::expansionB});
    add("boot", {Four::boot});
    add("key", {Four::key});
    add("led", {Four::led});
}
} // namespace FastBee::Robot
#endif
