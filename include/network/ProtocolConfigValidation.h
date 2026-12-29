#ifndef PROTOCOL_CONFIG_VALIDATION_H
#define PROTOCOL_CONFIG_VALIDATION_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include <cstring>
#include "protocols/ModbusRegisterMapping.h"
#include "protocols/ModbusReadOnlySlave.h"
#include "protocols/MqttTopicPath.h"
#include "systems/ConfigMigrationModbus.h"

namespace FastBee {

inline bool protocolError(String& error, const char* code) {
    error = code;
    return false;
}

inline bool protocolBoolean(JsonObjectConst object, const char* key) {
    const auto value = object[key];
    return value.isUnbound() || value.is<bool>();
}

// Partial updates may omit fields. Present nulls, strings, booleans, floats
// and out-of-range integers must never silently select a default.
inline bool protocolUint16(JsonVariantConst value, uint16_t minimum, uint16_t maximum) {
    if (value.isUnbound()) return true;
    if (!value.is<uint16_t>()) return false;
    const auto number = value.as<uint16_t>();
    return number >= minimum && number <= maximum;
}

inline bool protocolText(JsonVariantConst value, size_t maxBytes = 4096, bool allowEmpty = true) {
    if (value.isNull()) return true;
    const auto text = value.as<JsonString>();
    return text && (allowEmpty || text.size() > 0) && text.size() <= maxBytes &&
           text.size() == std::strlen(text.c_str());
}

inline bool validOptionalMqttTopic(JsonVariantConst value, bool publish, bool allowEmpty) {
    if (value.isNull()) return true;
    const String topic = value.as<const char*>();
    if (!protocolText(value, UINT16_MAX, allowEmpty)) return false;
    if (allowEmpty && topic.isEmpty()) return true;
    return validMqttTopicText(topic, publish);
}

inline bool protocolMqttTopics(JsonObjectConst mqtt, const char* key, String& error) {
    if (!mqtt.containsKey(key)) return true;
    const auto topics = mqtt[key].as<JsonArrayConst>();
    if (topics.isNull() || topics.size() > 32) return protocolError(error, "MQTT_TOPICS_INVALID");
    for (JsonVariantConst entry : topics) {
        if (!entry.is<JsonObjectConst>()) return protocolError(error, "MQTT_TOPICS_INVALID");
        const auto topic = entry.as<JsonObjectConst>();
        if (!validOptionalMqttTopic(topic["topic"], std::strcmp(key, "publishTopics") == 0, true) ||
            !protocolUint16(topic["qos"], 0, 2) ||
            !protocolUint16(topic["topicType"], 0, 7) ||
            !protocolBoolean(topic, "retain") || !protocolBoolean(topic, "enabled") ||
            !protocolBoolean(topic, "autoPrefix")) return protocolError(error, "MQTT_TOPICS_INVALID");
        for (JsonPairConst field : topic) {
            const String name = field.key().c_str();
            if (name != "topic" && name != "qos" && name != "retain" && name != "enabled" &&
                name != "autoPrefix" && name != "topicType") return protocolError(error, "CONFIG_UNKNOWN_FIELD");
        }
    }
    return true;
}

// Storage and rollback can contain legacy QoS values. On writes only carry
// them over once per matching topic, even when the list has been reordered.
inline bool mqttTopicQosAllowed(JsonArrayConst topics, JsonArrayConst previous, bool publish) {
    if (topics.size() > 32) return false;
    uint32_t used = 0;
    for (JsonObjectConst topic : topics) {
        if (topic.isNull() || (topic.containsKey("qos") && !topic["qos"].is<uint8_t>())) return false;
        const uint8_t qos = topic["qos"] | 0;
        if (qos <= (publish ? 0 : 1)) continue;
        uint32_t bit = 1, match = 0;
        for (JsonObjectConst old : previous) {
            if (!(used & bit) && old["qos"] == qos && old["topic"] == topic["topic"]) {
                match = bit;
                break;
            }
            bit <<= 1;
        }
        if (!match) return false;
        used |= match;
    }
    return true;
}

inline bool mqttQosUpdateAllowed(JsonVariantConst mqtt, JsonVariantConst previous) {
    return ((mqtt["publishQos"] | 0) == 0 ||
            (mqtt["publishQos"] == previous["publishQos"] &&
             mqtt["publishTopic"] == previous["publishTopic"])) &&
           mqttTopicQosAllowed(mqtt["publishTopics"], previous["publishTopics"], true) &&
           mqttTopicQosAllowed(mqtt["subscribeTopics"], previous["subscribeTopics"], false);
}

inline bool validateMqttCandidate(JsonVariantConst value, String& error) {
    if (value.isNull()) return true;
    if (!value.is<JsonObjectConst>()) return protocolError(error, "MQTT_SCHEMA_INVALID");
    const auto mqtt = value.as<JsonObjectConst>();
    static const char* const fields[] = {
        "enabled","scheme","server","port","clientId","username","password","topicPrefix",
        "otaBaseUrl","subscribeTopic","keepAlive","autoReconnect","authType","deviceNum",
        "productId","userId","mqttSecret","authCode","ntpServer","willTopic","willPayload",
        "willQos","willRetain","longitude","latitude","iccid","cardPlatformId","summary",
        "publishTopics","subscribeTopics","publishTopic","publishQos","publishRetain",
        "connectionTestOnly","connectionTestId","disabled_by_memory","disable_mqtt_by_memory",
        "downgraded_by_memory","downgraded_original_scheme","downgraded_original_port",
    };
    for (JsonPairConst field : mqtt) {
        bool known = false;
        for (const char* name : fields) known = known || field.key() == name;
        if (!known) return protocolError(error, "CONFIG_UNKNOWN_FIELD");
    }
    if (mqtt.containsKey("scheme")) {
        const char* scheme = mqtt["scheme"].as<const char*>();
        if (!scheme || (std::strcmp(scheme, "mqtt") && std::strcmp(scheme, "mqtts")))
            return protocolError(error, "MQTT_SCHEME_INVALID");
    }
    if (!protocolUint16(mqtt["port"], 1, UINT16_MAX))
        return protocolError(error, "MQTT_PORT_INVALID");
    if (!protocolUint16(mqtt["authType"], 0, 1))
        return protocolError(error, "MQTT_AUTH_TYPE_INVALID");
    if (!protocolUint16(mqtt["keepAlive"], 1, UINT16_MAX))
        return protocolError(error, "MQTT_KEEP_ALIVE_INVALID");
    if (!protocolUint16(mqtt["willQos"], 0, 2))
        return protocolError(error, "MQTT_WILL_QOS_INVALID");
    for (const char* key : {"enabled","autoReconnect","willRetain","retain","connectionTestOnly",
                            "disabled_by_memory","disable_mqtt_by_memory","downgraded_by_memory"}) {
        if (!protocolBoolean(mqtt, key)) return protocolError(error, "MQTT_TYPE_INVALID");
    }
    for (const char* key : {"server","clientId","username","password","topicPrefix","otaBaseUrl",
                            "subscribeTopic","deviceNum","productId","userId","mqttSecret","authCode",
                            "ntpServer","willTopic","willPayload","iccid","summary","connectionTestId"}) {
        if (!protocolText(mqtt[key])) return protocolError(error, "MQTT_TYPE_INVALID");
    }
    if (mqtt.containsKey("publishTopic") &&
        (mqtt["publishTopic"].isNull() || !validOptionalMqttTopic(mqtt["publishTopic"], true, false)))
        return protocolError(error, "MQTT_PUBLISH_TOPIC_INVALID");
    if (!validOptionalMqttTopic(mqtt["subscribeTopic"], false, true) ||
        !validOptionalMqttTopic(mqtt["willTopic"], true, true) ||
        !validOptionalMqttTopic(mqtt["topicPrefix"], true, true))
        return protocolError(error, "MQTT_TOPIC_INVALID");
    if (mqtt.containsKey("downgraded_original_scheme")) {
        const char* scheme = mqtt["downgraded_original_scheme"].as<const char*>();
        if (!scheme || (std::strcmp(scheme, "mqtt") && std::strcmp(scheme, "mqtts")))
            return protocolError(error, "MQTT_SCHEME_INVALID");
    }
    if (!protocolUint16(mqtt["downgraded_original_port"], 1, UINT16_MAX))
        return protocolError(error, "MQTT_PORT_INVALID");
    if ((mqtt["connectionTestOnly"] | false) && String(mqtt["connectionTestId"] | "").isEmpty())
        return protocolError(error, "MQTT_TEST_ID_REQUIRED");
    if (mqtt.containsKey("cardPlatformId") && !mqtt["cardPlatformId"].is<int32_t>())
        return protocolError(error, "MQTT_TYPE_INVALID");
    if ((mqtt.containsKey("longitude") && !mqtt["longitude"].is<double>()) ||
        (mqtt.containsKey("latitude") && !mqtt["latitude"].is<double>()) ||
        !protocolUint16(mqtt["publishQos"], 0, 2) ||
        (mqtt.containsKey("publishRetain") && !mqtt["publishRetain"].is<bool>()))
        return protocolError(error, "MQTT_TYPE_INVALID");
    return protocolMqttTopics(mqtt, "publishTopics", error) &&
           protocolMqttTopics(mqtt, "subscribeTopics", error);
}

inline bool validateModbusCandidate(JsonVariantConst value, String& error) {
    if (value.isNull()) return true;
    if (!value.is<JsonObjectConst>()) return protocolError(error, "MODBUS_SCHEMA_INVALID");
    const auto rtu = value.as<JsonObjectConst>();
    if (!protocolBoolean(rtu, "enabled")) return protocolError(error, "MODBUS_TYPE_INVALID");
    if (!rtu.containsKey("mode") && rtu.containsKey("slaveSourceRef"))
        return protocolError(error, "MODBUS_MODE_INVALID");
    if (rtu.containsKey("mode")) {
        const char* mode = rtu["mode"].as<const char*>();
        if (!mode || !protocolText(rtu["mode"], 6, false) ||
            (std::strcmp(mode, "master") && std::strcmp(mode, "slave")))
            return protocolError(error, "MODBUS_MODE_INVALID");
        // Keep inactive profiles readable on a downgraded device. Capability
        // and runtime admission are enforced at update/start, not on reads.
        if (!std::strcmp(mode, "slave") && (rtu["enabled"] | true)) {
            const auto source = rtu["slaveSourceRef"].as<JsonString>();
            if (!rtu.containsKey("slaveAddress") || !protocolUint16(rtu["slaveAddress"], 1, 247))
                return protocolError(error, "MODBUS_SLAVE_ADDRESS_INVALID");
            if (!source || !RtuSlave::validSource(source.c_str(), source.size()))
                return protocolError(error, "MODBUS_SLAVE_SOURCE_INVALID");
            if ((rtu.containsKey("dePin") && rtu["dePin"] != -1) ||
                !rtu["peripheralId"].is<JsonString>() || !protocolText(rtu["peripheralId"], 80, false))
                return protocolError(error, "MODBUS_SLAVE_UART_INVALID");
        }
    }
    if (!protocolUint16(rtu["transferType"], 0, 1))
        return protocolError(error, "MODBUS_TRANSFER_TYPE_INVALID");
    if (!protocolText(rtu["peripheralId"], 80)) return protocolError(error, "MODBUS_TYPE_INVALID");
    for (const char* key : {"dePin","txPin","rxPin"}) {
        if (rtu.containsKey(key) && !rtu[key].is<int32_t>()) return protocolError(error, "MODBUS_TYPE_INVALID");
    }
    for (const char* key : {"slaveAddress","baudRate","responseTimeout","interFrameDelay"}) {
        if (rtu.containsKey(key) && !rtu[key].is<uint32_t>()) return protocolError(error, "MODBUS_TYPE_INVALID");
    }
    ConfigMigration::ModbusReviewGraph graph;
    if (!ConfigMigration::readModbusReviewGraph(rtu, graph)) return protocolError(error, "MODBUS_SCHEMA_INVALID");
    if (rtu.containsKey("master") && !rtu["master"].is<JsonObjectConst>())
        return protocolError(error, "MODBUS_SCHEMA_INVALID");
    const auto tasks = rtu["master"]["tasks"].as<JsonArrayConst>();
    if (tasks.size() > Protocols::MODBUS_MAX_POLL_TASKS) return protocolError(error, "MODBUS_CAPACITY_INVALID");
    for (JsonVariantConst entry : tasks) {
        if (!entry.is<JsonObjectConst>()) return protocolError(error, "MODBUS_TASK_INVALID");
        const auto task = entry.as<JsonObjectConst>();
        if (!protocolUint16(task["slaveAddress"], 1, 247) ||
            !protocolUint16(task["functionCode"], 1, 4) ||
            !protocolUint16(task["pollInterval"], 0, UINT16_MAX) ||
            !protocolUint16(task["startAddress"], 0, UINT16_MAX) ||
            !protocolUint16(task["quantity"], 1, Protocols::MODBUS_MAX_REGISTERS_PER_READ) ||
            !protocolBoolean(task, "enabled") || !protocolText(task["name"], 96) ||
            !protocolText(task["label"], 96) || !validModbusTaskMappings(task))
            return protocolError(error, "MODBUS_TASK_INVALID");
    }
    const auto devices = rtu["master"]["devices"].as<JsonArrayConst>();
    if (devices.size() > Protocols::MODBUS_MAX_SUB_DEVICES) return protocolError(error, "MODBUS_CAPACITY_INVALID");
    for (JsonVariantConst entry : devices) {
        if (!entry.is<JsonObjectConst>()) return protocolError(error, "MODBUS_DEVICE_INVALID");
        const auto device = entry.as<JsonObjectConst>();
        if (!protocolText(device["name"], 96) || !protocolText(device["sensorId"], 80) ||
            !protocolText(device["deviceType"], 16, false) || !protocolBoolean(device, "enabled") ||
            !protocolUint16(device["slaveAddress"], 1, 247) ||
            !protocolUint16(device["channelCount"], 1, UINT8_MAX) ||
            !protocolUint16(device["controlProtocol"], 0, 1) ||
            !protocolUint16(device["pwmResolution"], 1, 16))
            return protocolError(error, "MODBUS_DEVICE_INVALID");
    }
    return true;
}

inline bool validateProtocolConfigDocument(JsonVariantConst document, String& error) {
    error = "";
    if (!document.is<JsonObjectConst>()) return protocolError(error, "PROTOCOL_SCHEMA_INVALID");
    const auto root = document.as<JsonObjectConst>();
    for (JsonPairConst field : root) {
        const String key = field.key().c_str();
        if (key != "version" && key != "mqtt" && key != "modbusRtu" && key != "coap" &&
            key != "tcp" && key != "http" && key != "remote" && key != "remoteChannels" &&
            key != "weatherSources" && key != "screenWeatherVersion" && key != "screenWeatherRevision" &&
            key != "screenWeatherMigration") return protocolError(error, "CONFIG_UNKNOWN_FIELD");
        if (key == "version" && !field.value().is<int32_t>()) return protocolError(error, "PROTOCOL_VERSION_INVALID");
        if ((key == "coap" || key == "tcp" || key == "http" || key == "remote" || key == "screenWeatherMigration") &&
            !field.value().is<JsonObjectConst>()) return protocolError(error, "PROTOCOL_SECTION_INVALID");
        if ((key == "remoteChannels" || key == "weatherSources") &&
            !field.value().is<JsonArrayConst>()) return protocolError(error, "PROTOCOL_SECTION_INVALID");
        if ((key == "screenWeatherVersion" || key == "screenWeatherRevision") &&
            !field.value().is<uint32_t>()) return protocolError(error, "PROTOCOL_SECTION_INVALID");
    }
    return validateMqttCandidate(root["mqtt"], error) && validateModbusCandidate(root["modbusRtu"], error);
}

} // namespace FastBee

#endif // PROTOCOL_CONFIG_VALIDATION_H
