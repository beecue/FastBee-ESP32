#pragma once

#include "core/PeripheralFormFields.h"

#if FASTBEE_ENABLE_CAMERA
#include <ArduinoJson.h>
#include "network/FixedJsonField.h"

namespace FastBee::Camera {

inline bool validateInstance(const PeripheralConfig& config, String& error) {
    const auto* slot = compiledSlot();
    if (config.type != PeripheralType::CAMERA || config.pinCount || !slot ||
        !slot->matches(config.params.camera.slotId)) {
        error = "CAMERA_SLOT_INVALID";
        return false;
    }
    return true;
}

inline bool setSlot(PeripheralConfig& config, std::string_view value, String& error) {
    const auto* slot = compiledSlot();
    if (config.type != PeripheralType::CAMERA || config.pinCount || !slot || value != slot->id) {
        error = "CAMERA_SLOT_INVALID";
        return false;
    }
    // Copy the immutable board value only after the complete input matched.
    std::memset(&config.params, 0, sizeof(config.params));
    std::memcpy(config.params.camera.slotId, slot->id, value.size() + 1);
    return true;
}

inline bool applyInstance(const PeripheralFormFields& form, PeripheralConfig& config,
                          bool reset, String& error) {
    if (form.has("pins") && !form.value("pins", "").isEmpty()) {
        error = "CAMERA_FIXED_WIRING";
        return false;
    }
    if (!reset && !form.has("slotId")) return validateInstance(config, error);
    const String value = form.value("slotId", "");
    return setSlot(config, {value.c_str(), value.length()}, error);
}

inline bool parseInstance(JsonObjectConst item, PeripheralConfig& config, String& error) {
    const JsonObjectConst params = item["params"].as<JsonObjectConst>();
    if (!item["pins"].is<JsonArrayConst>() || item["pins"].size() ||
        params.size() != 1 || !params["slotId"].is<const char*>()) {
        error = "CAMERA_INSTANCE_SCHEMA";
        return false;
    }
    const auto text = params["slotId"].as<JsonString>();
    return setSlot(config, {text.c_str(), text.size()}, error);
}

// Boot may encounter a binding from a newer schema or another board. Check
// before replacing the live graph, including entries beyond the profile limit.
inline bool restorableInstance(JsonObjectConst item, JsonArrayConst entries) {
    const auto* slot = compiledSlot();
    const JsonString id = item["id"].as<JsonString>();
    const JsonString name = item["name"].as<JsonString>();
    const JsonString binding = item["params"]["slotId"].as<JsonString>();
    if (!slot || item.size() != 6 || !item["enabled"].is<bool>() ||
        !item["pins"].is<JsonArrayConst>() || item["pins"].size() ||
        !item["params"].is<JsonObjectConst>() || item["params"].size() != 1 ||
        !binding.c_str() || std::string_view(binding.c_str(), binding.size()) != slot->id ||
        !id.size() || !name.size() || std::strlen(id.c_str()) != id.size() ||
        std::strlen(name.c_str()) != name.size()) return false;
    size_t matches = 0;
    for (JsonObjectConst other : entries)
        if (other["id"] == id.c_str() && ++matches > 1) return false;
    return matches == 1;
}

inline bool serializeInstance(JsonObject params, const PeripheralConfig& config) {
    const auto* slot = compiledSlot();
    return slot && config.type == PeripheralType::CAMERA && !config.pinCount &&
           slot->matches(config.params.camera.slotId) && params["slotId"].set(slot->id);
}

inline void describeSlot(JsonObject type, bool featureActive) {
    const auto* slot = compiledSlot();
    if (!slot) return;
    setFixedJsonField(type, "displayName", "摄像头");
    setFixedJsonField(type, "featureKey", "camera");
    setFixedJsonField(type, "featureActive", featureActive);
    setFixedJsonField(type, "slotId", slot->id);
    setFixedJsonField(type, "maxInstances", 1);
    JsonArray fixed = type["fixedPins"].to<JsonArray>();
    for (size_t i = 0; i < slot->count; ++i) fixed.add(slot->pins[i].gpio);
}

inline void describeInstance(JsonObject object, const PeripheralConfig& config, bool featureActive) {
    const bool valid = serializeInstance(object["params"].to<JsonObject>(), config);
    setFixedJsonField(object, "bindingValid", valid);
    setFixedJsonField(object, "feature", "camera");
    setFixedJsonField(object, "featureActive", featureActive);
}

}  // namespace FastBee::Camera
#endif
