#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <cctype>
#include <cstring>

#include "core/PeripheralExecution.h"
#include "core/SdRecorderConfig.h"

namespace FastBee {

inline bool extendedKeyName(const String& name) {
    if (name.isEmpty() || name.length() > 32) return false;
    for (size_t i = 0; i < name.length(); ++i) {
        const char c = name[i];
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') return false;
    }
    return true;
}

inline bool extendedHexCode(const String& code, size_t maxDigits, uint64_t& value) {
    const char* text = code.c_str();
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text += 2;
    const size_t length = std::strlen(text);
    if (!length || length > maxDigits) return false;
    value = 0;
    for (size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        const uint8_t digit = c >= '0' && c <= '9' ? c - '0' : std::tolower(c) - 'a' + 10;
        value = (value << 4) | digit;
    }
    return true;
}

inline void stripManagedSecretReferences(JsonVariant value) {
    if (value.is<JsonObject>()) {
        value.remove("secretRef");
        for (JsonPair field : value.as<JsonObject>()) {
            stripManagedSecretReferences(field.value());
        }
    } else if (value.is<JsonArray>()) {
        for (JsonVariant child : value.as<JsonArray>()) {
            stripManagedSecretReferences(child);
        }
    }
}

inline void stripManagedSecretReadbackFields(JsonVariant value, const char* const* secrets, size_t count) {
    if (value.is<JsonObject>()) {
        value.remove("secretRef");
        value.remove("secretConfigured");
        for (size_t i = 0; i < count; ++i) {
            value.remove(secrets[i]);
            value.remove(String(secrets[i]) + "Configured");
        }
        for (JsonPair field : value.as<JsonObject>()) {
            stripManagedSecretReadbackFields(field.value(), secrets, count);
        }
    } else if (value.is<JsonArray>()) {
        for (JsonVariant child : value.as<JsonArray>()) {
            stripManagedSecretReadbackFields(child, secrets, count);
        }
    }
}

inline bool validateExtendedKeyPatch(JsonVariantConst candidate, bool infrared,
                                     JsonDocument& normalized, String& error) {
    auto fail = [&](const char* code) { error = code; return false; };
    if (!candidate.is<JsonObjectConst>() || candidate.size() != 1 ||
        !candidate["keys"].is<JsonArrayConst>() || candidate["keys"].size() > 40) {
        return fail("KEYS_SCHEMA");
    }
    JsonDocument result;
    JsonArray target = result["keys"].to<JsonArray>();
    for (JsonObjectConst entry : candidate["keys"].as<JsonArrayConst>()) {
        for (JsonPairConst field : entry) {
            const String key = field.key().c_str();
            const bool valid = key == "name" || key == "code" ||
                (infrared ? key == "protocol" : key == "bits" || key == "pulse");
            if (!valid) return fail("KEY_FIELD_UNSUPPORTED");
        }
        const String name = entry["name"] | "";
        const String code = entry["code"] | "";
        if (!extendedKeyName(name)) return fail("KEY_NAME_INVALID");
        for (JsonVariantConst previous : target) if (previous["name"] == name) return fail("DUPLICATE_KEY");
        uint64_t value = 0;
        if (!extendedHexCode(code, infrared ? 16 : 8, value)) return fail("KEY_CODE_INVALID");
        JsonObject row = target.add<JsonObject>();
        row["name"] = name;
        char normalizedCode[19];
        std::snprintf(normalizedCode, sizeof(normalizedCode), infrared ? "0x%08llX" : "0x%06llX",
                      static_cast<unsigned long long>(value));
        row["code"] = normalizedCode;
        if (infrared) {
            const String protocol = entry["protocol"] | "";
            if (protocol.length() > 32) return fail("KEY_PROTOCOL_INVALID");
            row["protocol"] = protocol;
        } else {
            if (!entry["bits"].isNull() && !entry["bits"].is<uint8_t>()) return fail("KEY_BITS_INVALID");
            if (!entry["pulse"].isNull() && !entry["pulse"].is<uint16_t>()) return fail("KEY_PULSE_INVALID");
            const uint8_t bits = entry["bits"] | uint8_t(24);
            const uint16_t pulse = entry["pulse"] | uint16_t(350);
            if (bits < 12 || bits > 32 || (bits < 32 && (value >> bits))) return fail("KEY_BITS_INVALID");
            if (pulse < 80 || pulse > 2000) return fail("KEY_PULSE_INVALID");
            row["bits"] = bits;
            row["pulse"] = pulse;
        }
    }
    normalized.set(result);
    error = "";
    return true;
}

inline bool readSdRecorderFields(JsonObjectConst entry, JsonDocument& config, String& error) {
    static const char* const fields[] = {"sourceRef", "sampleSec", "maxAgeSec", "flushSec", "fileKiB", "fileCount"};
    config.clear();
    for (const char* field : fields) config[field].set(entry[field]);
    String text;
    if (!serializeJson(config, text)) {
        error = "SD_RECORD_CONFIG_SIZE";
        return false;
    }
    SdRecorderConfig parsed;
    return parseSdRecorderConfig(text, parsed, error);
}

inline bool projectIrKeysConfig(JsonVariantConst source, JsonDocument& output, String& error) {
    if (!source.is<JsonObjectConst>()) {
        error = "IR_KEYS_SOURCE_INVALID";
        return false;
    }
    JsonDocument result;
    if (source["irKeys"].isNull()) {
        result["keys"].to<JsonArray>();
    } else if (!source["irKeys"].is<JsonArrayConst>()) {
        error = "IR_KEYS_SOURCE_INVALID";
        return false;
    } else {
        result["keys"].set(source["irKeys"]);
    }
    output.set(result);
    error = "";
    return !output.overflowed();
}

inline bool projectRfKeysConfig(JsonVariantConst source, JsonDocument& output, String& error) {
    if (source.isNull()) {
        output["keys"].to<JsonArray>();
        error = "";
        return !output.overflowed();
    }
    if (!source.is<JsonArrayConst>()) {
        error = "RF_KEYS_SOURCE_INVALID";
        return false;
    }
    output["keys"].set(source);
    error = "";
    return !output.overflowed();
}

inline bool projectSdRecorderConfig(JsonVariantConst source, JsonDocument& output, String& error) {
    if (!source.is<JsonObjectConst>() || !source["rules"].is<JsonArrayConst>()) {
        error = "SD_RECORD_SOURCE_INVALID";
        return false;
    }
    JsonDocument result;
    JsonArray target = result["rules"].to<JsonArray>();
    for (JsonObjectConst rule : source["rules"].as<JsonArrayConst>()) {
        for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>()) {
            if ((action["actionType"] | 0) != static_cast<int>(ExecActionType::ACTION_SD_RECORD)) continue;
            JsonDocument config;
            if (!action["actionValue"].is<const char*>() ||
                deserializeJson(config, action["actionValue"].as<const char*>()) != DeserializationError::Ok ||
                !config.is<JsonObjectConst>()) {
                error = "SD_RECORD_CONFIG_FIELDS";
                return false;
            }
            String validation;
            SdRecorderConfig parsed;
            String text;
            if (!serializeJson(config, text) || !parseSdRecorderConfig(text, parsed, validation)) {
                error = validation;
                return false;
            }
            JsonObject row = target.add<JsonObject>();
            row["ruleId"] = rule["id"];
            for (const char* field : {"sourceRef", "sampleSec", "maxAgeSec", "flushSec", "fileKiB", "fileCount"}) {
                row[field].set(config[field]);
            }
        }
    }
    output.set(result);
    error = "";
    return true;
}

inline bool applySdRecorderConfig(JsonVariantConst source, JsonVariantConst patch,
                                  JsonDocument& output, String& error) {
    auto fail = [&](const char* code) { error = code; return false; };
    if (!source.is<JsonObjectConst>() || !source["rules"].is<JsonArrayConst>() ||
        !patch.is<JsonObjectConst>() || patch.size() != 1 || !patch["rules"].is<JsonArrayConst>()) {
        return fail("SD_RECORD_SOURCE_INVALID");
    }
    for (JsonObjectConst entry : patch["rules"].as<JsonArrayConst>()) {
        static const char* const allowed[] = {"ruleId", "sourceRef", "sampleSec", "maxAgeSec", "flushSec", "fileKiB", "fileCount"};
        if (entry.size() != 7 || !entry["ruleId"].is<const char*>()) return fail("SD_RECORD_CONFIG_FIELDS");
        for (JsonPairConst field : entry) {
            bool known = false;
            for (const char* key : allowed) known = known || field.key() == key;
            if (!known) return fail("SD_RECORD_CONFIG_FIELDS");
        }
        bool found = false;
        for (JsonObjectConst rule : source["rules"].as<JsonArrayConst>()) {
            if (rule["id"] != entry["ruleId"]) continue;
            for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>()) {
                if ((action["actionType"] | 0) == static_cast<int>(ExecActionType::ACTION_SD_RECORD)) found = true;
            }
        }
        if (!found) return fail("SD_RECORD_RULE_UNSUPPORTED");
        JsonDocument config;
        if (!readSdRecorderFields(entry, config, error)) return false;
    }
    JsonDocument result;
    if (!result.set(source)) return fail("SD_RECORD_NO_MEMORY");
    for (JsonObjectConst entry : patch["rules"].as<JsonArrayConst>()) {
        for (JsonObject rule : result["rules"].as<JsonArray>()) {
            if (rule["id"] != entry["ruleId"]) continue;
            for (JsonObject action : rule["actions"].as<JsonArray>()) {
                if ((action["actionType"] | 0) != static_cast<int>(ExecActionType::ACTION_SD_RECORD)) continue;
                JsonDocument config;
                if (!readSdRecorderFields(entry, config, error)) return false;
                String actionValue;
                if (!serializeJson(config, actionValue)) return fail("SD_RECORD_NO_MEMORY");
                action["actionValue"] = actionValue;
            }
        }
    }
    output.set(result);
    error = "";
    return true;
}

} // namespace FastBee
