import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
HANDLER = (ROOT / "src/network/handlers/ProtocolRouteHandler.cpp").read_text(encoding="utf-8")
MQTT_RUNTIME = (ROOT / "src/protocols/MQTTClient.cpp").read_text(encoding="utf-8")
FULL_LOADER = (ROOT / "web-src/modules/runtime/protocol/protocol-config.js").read_text(encoding="utf-8")
LITE_LOADER = (ROOT / "web-src/modules/runtime/protocol/protocol-lite-config.js").read_text(encoding="utf-8")
MQTT_UI = (ROOT / "web-src/modules/runtime/protocol/mqtt-config.js").read_text(encoding="utf-8")


def function_body(source, signature, next_signature):
    start = source.index(signature)
    end = source.index(next_signature, start)
    return source[start:end]


class MqttOtaConfigContractTests(unittest.TestCase):
    def test_legacy_topics_survive_compact_get_and_form_save_with_and_without_ota(self):
        # Compile the real route helpers and JSON field writers. Only the
        # firmware-specific PSRAM allocator is replaced by the host allocator.
        validation = (ROOT / "include/network/ProtocolConfigValidation.h").read_text(encoding="utf-8")
        source = '''#include "network/FixedJsonField.h"
#include <cassert>
namespace FastBee {
JsonDocument makeJsonDocument() { return JsonDocument(); }
''' + function_body(validation, "inline bool mqttTopicQosAllowed(", "inline bool mqttQosUpdateAllowed(") + "}\n"
        source += function_body(HANDLER, "constexpr int MQTT_TOPIC_TYPE_OTA_UPGRADE", "template <typename T>")
        source += function_body(HANDLER, "void ensureFastBeeOtaTopic(", "void ensureFastBeeOtaTopics(")
        normalize = function_body(HANDLER, "void ensureFastBeeOtaTopics(", "bool validateOtaBaseUrl(")
        for ota in (0, 1):
            source += f"#define FASTBEE_ENABLE_OTA {ota}\nnamespace ota{ota} {{\n" + normalize + "}\n#undef FASTBEE_ENABLE_OTA\n"
        source += function_body(HANDLER, "void copyMqttTopicList(", "void sendCompactMqttConfigFromFile(")
        source += r'''
int main() {
    for (bool ota : {false, true}) {
        const auto normalize = ota ? ota1::ensureFastBeeOtaTopics : ota0::ensureFastBeeOtaTopics;
        JsonDocument stored;
        assert(!deserializeJson(stored, R"({"publishTopic":"/up","publishQos":2,"publishRetain":true,"subscribeTopic":"/down"})"));
        auto mqtt = stored.as<JsonObject>();
        normalize(mqtt);
        for (bool publish : {false, true}) {
            const char* key = publish ? "publishTopics" : "subscribeTopics";
            JsonDocument form;
            copyMqttTopicList(form.to<JsonArray>(), mqtt[key], publish);
            assert(form.size() == (ota ? 2U : 1U));
            assert(form[0]["topic"] == (publish ? "/up" : "/down"));
            assert(form[0]["autoPrefix"] == false && form[0]["qos"] == (publish ? 2 : 0));
            assert(form[0]["topicType"] == (publish ? 0 : 1));
            if (publish) assert(form[0]["retain"] == true);
            std::string input;
            serializeJson(form, input);
            assert(updateMqttTopics(mqtt, key, String(input.c_str()), publish));
            normalize(mqtt);
            assert(mqtt[key].size() == form.size() && mqtt[key][0]["topic"] == form[0]["topic"]);
            assert(mqtt[key][0]["autoPrefix"] == false && mqtt[key][0]["qos"] == form[0]["qos"]);
        }
        assert(mqtt["publishTopic"] == "/up" && mqtt["subscribeTopic"] == "/down");
        assert(!updateMqttTopics(mqtt, "publishTopics", R"([{"topic":"/new","qos":2}])", true));
        assert(mqtt["publishTopics"][0]["topic"] == "/up");
        assert(updateMqttTopics(mqtt, "subscribeTopics", R"([{"topic":"/new","autoPrefix":true,"qos":1}])", false));
        normalize(mqtt);
        assert(mqtt["subscribeTopics"][0]["topic"] == "/new" && mqtt["subscribeTopics"][0]["autoPrefix"] == true);
        assert(mqtt["subscribeTopics"].size() == (ota ? 2U : 1U));
    }
}
'''
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        env = dict(os.environ)
        env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH", "")
        library = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h")).parent
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-mqtt-topics-", dir=ROOT / "tmp") as folder:
            cpp = Path(folder) / "topics.cpp"
            cpp.write_text(source, encoding="utf-8")
            binary = Path(folder) / "topics.exe"
            subprocess.run([compiler, "-std=c++17", "-DUNIT_TEST", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=1",
                            "-DARDUINOJSON_ENABLE_ARDUINO_STREAM=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                            "-I" + str(ROOT / "test/mocks"), "-I" + str(ROOT / "include"), "-I" + str(library),
                            "-include", str(ROOT / "test/unit/cpp/fixed_json_document_prelude.h"),
                            str(cpp), str(ROOT / "src/network/FixedJsonField.cpp"), "-o", str(binary)],
                           env=env, check=True, timeout=120)
            subprocess.run([str(binary)], env=env, check=True, timeout=20)

    def test_compact_and_full_get_apply_the_same_legacy_ota_migration(self):
        compact = function_body(
            HANDLER,
            "void sendCompactMqttConfigFromFile",
            "void sendRedactedProtocolConfigFromFile",
        )
        full = function_body(
            HANDLER,
            "void sendRedactedProtocolConfigFromFile",
            "void copyModbusTaskSummary",
        )
        self.assertIn("ensureFastBeeOtaTopics(mqttIn);", compact)
        self.assertIn("ensureFastBeeOtaTopics(mqtt);", full)
        self.assertIn('source["mqtt"].as<JsonObject>()', compact)
        self.assertIn('config["mqtt"].as<JsonObject>()', full)
        self.assertIn("if (mqttIn.isNull())", compact)
        self.assertIn("if (mqtt.isNull())", full)
        self.assertNotIn(
            'JsonObject mqttIn = source["mqtt"].to<JsonObject>();', compact
        )
        self.assertNotIn(
            'JsonObject mqtt = config["mqtt"].to<JsonObject>();', full
        )

    def test_legacy_migration_matches_runtime_complete_no_prefix_topics(self):
        helper = function_body(
            HANDLER,
            "void ensureFastBeeOtaTopic(",
            "void ensureFastBeeOtaTopics(",
        )
        for topic in (
            "/{deviceNum}/http/upgrade/reply",
            "/{deviceNum}/http/upgrade/set",
        ):
            self.assertIn(topic, HANDLER)
            self.assertIn(topic, MQTT_RUNTIME)
        self.assertIn('FastBee::setFixedJsonField(topic, "autoPrefix", false);', helper)
        default_pos = helper.index("JsonObject topic = topics.add")
        self.assertNotIn('topic["enabled"]', helper[:default_pos])
        self.assertNotIn('FastBee::setFixedJsonField(topic, "enabled",', helper[:default_pos])
        self.assertIn('FastBee::setFixedJsonField(topic, "enabled", true);', helper[default_pos:])

    def test_runtime_ota_matching_uses_resolved_paths_and_removes_duplicates(self):
        normalizer = function_body(
            MQTT_RUNTIME,
            "void MQTTClient::normalizeFastBeeOtaTopics()",
            "void MQTTClient::mqttCallback",
        )
        lookup = function_body(
            MQTT_RUNTIME,
            "int MQTTClient::findFastBeeOtaReplyTopicIndex(MqttTopicType topicType) const",
            "bool MQTTClient::hasUsableFastBeeOtaReplyTopic(MqttTopicType topicType) const",
        )
        self.assertGreaterEqual(normalizer.count("buildFullTopicWithType"), 4)
        self.assertIn("config.publishTopics.erase", normalizer)
        self.assertIn("config.subscribeTopics.erase", normalizer)
        self.assertIn("buildFullTopicWithType", lookup)
        self.assertIn("if (!topic.enabled) return -1;", lookup)

    def test_post_save_normalizes_rebuilt_ota_topic_arrays(self):
        save = HANDLER[HANDLER.index("void ProtocolRouteHandler::handleSaveProtocolConfig"):]
        publish_rebuild = save.index('updateMqttTopics(mqtt, "publishTopics", GP("mqtt_publishTopics", "[]"), true)')
        subscribe_rebuild = save.index('updateMqttTopics(mqtt, "subscribeTopics", GP("mqtt_subscribeTopics", "[]"), false)')
        update = function_body(HANDLER, "bool updateMqttTopics(", "void sendCompactMqttConfigFromFile")
        self.assertIn("deserializeJson(rows, input.c_str(), input.length())", update)
        self.assertLess(update.index("!FastBee::mqttTopicQosAllowed(topics, mqtt[key], publish)"),
                        update.index("copyMqttTopicList(mqtt[key].to<JsonArray>(), topics, publish)"))
        normalize = save.index('ensureFastBeeOtaTopics(doc["mqtt"].as<JsonObject>());')
        self.assertLess(publish_rebuild, normalize)
        self.assertLess(subscribe_rebuild, normalize)

    def test_selecting_ota_type_fills_fastbee_topics_without_prefix(self):
        listener = function_body(
            MQTT_UI,
            "_bindMqttBinaryOtaTopicGuard(container) {",
            "_syncMqttBinaryOtaTopicState(item, options) {",
        )
        self.assertIn("if (topicType === 5 || topicType === 6)", listener)
        self.assertIn("options.fastBeeBinaryOtaTopic : options.fastBeeOtaTopic", listener)
        self.assertIn("autoPrefixInput.checked = topicType === 6", listener)
        self.assertIn("/{deviceNum}/http/upgrade/reply", MQTT_UI)
        self.assertIn("/{deviceNum}/http/upgrade/set", MQTT_UI)

    def test_ota_base_url_is_owned_by_device_ota_and_uses_shared_validation(self):
        self.assertNotIn("mqtt-ota-base-url", FULL_LOADER)
        self.assertNotIn("mqtt-ota-base-url", LITE_LOADER)
        self.assertNotIn("data.mqtt_otaBaseUrl", FULL_LOADER)
        ota = (ROOT / "web-src/modules/runtime/device-ota.js").read_text(encoding="utf-8")
        self.assertIn("section=ota&compact=true", ota)
        self.assertIn("{ mqtt_otaBaseUrl: baseUrl }", ota)
        validation = function_body(
            HANDLER,
            "bool validateOtaBaseUrl",
            "void normalizeProtocolConfig",
        )
        self.assertIn("FastBeeOtaProtocol::validateBaseUrl(value, error)", validation)

    def test_binary_ota_uses_dedicated_fetch_command_and_reply_topics(self):
        self.assertNotIn("topic forced disabled", MQTT_RUNTIME)
        self.assertIn("/fetch/upgrade/reply", MQTT_RUNTIME)
        self.assertIn("/fetch/upgrade/set", MQTT_RUNTIME)
        manager = (ROOT / "src/protocols/ProtocolManager.cpp").read_text(encoding="utf-8")
        self.assertIn("event.topicType = topicType;", manager)
        self.assertIn("publishOtaReply(payload, event.topicType)", manager)
        self.assertIn("hasUsableFastBeeOtaReplyTopic(MqttTopicType topicType)", MQTT_RUNTIME)
        self.assertIn("findFastBeeOtaReplyTopicIndex(MqttTopicType topicType)", MQTT_RUNTIME)

    def test_binary_ota_enabled_state_survives_web_and_api_round_trip(self):
        self.assertNotIn("topicType == MQTT_TOPIC_TYPE_OTA_BINARY", HANDLER)
        probe = r"""
const fs = require('fs');
const vm = require('vm');
const sandbox = { AppState: {}, document: {}, console };
vm.runInNewContext(fs.readFileSync(process.argv[1], 'utf8'), sandbox);
const app = sandbox.AppState;
const options = app._getMqttPublishTopicOptions({ topicType: 6, enabled: true });
if (options.fastBeeBinaryOtaTopic !== '/{deviceNum}/fetch/upgrade/reply') {
  throw new Error('binary OTA publish template is not canonical');
}
if (options.toggles.find(toggle => toggle.inputClass === options.enabledInputClass).disabled) {
  throw new Error('binary OTA enable control is disabled');
}
const inputs = {
  [options.topicInputClass]: { value: '/fetch/upgrade/reply' },
  [options.qosInputClass]: { value: '1' },
  [options.enabledInputClass]: { checked: true },
  [options.autoPrefixInputClass]: { checked: true },
  [options.topicTypeInputClass]: { value: '6' },
  [options.retainInputClass]: { checked: false },
};
const item = { querySelector: selector => inputs[selector.slice(1)] || null };
sandbox.document.getElementById = () => ({ querySelectorAll: () => [item] });
const topics = app._collectMqttPublishTopics();
if (topics.length !== 1 || topics[0].enabled !== true || topics[0].autoPrefix !== true || topics[0].qos !== 1) {
  throw new Error('binary OTA enabled state was not preserved: ' + JSON.stringify(topics));
}
"""
        result = subprocess.run(
            ["node", "-e", probe, str(ROOT / "web-src/modules/runtime/protocol/mqtt-config.js")],
            capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
