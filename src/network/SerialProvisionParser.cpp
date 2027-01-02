#include "network/SerialProvisionParser.h"
#include <ArduinoJson.h>
#include <cstring>

namespace {
bool hex16(const char* value) {
    if (!value) return false;
    for (size_t i = 0; i < 16; ++i) {
        const char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return value[16] == '\0';
}

bool textValue(const char* value, size_t maxBytes, bool required) {
    if (!value) return !required;
    const size_t length = std::strlen(value);
    if (required && length == 0) return false;
    if (length > maxBytes) return false;
    for (size_t i = 0; i < length; ++i) {
        if (static_cast<unsigned char>(value[i]) < 0x20) return false;
    }
    return true;
}

void copy(char* destination, size_t capacity, const char* source) {
    if (!source) {
        destination[0] = '\0';
        return;
    }
    std::strncpy(destination, source, capacity - 1);
    destination[capacity - 1] = '\0';
}
}

bool parseSerialProvisionFrame(const char* data, size_t length, SerialProvisionPayload& out) {
    if (!data || length == 0 || length > 512) return false;
    JsonDocument doc;
    if (deserializeJson(doc, data, length) || !doc.is<JsonObject>()) return false;
    for (JsonPairConst field : doc.as<JsonObjectConst>()) {
        const char* key = field.key().c_str();
        if (std::strcmp(key, "fastbee") && std::strcmp(key, "op") && std::strcmp(key, "requestId") &&
            std::strcmp(key, "ssid") && std::strcmp(key, "password")) return false;
    }
    if (doc["fastbee"] != "serial-provision-v1") return false;
    const bool hello = doc["op"] == "hello";
    if (!hello && doc["op"] != "wifi.provision") return false;
    const char* requestId = doc["requestId"] | static_cast<const char*>(nullptr);
    const char* ssid = doc["ssid"] | static_cast<const char*>(nullptr);
    const char* password = doc["password"] | static_cast<const char*>(nullptr);
    out = SerialProvisionPayload{};
    if (!hex16(requestId)) return false;
    if (hello) {
        if (doc["ssid"].is<JsonVariantConst>() || doc["password"].is<JsonVariantConst>()) return false;
        out.hello = true;
        copy(out.requestId, sizeof(out.requestId), requestId);
        return true;
    }
    if (!textValue(ssid, 32, true) || !textValue(password, 64, false)) return false;
    copy(out.requestId, sizeof(out.requestId), requestId);
    copy(out.ssid, sizeof(out.ssid), ssid);
    copy(out.password, sizeof(out.password), password);
    return true;
}
