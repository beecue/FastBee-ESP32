#pragma once
#include <ArduinoJson.h>
#include <cstring>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace FastBee {
// A persisted memory disable takes precedence over a conflicting enabled bit.
// Only an explicit enable removes both legacy keys before requesting a restart.
inline bool mqttDisabledByMemory(JsonVariantConst mqtt) {
    return (mqtt["disabled_by_memory"] | false) || (mqtt["disable_mqtt_by_memory"] | false);
}

inline bool mqttProtectionValid(JsonVariantConst mqtt) {
    if (!mqtt.is<JsonObjectConst>()) return false;
    for (const auto key : {"disabled_by_memory", "disable_mqtt_by_memory", "downgraded_by_memory"}) {
        const JsonVariantConst flag = mqtt[key];
        if (!flag.isUnbound() && !flag.is<bool>()) return false;
    }
    return true;
}

inline bool mqttMayStart(JsonVariantConst mqtt, bool legacyRoot = false) {
    // ArduinoJson converts nonempty strings (including "false") to true.
    const auto enabled = mqtt["enabled"];
    return (enabled.is<bool>() ? enabled.as<bool>() : legacyRoot && enabled.isUnbound()) &&
           mqttProtectionValid(mqtt) && !mqttDisabledByMemory(mqtt);
}

// Older partial forms may omit the switch. Retain the user's typed choice
// and require a fresh decision if the previous record is protected.
inline bool mqttSaveIntent(JsonVariantConst previous, bool supplied, std::string_view choice, bool& enabled) {
    if (!supplied) {
        if (!previous["enabled"].is<bool>() || !mqttProtectionValid(previous) ||
            mqttDisabledByMemory(previous) || (previous["downgraded_by_memory"] | false)) return false;
        enabled = previous["enabled"].as<bool>();
        return true;
    }
    if (choice != "true" && choice != "false") return false;
    enabled = choice == "true";
    return true;
}

inline bool mqttRequiresTls(JsonVariantConst mqtt) {
    if (mqtt["downgraded_by_memory"] | false) return true;
    return std::strcmp(mqtt["scheme"] | "", "mqtts") == 0 ||
        (!mqtt["scheme"].is<const char*>() && (mqtt["port"] | 1883U) == 8883U);
}
// Historical automatic downgrade is evidence of secure intent, never consent
// for plaintext. Missing/invalid restoration metadata is rejected, not guessed.
inline uint16_t mqttLegacySecurePort(JsonVariantConst mqtt) {
    if (std::strcmp(mqtt["downgraded_original_scheme"] | "", "mqtts") != 0) return 0;
    // ArduinoJson's typed default checks both the integer type and its range.
    return mqtt["downgraded_original_port"] | uint16_t{0};
}

// Never preselect the old automatic plaintext fallback on a fresh Web form.
// A missing original port must be supplied before enabling the connection.
inline const char* mqttFormScheme(JsonVariantConst mqtt) {
    return mqttRequiresTls(mqtt) ? "mqtts" : "mqtt";
}
inline uint16_t mqttFormPort(JsonVariantConst mqtt) {
    if (mqtt["downgraded_by_memory"] | false) return mqttLegacySecurePort(mqtt);
    const JsonVariantConst port = mqtt["port"];
    if (port.isUnbound()) return mqttRequiresTls(mqtt) ? 8883 : 1883;
    return port | uint16_t{0};
}
} // namespace FastBee
