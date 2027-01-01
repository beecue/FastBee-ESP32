#pragma once
#include <cstdint>
#include <string>
using String = std::string;
enum class ObservationQuality { GOOD, ERROR };
class PeriphExecManager {
public:
    struct SensorReadCache {
        String periphId = "temp", valueType = "number", value = "28.75";
        bool bindingValid = true, pendingPublication = false;
        ObservationQuality quality = ObservationQuality::GOOD;
        uint32_t configVersion = 1, maxAgeMs = 0, sampleIdentity = 52;
        uint64_t sampledAtMs = 5000;
    } entry;
    static PeriphExecManager& getInstance() {
        static PeriphExecManager manager;
        return manager;
    }
    bool isInitialized() const { return true; }
    bool lookupSensorCache(const String& id, SensorReadCache& out) {
        if (id != "temp_value") return false;
        out = entry;
        return true;
    }
};
