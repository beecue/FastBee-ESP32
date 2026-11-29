#include "network/SerialProvisioningService.h"
#include "network/SerialProvisionParser.h"
#include "network/NetworkManager.h"
#include "network/DNSManager.h"
#include "core/FeatureFlags.h"
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>

namespace {
String jsonText(JsonDocument& doc) {
    String result;
    serializeJson(doc, result);
    return result;
}

String deviceIdFromConfig() {
    File file = LittleFS.open("/config/device.json", "r");
    if (!file) return "";
    JsonDocument doc;
    if (deserializeJson(doc, file)) return "";
    return doc["deviceId"].as<String>();
}

bool hasProvisionEnvelope(const char* frame) {
    return frame && std::strstr(frame, "serial-provision-v1");
}

struct PayloadWiper {
    explicit PayloadWiper(SerialProvisionPayload& value) : payload(value) {}
    ~PayloadWiper() { std::memset(&payload, 0, sizeof(payload)); }
    SerialProvisionPayload& payload;
};
}

bool SerialProvisioningService::begin(FBNetworkManager& manager) {
#if FASTBEE_ENABLE_SERIAL_PROVISION
    manager_ = &manager;
    active_ = true;
    terminalConnected_ = false;
    startedMs_ = millis();
    rxLength_ = 0;
    discardFrame_ = false;
    requestId_[0] = '\0';
    lastResult_ = "";
    std::memset(rx_, 0, sizeof(rx_));
    return true;
#else
    return false;
#endif
}

bool SerialProvisioningService::allowed() const {
    if (!active_ || WiFi.status() == WL_CONNECTED) return false;
    const wifi_mode_t mode = WiFi.getMode();
    return mode == WIFI_MODE_STA || mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA;
}

bool SerialProvisioningService::acceptsRequests() const {
    return !terminalConnected_ && allowed() &&
        static_cast<uint32_t>(millis() - startedMs_) < 600000UL;
}

bool SerialProvisioningService::beginWhenStaConnected() {
    return WiFi.status() != WL_CONNECTED;
}

void SerialProvisioningService::update() {
#if FASTBEE_ENABLE_SERIAL_PROVISION
    if (!active_ || terminalConnected_) return;
    if (manager_ && manager_->getWifiProvisioningState() == FBNetworkManager::WifiProvisioningState::CONNECTED) {
        respondStatus();
        return;
    }
    if (manager_ && manager_->getWifiProvisioningState() == FBNetworkManager::WifiProvisioningState::CONNECTING) {
        respondStatus();
        return;
    }
    if (!acceptsRequests()) {
        if (requestId_[0] != '\0' && lastResult_.indexOf("\"state\":\"failed\"") < 0) {
            JsonDocument doc;
            doc["fastbee"] = "serial-provision-v1";
            doc["requestId"] = requestId_;
            doc["state"] = "failed";
            doc["errorCode"] = "TIMEOUT";
            finish(jsonText(doc), true);
        }
        else {
            stop();
        }
        return;
    }
    size_t budget = 128;
    while (budget-- > 0 && Serial.available() > 0) {
        const int value = Serial.read();
        if (value < 0) break;
        const char c = static_cast<char>(value);
        if (c == '\r') continue;
        if (c == '\n') {
            if (discardFrame_) {
                discardFrame_ = false;
            }
            else if (rxLength_ > 0) {
                if (hasProvisionEnvelope(rx_)) {
                    SerialProvisionPayload payload;
                    PayloadWiper wipe(payload);
                    if (parseSerialProvisionFrame(rx_, rxLength_, payload)) {
                        respond(payload, true, "");
                    }
                    else {
                        respond(payload, false, "INVALID_ARGUMENT");
                    }
                }
            }
            rxLength_ = 0;
            std::memset(rx_, 0, sizeof(rx_));
            continue;
        }
        if (discardFrame_) continue;
        if (rxLength_ >= 512) {
            if (hasProvisionEnvelope(rx_)) {
                SerialProvisionPayload payload;
                respond(payload, false, "FRAME_TOO_LARGE");
            }
            discardFrame_ = true;
            rxLength_ = 0;
            std::memset(rx_, 0, sizeof(rx_));
            continue;
        }
        rx_[rxLength_++] = c;
        rx_[rxLength_] = '\0';
    }
    respondStatus();
#else
    return;
#endif
}

String SerialProvisioningService::frame(const char* requestId, const char* state, const char* errorCode,
                                        bool identity, bool ipAddress) const {
    JsonDocument doc;
    doc["fastbee"] = "serial-provision-v1";
    doc["requestId"] = requestId;
    doc["state"] = state;
    if (errorCode) doc["errorCode"] = errorCode;
    if (identity) {
        doc["deviceId"] = deviceIdFromConfig();
        doc["mdnsDomain"] = mdnsDomain();
    }
    if (ipAddress) doc["ipAddress"] = WiFi.localIP().toString();
    return jsonText(doc);
}

void SerialProvisioningService::respond(const SerialProvisionPayload& payload, bool accepted, const String& errorCode) {
    if (std::strcmp(requestId_, payload.requestId) == 0 && !lastResult_.isEmpty()) {
        Serial.println(lastResult_);
        return;
    }
    if (accepted && payload.hello) {
        std::strncpy(requestId_, payload.requestId, sizeof(requestId_) - 1);
        requestId_[sizeof(requestId_) - 1] = '\0';
        finish(frame(requestId_, "ready", nullptr, true));
        return;
    }
    if (accepted && manager_->getWifiProvisioningState() == FBNetworkManager::WifiProvisioningState::CONNECTING) {
        Serial.println(frame(payload.requestId, "failed", "PROVISION_IN_PROGRESS"));
        return;
    }
    std::strncpy(requestId_, payload.requestId, sizeof(requestId_) - 1);
    requestId_[sizeof(requestId_) - 1] = '\0';
    if (!accepted) {
        finish(frame(requestId_, "failed", errorCode.c_str()));
        return;
    }
    String error;
    if (!manager_->beginWifiProvisioning(payload.ssid, payload.password, error)) {
        finish(frame(requestId_, "failed", error.isEmpty() ? "PROVISION_REJECTED" : error.c_str()));
        return;
    }
    lastResult_ = "";
    respondStatus();
}

void SerialProvisioningService::respondStatus() {
    if (!manager_ || terminalConnected_) return;
    const auto state = manager_->getWifiProvisioningState();
    if (state == FBNetworkManager::WifiProvisioningState::IDLE || lastResult_.isEmpty() &&
        state != FBNetworkManager::WifiProvisioningState::CONNECTING) return;
    if (state == FBNetworkManager::WifiProvisioningState::CONNECTING && !lastResult_.isEmpty()) return;
    if (state == FBNetworkManager::WifiProvisioningState::FAILED &&
        lastResult_.indexOf("\"state\":\"failed\"") >= 0) return;
    if (state == FBNetworkManager::WifiProvisioningState::CONNECTING) {
        lastResult_ = frame(requestId_, "connecting");
        Serial.println(lastResult_);
        return;
    }
    if (state == FBNetworkManager::WifiProvisioningState::CONNECTED) {
        finish(frame(requestId_, "connected", nullptr, true, true), true);
        return;
    }
    if (state == FBNetworkManager::WifiProvisioningState::FAILED) {
        finish(frame(requestId_, "failed", manager_->getWifiProvisioningError().c_str()));
    }
}

String SerialProvisioningService::mdnsDomain() const {
    if (!manager_ || !manager_->getDNSManager()) return "";
    String hostname = manager_->getDNSManager()->getActualHostname();
    return hostname.isEmpty() ? manager_->getDNSManager()->getCustomDomain() : hostname;
}

void SerialProvisioningService::finish(const String& result, bool stop) {
    lastResult_ = result;
    Serial.println(lastResult_);
    terminalConnected_ = stop && result.indexOf("\"state\":\"connected\"") >= 0;
    if (stop) active_ = false;
}

void SerialProvisioningService::stop() {
    active_ = false;
    rxLength_ = 0;
    discardFrame_ = false;
    std::memset(rx_, 0, sizeof(rx_));
}
