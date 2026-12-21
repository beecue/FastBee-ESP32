#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <algorithm>

#include "network/WiFiManager.h"
#include "network/NetworkResourceConfig.h"
#include "network/NetworkResourcePins.h"
#include "utils/NetworkUtils.h"

namespace FastBee {

inline bool managedNetworkFieldAllowed(const String& key) {
    static const char* const fields[] = {"version", "secretRef", "mode", "networkType", "apSSID", "apPassword",
        "apIP", "apChannel", "apHidden", "apMaxConnections", "staSSID", "staPassword", "networks", "ipConfigType",
        "staticIP", "gateway", "subnet", "dns1", "dns2", "connectTimeout", "reconnectInterval", "maxReconnectAttempts",
        "customDomain", "enableMDNS", "conflictDetection", "failoverStrategy", "autoFailover", "conflictCheckInterval",
        "maxFailoverAttempts", "conflictThreshold", "fallbackToDHCP", "ethernet", "cellular"};
    for (const char* field : fields) if (key == field) return true;
    return false;
}

inline String managedNetworkText(JsonObjectConst candidate, const char* key, const String& fallback) {
    return candidate[key].isNull() ? fallback : String(candidate[key].as<const char*>());
}

inline bool parseManagedNetworkConfig(JsonVariantConst candidate, WiFiConfig& config, String& error) {
    auto fail = [&](const char* code) { error = code; return false; };
    if (!candidate.is<JsonObjectConst>()) return fail("NETWORK_OBJECT_REQUIRED");
    JsonObjectConst object = candidate.as<JsonObjectConst>();
    for (JsonPairConst field : object) {
        if (!managedNetworkFieldAllowed(field.key().c_str())) return fail("NETWORK_FIELD_UNSUPPORTED");
    }
    config = WiFiConfig();
    if (!candidate["mode"].isNull()) config.mode = static_cast<NetworkMode>(candidate["mode"].as<uint8_t>());
    if (!candidate["networkType"].isNull()) {
        const uint8_t raw = candidate["networkType"].as<uint8_t>();
        config.networkType = raw <= static_cast<uint8_t>(NetworkType::NET_4G)
            ? static_cast<NetworkType>(raw) : NetworkType::NET_WIFI;
    }
    config.apSSID = managedNetworkText(object, "apSSID", config.apSSID);
    config.apPassword = managedNetworkText(object, "apPassword", config.apPassword);
    config.apIP = managedNetworkText(object, "apIP", config.apIP);
    if (!candidate["apChannel"].isNull()) config.apChannel = candidate["apChannel"].as<uint8_t>();
    if (!candidate["apHidden"].isNull()) config.apHidden = candidate["apHidden"].as<bool>();
    if (!candidate["apMaxConnections"].isNull()) config.apMaxConnections = candidate["apMaxConnections"].as<uint8_t>();
    config.staSSID = managedNetworkText(object, "staSSID", config.staSSID);
    config.staPassword = managedNetworkText(object, "staPassword", config.staPassword);
    if (!candidate["ipConfigType"].isNull()) config.ipConfigType = static_cast<IPConfigType>(candidate["ipConfigType"].as<uint8_t>());
    config.staticIP = managedNetworkText(object, "staticIP", config.staticIP);
    config.gateway = managedNetworkText(object, "gateway", config.gateway);
    config.subnet = managedNetworkText(object, "subnet", config.subnet);
    config.dns1 = managedNetworkText(object, "dns1", config.dns1);
    config.dns2 = managedNetworkText(object, "dns2", config.dns2);
    if (!candidate["connectTimeout"].isNull()) config.connectTimeout = candidate["connectTimeout"].as<uint32_t>();
    if (!candidate["reconnectInterval"].isNull()) config.reconnectInterval = candidate["reconnectInterval"].as<uint32_t>();
    if (!candidate["maxReconnectAttempts"].isNull()) config.maxReconnectAttempts = candidate["maxReconnectAttempts"].as<uint8_t>();
    config.customDomain = managedNetworkText(object, "customDomain", config.customDomain);
    if (!candidate["enableMDNS"].isNull()) config.enableMDNS = candidate["enableMDNS"].as<bool>();
    if (!candidate["conflictDetection"].isNull()) config.conflictDetection = static_cast<IPConflictMode>(candidate["conflictDetection"].as<uint8_t>());
    if (!candidate["failoverStrategy"].isNull()) config.failoverStrategy = static_cast<IPFailoverStrategy>(candidate["failoverStrategy"].as<uint8_t>());
    if (!candidate["autoFailover"].isNull()) config.autoFailover = candidate["autoFailover"].as<bool>();
    if (!candidate["conflictCheckInterval"].isNull()) config.conflictCheckInterval = candidate["conflictCheckInterval"].as<uint16_t>();
    if (!candidate["maxFailoverAttempts"].isNull()) config.maxFailoverAttempts = candidate["maxFailoverAttempts"].as<uint8_t>();
    if (!candidate["conflictThreshold"].isNull()) config.conflictThreshold = candidate["conflictThreshold"].as<uint8_t>();
    if (!candidate["fallbackToDHCP"].isNull()) config.fallbackToDHCP = candidate["fallbackToDHCP"].as<bool>();

    if (!candidate["networks"].isNull()) {
        if (!candidate["networks"].is<JsonArrayConst>() || candidate["networks"].size() > 3) {
            return fail("NETWORK_COUNT_INVALID");
        }
        for (JsonObjectConst item : candidate["networks"].as<JsonArrayConst>()) {
            for (JsonPairConst field : item) {
                if (field.key() != "ssid" && field.key() != "password" && field.key() != "priority") {
                    return fail("NETWORK_FIELD_UNSUPPORTED");
                }
            }
            const String ssid = item["ssid"] | "";
            if (!NetworkUtils::isValidSSID(ssid)) return fail("NETWORK_SSID_INVALID");
            WiFiNetwork network;
            network.ssid = ssid;
            network.password = item["password"] | "";
            network.priority = item["priority"] | static_cast<uint8_t>(config.networks.size());
            config.networks.push_back(network);
        }
        for (auto current = config.networks.begin(); current != config.networks.end(); ++current) {
            for (auto position = current; position != config.networks.begin(); --position) {
                auto previous = position - 1;
                if (previous->priority <= position->priority) break;
                std::iter_swap(position, previous);
            }
        }
    }
    if (!candidate["ethernet"].isNull() &&
        !parseEthernetResourcePins(candidate["ethernet"].as<JsonObjectConst>(), config.ethernet, error)) {
        return false;
    }
    if (!candidate["cellular"].isNull()) {
        if (!parseCellularResourcePins(candidate["cellular"].as<JsonObjectConst>(), config.cellular, error)) {
            return false;
        }
        if (!candidate["cellular"]["baudRate"].isNull()) config.cellular.baudRate = candidate["cellular"]["baudRate"].as<uint32_t>();
        config.cellular.apn = managedNetworkText(candidate["cellular"].as<JsonObjectConst>(), "apn", config.cellular.apn);
    }
    return validateNetworkResourceConfig(config, error);
}

} // namespace FastBee
