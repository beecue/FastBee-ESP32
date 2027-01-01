#include "robot/RobotAxes.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL

#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "core/PeripheralResourcePlanner.h"
#endif
#include "robot/DriveMotor.h"
#include "robot/DrivePcnt.h"
#include "robot/MotionPid.h"
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotConfig.h"
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotMotion.h"
#include "robot/RobotMotionBoard.h"
#endif
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>

namespace FastBee::Robot {
namespace {

constexpr char Path[] = "/config/robot-axes.json";
constexpr size_t MaxRows = (FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5) ? 2 : 4;
constexpr const char* Groups[] = {
#if FASTBEE_ENABLE_DC_MOTOR
    "motors",
#endif
#if FASTBEE_ENABLE_PCNT
    "encoders",
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    "pids",
#endif
};

bool only(JsonObjectConst obj, std::initializer_list<const char*> names) {
    if (obj.isNull()) return false;
    for (JsonPairConst item : obj) {
        bool known = false;
        for (const char* name : names) {
            if (item.key() == JsonString(name)) {
                known = true;
                break;
            }
        }
        if (!known) return false;
    }
    return true;
}

bool identifier(JsonVariantConst value) {
    const auto s = value.as<JsonString>();
    if (!s || !s.size() || s.size() > 31 || s == JsonString(".") || s == JsonString("..")) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s.c_str()[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

bool integer(JsonVariantConst v, uint32_t low, uint32_t high) {
    return v.is<uint32_t>() && v.as<uint32_t>() >= low && v.as<uint32_t>() <= high;
}

#if FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
bool number(JsonVariantConst v, float low, float high) {
    if (!v.is<float>()) return false;
    const float n = v.as<float>();
    return std::isfinite(n) && low <= n && n <= high;
}
#endif

#if FASTBEE_ENABLE_DC_MOTOR
DriveBridge bridge(JsonVariantConst value) {
    if (value == "phaseEnable") return DriveBridge::Drv8835PhaseEnable;
    if (value == "inIn") return DriveBridge::Drv8835InIn;
    return DriveBridge::Unknown;
}

bool motor(JsonObjectConst row) {
    if (!only(row, {"id", "slot", "bridge", "startPermille", "maxPermille", "slewPermillePerSec",
                     "deadTimeUs", "reversed"}) ||
        !integer(row["startPermille"], 1, 1000) || !integer(row["maxPermille"], 1, 1000) ||
        !integer(row["slewPermillePerSec"], 1, 100000) || !integer(row["deadTimeUs"], 1, 1000000) ||
        !row["reversed"].is<bool>()) return false;
    DriveMotorConfig c;
    c.bridge = bridge(row["bridge"]);
    c.startPermille = row["startPermille"].as<uint16_t>();
    c.maxPermille = row["maxPermille"].as<uint16_t>();
    c.slewPermillePerSec = row["slewPermillePerSec"].as<uint32_t>();
    c.deadTimeUs = row["deadTimeUs"].as<uint32_t>();
    c.reversed = row["reversed"].as<bool>();
    c.maxIntervalUs = 10000;  // Validation cadence only. Actual limits belong to the approved board.
    return DriveMotor::valid(c);
}
#endif

#if FASTBEE_ENABLE_PCNT
DriveCountMode mode(JsonVariantConst value) {
    if (value == "single1") return DriveCountMode::SingleX1;
    if (value == "single2") return DriveCountMode::SingleX2;
    if (value == "quad2") return DriveCountMode::QuadratureX2;
    if (value == "quad4") return DriveCountMode::QuadratureX4;
    return DriveCountMode::Unknown;
}

bool encoder(JsonObjectConst row) {
    if (!only(row, {"id", "slot", "mode", "pulsesPerRev", "gearRatio", "maxCountsPerSec",
                     "glitchNs", "reversed"}) ||
        !integer(row["pulsesPerRev"], 1, 1000000) || !number(row["gearRatio"], 0.01f, 10000) ||
        !integer(row["maxCountsPerSec"], 1, 20000000) || !integer(row["glitchNs"], 0, 12787) ||
        !row["reversed"].is<bool>()) return false;
    // Check the electrical filter envelope without inventing pins. The
    // commissioned config still has to pass DrivePcnt::valid at binding.
    const uint32_t ns = row["glitchNs"].as<uint32_t>();
    const uint8_t factor = DrivePcnt::multiplier(mode(row["mode"]));
    return factor && (!ns || ns >= 13) &&
           uint64_t(ns) * row["maxCountsPerSec"].as<uint32_t>() < uint64_t(factor) * 500000000;
}
#endif

#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
JsonObjectConst findRow(JsonObjectConst doc, const char* group, const char* field, const char* id) {
    for (JsonObjectConst row : doc[group].as<JsonArrayConst>())
        if (row[field] == id) return row;
    return {};
}
#endif

#if FASTBEE_ENABLE_PID_CONTROL
const char* pid(JsonObjectConst row, JsonObjectConst doc) {
    if (!only(row, {"id", "source", "output", "unit", "periodMs", "maxAgeMs", "kp", "ki", "kd",
                    "minimum", "maximum", "integralLimit"}) ||
        !identifier(row["source"]) || !identifier(row["output"]) || row["source"] == row["output"] ||
        row["source"] == row["id"] || row["output"] == row["id"] ||
        !integer(row["periodMs"], 10, 60000) || !integer(row["maxAgeMs"], row["periodMs"].as<uint32_t>(), 60000) ||
        !number(row["minimum"], -1000, 1000) || !number(row["maximum"], -1000, 1000) ||
        row["minimum"].as<float>() >= row["maximum"].as<float>() ||
        !number(row["kp"], 0, 1000000) || !number(row["ki"], 0, 1000000) || !number(row["kd"], 0, 1000000) ||
        !(row["kp"].as<float>() || row["ki"].as<float>() || row["kd"].as<float>()) ||
        !number(row["integralLimit"], 0, 1000) ||
        (row["ki"].as<float>() && !row["integralLimit"].as<float>())) return "AXIS_PID_INVALID";
    for (JsonObjectConst other : doc["pids"].as<JsonArrayConst>()) {
        if (other["id"] != row["id"] && other["output"] == row["output"]) return "AXIS_OUTPUT_CONFLICT";
    }
    if (row["unit"] == "adc") {
        if (row["periodMs"].as<uint32_t>() < 100 || row["minimum"].as<float>() < 0) return "AXIS_PID_INVALID";
        for (const char* group : Groups)
            for (JsonObjectConst axis : doc[group].as<JsonArrayConst>())
                if (axis["id"] == row["output"] || axis["id"] == row["source"]) return "AXIS_ID_CONFLICT";
        return nullptr;
    }
    if (row["unit"] != "rpm") return "AXIS_PID_INVALID";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    const auto source = findRow(doc, "encoders", "id", row["source"].as<const char*>());
    const auto output = findRow(doc, "motors", "id", row["output"].as<const char*>());
    if (source.isNull() || output.isNull() || !DrivePcnt::quadrature(mode(source["mode"])))
        return "AXIS_FEEDBACK_REQUIRED";
    const float limit = output["maxPermille"].as<float>();
    if (row["periodMs"] != 10 || row["maxAgeMs"] != 10 ||
        row["minimum"].as<float>() >= 0 || row["maximum"].as<float>() <= 0 ||
        (!row["kp"].as<float>() && !row["ki"].as<float>()) ||
        row["minimum"].as<float>() < -limit || row["maximum"].as<float>() > limit) return "AXIS_PID_INVALID";
    for (JsonObjectConst other : doc["pids"].as<JsonArrayConst>())
        if (other["id"] != row["id"] && other["source"] == row["source"]) return "AXIS_FEEDBACK_CONFLICT";
    return nullptr;
#else
    return "CLOSED_LOOP_NOT_COMPILED";
#endif
}
#endif

const char* envelope(JsonObjectConst doc, bool stored) {
    if (!only(doc, {"version", "revision", "motors", "encoders", "pids", "dryRun"}) ||
        !integer(doc["version"], 1, 1) || !integer(doc["revision"], stored ? 1 : 0, UINT32_MAX) ||
        (!doc["dryRun"].isUnbound() && (stored || !doc["dryRun"].is<bool>()))) return "AXES_INVALID";
    if (measureJson(doc) > kRobotConfigMaxBytes) return "CONFIG_TOO_LARGE";
#if !FASTBEE_ENABLE_DC_MOTOR
    if (!doc["motors"].isUnbound()) return "DC_MOTOR_NOT_COMPILED";
#endif
#if !FASTBEE_ENABLE_PCNT
    if (!doc["encoders"].isUnbound()) return "PCNT_NOT_COMPILED";
#endif
#if !FASTBEE_ENABLE_PID_CONTROL
    if (!doc["pids"].isUnbound()) return "PID_NOT_COMPILED";
#endif
    return nullptr;
}

const char* validate(JsonObjectConst doc) {
    const char* ids[MaxRows * (sizeof(Groups) / sizeof(*Groups))];
    size_t count = 0;
    for (const auto* group : Groups) {
        auto rows = doc[group].as<JsonArrayConst>();
        if (rows.isNull()) return "AXES_INVALID";
        if (rows.size() > MaxRows) return "AXIS_CAPACITY";
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
        uint8_t slots = 0;
#endif
        for (JsonObjectConst row : rows) {
            if (!identifier(row["id"])) return "AXIS_ID_INVALID";
            const char* id = row["id"].as<const char*>();
            for (size_t i = 0; i < count; ++i)
                if (!std::strcmp(ids[i], id)) return "AXIS_ID_CONFLICT";
            ids[count++] = id;
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
            if (std::strcmp(group, "pids")) {
                if (!integer(row["slot"], 0, 3)) return "AXIS_SLOT_INVALID";
                const auto bit = 1U << row["slot"].as<uint8_t>();
                if (slots & bit) return "AXIS_SLOT_CONFLICT";
                slots |= bit;
            }
#endif
#if FASTBEE_ENABLE_DC_MOTOR
            if (!std::strcmp(group, "motors") && !motor(row)) return "AXIS_MOTOR_INVALID";
#endif
#if FASTBEE_ENABLE_PCNT
            if (!std::strcmp(group, "encoders") && !encoder(row)) return "AXIS_ENCODER_INVALID";
#endif
        }
    }
#if FASTBEE_ENABLE_PID_CONTROL
    for (JsonObjectConst row : doc["pids"].as<JsonArrayConst>())
        if (const char* error = pid(row, doc)) return error;
#endif
    return nullptr;
}

// Inspect PM under its own mutex. Do not retain raw pointers, acquire a
// reservation, initialize an instance or hold this lock through flash writes.
const char* dependencies(JsonObjectConst doc) {
    const auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard guard(pm.getMutex(), 0);
    if (!guard.isLocked()) return "PERIPHERAL_BUSY";
    if (pm.configurationImportPending()) return "PERIPHERAL_CHANGED";
    for (const auto* group : Groups) {
        for (JsonObjectConst row : doc[group].as<JsonArrayConst>()) {
            const String id(row["id"].as<const char*>());
            if (id.length() != row["id"].as<JsonString>().size()) return "NO_MEMORY";
            if (pm.getPeripheral(id)) return "AXIS_ID_CONFLICT";
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
            if (!row["slot"].isUnbound()) {
                // Same logical slot numbering as RobotMotionHardware.
                const uint8_t slot = row["slot"].as<uint8_t>() + (!std::strcmp(group, "motors") ? 4 : 0);
                if (RobotResourceLeases::instance().state(slot) != RobotResourceLeases::State::Free)
                    return "AXIS_SLOT_BUSY";
            }
#endif
#if FASTBEE_ENABLE_PID_CONTROL
            if (row["unit"] == "adc") {
                const String source(row["source"].as<const char*>()), output(row["output"].as<const char*>());
                if (source.length() != row["source"].as<JsonString>().size() ||
                    output.length() != row["output"].as<JsonString>().size()) return "NO_MEMORY";
                const auto* adc = pm.getPeripheral(source);
                const auto* pwm = pm.getPeripheral(output);
                if (!adc || !adc->enabled || adc->pinCount != 1 ||
                    (adc->type != PeripheralType::ADC && adc->type != PeripheralType::GPIO_ANALOG_INPUT))
                    return "AXIS_ADC_REQUIRED";
                if (!pwm || !pwm->enabled || pwm->pinCount != 1 || pwm->type != PeripheralType::GPIO_PWM_OUTPUT ||
                    pwm->pins[0] == adc->pins[0]) return "AXIS_PWM_REQUIRED";
            }
#endif
        }
    }
    return nullptr;
}

const char* load(const String& path, JsonDocument& file) {
    if (path.length() != sizeof(Path) - 1) return "NO_MEMORY";
    using Load = ConfigStorage::JsonLoad;
    const auto state = ConfigStorage::getInstance().loadJSONConfigChecked(path, file);
    if (state == Load::Invalid) return "AXES_INVALID";
    if (state == Load::Missing) {
        file.clear();
        file["version"] = 1;
        file["revision"] = 0;
        for (const auto* group : Groups) file[group].to<JsonArray>();
        return file.overflowed() ? "NO_MEMORY" : nullptr;
    }
    if (state != Load::Ok || file.overflowed()) return "STORAGE_UNAVAILABLE";
    const auto saved = file.as<JsonObjectConst>();
    if (const char* error = envelope(saved, true)) return error;
    // Upgrading an existing one-module profile may introduce new groups.
    // Missing groups start empty. Explicit null or malformed values stay invalid.
    if (saved["motors"].isUnbound() && saved["encoders"].isUnbound() && saved["pids"].isUnbound())
        return "AXES_INVALID";
    for (const auto* group : Groups) {
        if (saved[group].isUnbound() && file[group].to<JsonArray>().isNull()) return "NO_MEMORY";
    }
    if (measureJson(file) > kRobotConfigMaxBytes) return "CONFIG_TOO_LARGE";
    return validate(saved);
}

#if FASTBEE_ENABLE_CHASSIS
const char* wheel(JsonObjectConst axes, const char* motorId, const char* encoderId) {
    if (findRow(axes, "motors", "id", motorId).isNull()) return "AXIS_MOTOR_REQUIRED";
#if FASTBEE_ENABLE_PCNT
    const auto source = findRow(axes, "encoders", "id", encoderId);
    if (source.isNull() || !DrivePcnt::quadrature(mode(source["mode"]))) return "AXIS_FEEDBACK_REQUIRED";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    for (JsonObjectConst row : axes["pids"].as<JsonArrayConst>())
        if (row["unit"] == "rpm" && (row["source"] == encoderId) != (row["output"] == motorId))
            return "AXIS_FEEDBACK_CONFLICT";
#endif
    return nullptr;
#else
    (void)encoderId;
    return "PCNT_NOT_COMPILED";
#endif
}

const char* boundDrive(JsonObjectConst axes) {
    RobotConfig active;
    if (const char* error = loadRobotConfig(active)) return error;
    for (size_t i = 0; i < active.drive.wheelCount; ++i) {
        const auto& w = active.drive.wheels[i];
        if (const char* error = wheel(axes, w.motor, w.encoder)) return error;
    }
    return nullptr;
}
#endif

}  // namespace

const char* robotAxesConfig(JsonObject out) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto file = makeJsonDocument();
    if (const char* error = load(Path, file)) return error;
    return out.set(file.as<JsonObjectConst>()) ? nullptr : "NO_MEMORY";
}

const char* updateRobotAxes(JsonObjectConst body, JsonObject out) {
    if (const char* error = envelope(body, false)) return error;
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    const String path(Path);
    auto file = makeJsonDocument();
    if (const char* error = load(path, file)) return error;
    const uint32_t revision = file["revision"].as<uint32_t>();
    if (body["revision"].as<uint32_t>() != revision) return "REVISION_CONFLICT";
    bool changed = false;
    for (const auto* group : Groups) {
        if (body[group].isUnbound()) continue;
        changed |= body[group] != file[group].as<JsonVariantConst>();
        if (!file[group].set(body[group]) || file.overflowed()) return "NO_MEMORY";
    }
    const auto candidate = file.as<JsonObjectConst>();
    if (const char* error = validate(candidate)) return error;
    if (changed && revision == UINT32_MAX) return "REVISION_EXHAUSTED";
    if (changed && !file["revision"].set(revision + 1)) return "NO_MEMORY";
    if (measureJson(file) > kRobotConfigMaxBytes) return "CONFIG_TOO_LARGE";
#if FASTBEE_ENABLE_CHASSIS
    if (const char* error = boundDrive(candidate)) return error;
#endif
    if (const char* error = dependencies(candidate)) return error;
    const bool dryRun = body["dryRun"] | false;
    if (dryRun && !file["revision"].set(revision)) return "NO_MEMORY";
    // Reserve and copy the response before entering the atomic commit.
    if (!out.set(candidate)) return "NO_MEMORY";
    if (!changed || dryRun) return nullptr;
    // The route's earlier check can race a local bind. Check again while the
    // config transaction still excludes a new binding from reading the draft.
    if (robotAxesBusy()) return "AXES_BUSY";
#if FASTBEE_ENABLE_CHASSIS
    // Close the race with a local board binding that began after the route's
    // early check. Both sides use try-locks and the same storage transaction.
    if (robotMotionBusy()) return "MOTION_BUSY";
#endif
    if (!ConfigStorage::getInstance().saveImportedJSONConfig(path, file)) return "STORAGE_UNAVAILABLE";
    file.clear();
    const JsonObjectConst expected = out;
    if (load(path, file) || !(file.as<JsonObjectConst>() == expected)) return "AXES_READBACK_FAILED";
    return nullptr;
}

#if FASTBEE_ENABLE_CHASSIS
const char* preflightRobotAxesDrive(JsonObjectConst drive) {
    const auto wheels = drive["wheels"].as<JsonArrayConst>();
    if (wheels.isNull() || wheels.size() > MaxRows) return "WHEEL_COUNT_INVALID";
    if (!wheels.size()) return nullptr;  // Always allow unbinding a chassis.
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto file = makeJsonDocument();
    if (const char* error = load(Path, file)) return error;
    if (file["revision"] == 0) return nullptr;  // Legacy chassis without editable axes.
    const auto axes = file.as<JsonObjectConst>();
    for (JsonObjectConst w : wheels) {
        if (!identifier(w["motor"]) || !identifier(w["encoder"])) return "WHEEL_INVALID";
        if (const char* error = wheel(axes, w["motor"].as<const char*>(), w["encoder"].as<const char*>()))
            return error;
    }
    return dependencies(axes);
}

#if FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
const char* reviewRobotAxes(const RobotMotionBoard& board) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto file = makeJsonDocument();
    if (const char* error = load(Path, file)) return error;
    if (file["revision"] == 0) return nullptr;
    if (!board.motion.layout.count || board.motion.layout.count > MaxRows) return "AXIS_CAPACITY";
    const auto axes = file.as<JsonObjectConst>();
    for (size_t i = 0; i < board.motion.layout.count; ++i) {
        const auto& w = board.wheels[i];
        if (!std::memchr(w.pwm.consumerId, 0, sizeof(w.pwm.consumerId)) ||
            !std::memchr(w.encoderId, 0, sizeof(w.encoderId))) return "AXIS_ID_INVALID";
        if (const char* error = wheel(axes, w.pwm.consumerId, w.encoderId)) return error;
        const auto m = findRow(axes, "motors", "id", w.pwm.consumerId);
        const auto e = findRow(axes, "encoders", "id", w.encoderId);
        if (!DriveMotor::valid(w.motor) || m["slot"] != w.pwm.group * 3 + w.pwm.slot ||
            bridge(m["bridge"]) != w.motor.bridge || m["startPermille"] != w.motor.startPermille ||
            m["maxPermille"] != w.motor.maxPermille || m["slewPermillePerSec"] != w.motor.slewPermillePerSec ||
            m["deadTimeUs"] != w.motor.deadTimeUs || m["reversed"] != w.motor.reversed)
            return "AXIS_MOTOR_MISMATCH";
        if (!DrivePcnt::valid(w.counter) || e["slot"] != w.counterSlot || mode(e["mode"]) != w.counter.mode ||
            e["reversed"] != w.counter.reversed || e["pulsesPerRev"] != w.counter.pulsesPerRev ||
            e["gearRatio"].as<float>() != w.counter.gearRatio || e["maxCountsPerSec"] != w.counter.maxCountsPerSec ||
            e["glitchNs"] != w.counter.glitchNs) return "AXIS_ENCODER_MISMATCH";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        const auto p = findRow(axes, "pids", "output", w.pwm.consumerId);
        if (board.motion.closedLoop != !p.isNull()) return "AXIS_PID_MISMATCH";
        if (!p.isNull()) {
            const auto& c = board.motion.pid[i];
            if (!MotionPid::valid(c) || c.unit != MotionRpmUnit || p["unit"] != "rpm" ||
                p["source"] != w.encoderId || p["periodMs"].as<uint32_t>() * 1000 != c.periodUs ||
                p["maxAgeMs"].as<uint32_t>() * 1000 != c.maxAgeUs ||
                p["kp"].as<float>() != c.kp || p["ki"].as<float>() != c.ki || p["kd"].as<float>() != c.kd ||
                p["minimum"].as<float>() != c.minimum || p["maximum"].as<float>() != c.maximum ||
                p["integralLimit"].as<float>() != c.integralLimit) return "AXIS_PID_MISMATCH";
        }
#endif
    }
    return dependencies(axes);
}
#endif
#endif

}  // namespace FastBee::Robot
#endif
