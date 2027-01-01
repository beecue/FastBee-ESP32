#include "robot/RobotRosCache.h"

#if FASTBEE_ROS_MULTI && FASTBEE_ENABLE_MICRO_ROS_SCALAR
#include "core/PeriphExecManager.h"
#include "core/SensorConfigEpoch.h"
#include <esp_timer.h>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace FastBee::Robot {
namespace {
bool convert(const char* text, MicroRosType type, MicroRosScalar& result) {
    if (!text || !*text || strnlen(text, 33) > 32) return false;
    // Reject units, localized separators, whitespace and hexadecimal literals.
    const char* p = text;
    if (*p == '-') ++p;
    if (*p < '0' || *p > '9') return false;
    if (strspn(p, "0123456789.eE+-") != strlen(p)) return false;
    errno = 0;
    char* end = nullptr;
    if (type == MicroRosType::Float32) {
        const float number = strtof(text, &end);
        if (errno || *end || !std::isfinite(number)) return false;
        result.f32 = number;
        return true;
    }
    const long number = strtol(text, &end, 10);
    if (errno || *end) return false;
    if (type == MicroRosType::Int32 && number >= INT32_MIN && number <= INT32_MAX)
        result.i32 = static_cast<int32_t>(number);
    else if (type == MicroRosType::UInt16 && number >= 0 && number <= UINT16_MAX)
        result.u16 = static_cast<uint16_t>(number);
    else if (type == MicroRosType::Bool && (number == 0 || number == 1))
        result.boolean = number != 0;
    else return false;
    return true;
}
}  // namespace

bool readRobotRosCache(const char* id, MicroRosType type, MicroRosSample& sample, uint64_t& binding) {
    if (!id || !*id || strnlen(id, 32) >= 32) return false;
    const String key(id);
    auto& rules = PeriphExecManager::getInstance();
    PeriphExecManager::SensorReadCache entry;
    if (key != id || !rules.isInitialized() || !rules.lookupSensorCache(key, entry) ||
        entry.quality != ObservationQuality::GOOD || !entry.bindingValid || entry.pendingPublication ||
        !entry.sampleIdentity || !entry.periphId.length() || entry.valueType != "number" ||
        entry.value.length() != strlen(entry.value.c_str()) || !SensorConfigEpoch::matches(entry.configVersion) ||
        (binding && binding != entry.configVersion)) return false;
    const int64_t us = esp_timer_get_time();
    if (us < 0) return false;
    const auto now = static_cast<uint64_t>(us / 1000);
    MicroRosScalar value;
    if (entry.sampledAtMs > now || now - entry.sampledAtMs > 1000 ||
        (entry.maxAgeMs && now - entry.sampledAtMs > entry.maxAgeMs) ||
        !convert(entry.value.c_str(), type, value) || !SensorConfigEpoch::matches(entry.configVersion))
        return false;
    binding = entry.configVersion;
    sample.sequence = entry.sampleIdentity;
    sample.sampledMs = static_cast<uint32_t>(entry.sampledAtMs);
    sample.scalar = value;
    return true;
}
}  // namespace FastBee::Robot
#endif
