#pragma once
#include "core/SensorSampleMetadata.h"
#include <Arduino.h>
#include <cassert>

namespace FastBee {
struct SensorDriverCache {
    bool available = true;
    bool stale = false;
    static SensorDriverCache& instance() { static SensorDriverCache cache; return cache; }
    bool readChannel(const String& id, const char* driver, uint8_t, const char* params,
                     const char* channel, float& value, String& unit, String&, uint32_t interval,
                     uint32_t* timestamp, uint32_t epoch, const uint32_t*, SensorSampleMetadata* metadata) {
        assert(id == "pack" && !std::strcmp(driver, "INA226") && !std::strcmp(channel, "voltage"));
        assert(interval == 100 && params[0] == '{' && SensorConfigEpoch::matches(epoch));
        *timestamp = millis();
        value = 7.75f;
        unit = "V";
        metadata->quality = stale ? SensorSampleQuality::Stale : SensorSampleQuality::Good;
        return available;
    }
};
} // namespace FastBee
