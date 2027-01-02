"""Source-preservation check for the 44 nested fixed-field call sites.

The real AJ proxy/OOM behavior is covered by the shared-helper suite. This
test freezes both methods, including the board-specific RS485 direction
guard added after the original writes. It is not a full HTTP/FS fixture.
"""
import hashlib
import os
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", next(
    path for path in Path(__file__).resolve().parents if (path / "platformio.ini").is_file())))
HERE = Path(__file__).resolve().parent
CPP = HERE if (HERE / "protocol_nested_write_before.inc").is_file() else ROOT / "test/unit/cpp"
sys.path.insert(0, str(ROOT / "test/unit"))
from test_sensor_publication import definition

ORACLE_SHA256 = "b68673a3630d68b0c7aa34cadc0a4e436b6c4141cadaae7d5124fac230614a8f"
ASSIGNMENT = re.compile(
    r'\b(doc|resp)\["([^"\n]+)"\]\["([^"\n]+)"\](\s*)=(?!=)(\s*)([^;\n]+);')
CALL = re.compile(
    r'\bFastBee::setFixedJsonField\((doc|resp), "([^"\n]+)", "([^"\n]+)", ([^;\n]+)\);')


class ProtocolNestedFixedJsonTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = (ROOT / "src/network/handlers/ProtocolRouteHandler.cpp").read_text(encoding="utf-8")
        cls.oracle_path = CPP / "protocol_nested_write_before.inc"
        cls.oracle_bytes = cls.oracle_path.read_bytes()
        cls.oracle = cls.oracle_bytes.decode("utf-8").replace("\r\n", "\n")

    def test_frozen_complete_methods_are_unchanged(self):
        self.assertEqual(ORACLE_SHA256, hashlib.sha256(self.oracle_bytes).hexdigest())

    def check_method(self, signature, expected_count):
        before = definition(self.oracle, signature)
        if signature == "void normalizeProtocolConfig(":
            before = before.replace('!doc["mqtt"]["enabled"].is<bool>()',
                                    'doc["mqtt"]["enabled"].isUnbound()')
            before = before.replace('doc["mqtt"]["enabled"] = true;', 'doc["mqtt"]["enabled"] = false;')
        if signature == "void ProtocolRouteHandler::handleSaveProtocolConfig(":
            # A trimmed firmware can still save MQTT, but must reject the
            # entire request before touching a dormant Modbus configuration.
            snapshot = '    auto previousModbusRtu = FastBee::makeJsonDocument();'
            self.assertEqual(before.count(snapshot), 1)
            before = before.replace(snapshot, '''#if !FASTBEE_ENABLE_MODBUS
    if (updateModbusRtu) {
        ctx->sendError(request, 400, "MODBUS_NOT_COMPILED");
        return;
    }
#endif
''' + snapshot)
            begin, end = '    // Modbus RTU\n', '    } // end: updateModbusRtu'
            self.assertEqual((before.count(begin), before.count(end)), (1, 1))
            before = before.replace(begin, '#if FASTBEE_ENABLE_MODBUS\n' + begin)
            before = before.replace(end, end + '\n#endif')
            # The optional server stages extra fields in the same transaction.
            updates = '    bool updateModbusRtu = hasProtocolParam(request, "modbusRtu_enabled") ||'
            enabled = '    bool currentEnabled = doc["modbusRtu"]["enabled"] | true;'
            self.assertEqual((before.count(updates), before.count(enabled)), (1, 1))
            before = before.replace(updates, '''    bool updateModbusRtu = hasProtocolParam(request, "modbusRtu_slaveAddress") ||
                           hasProtocolParam(request, "modbusRtu_slaveSourceRef") ||
                           hasProtocolParam(request, "modbusRtu_enabled") ||''')
            before = before.replace(enabled, '    if (!stageModbusRole(ctx, request, doc)) return;\n' + enabled)
            # The serving build reserves before persistence. Keep the hashed
            # legacy save/notification oracle and require exact guarded deltas.
            save = '    if (!ConfigStorage::getInstance().saveProtocolConfig(doc)) {'
            restart = '    bool modbusRestarted = false;\n#if FASTBEE_ENABLE_MODBUS'
            notice = '    resp["data"]["modbusRestarted"] = modbusRestarted;'
            self.assertEqual([before.count(s) for s in (save, restart, notice)], [1, 1, 1])
            before = before.replace(save, '''#if FASTBEE_ENABLE_MODBUS && FASTBEE_MODBUS_SLAVE_ENABLE
    const bool modbusStaged = updateModbusRtu &&
        previousModbusRtu.as<JsonVariantConst>() != doc["modbusRtu"].as<JsonVariantConst>();
    if (modbusStaged) {
        String error = "MODBUS_ROLE_CHANGE_BUSY";
        if (!ctx->protocolManager || !ctx->protocolManager->persistModbusChange(doc, error)) {
            ctx->sendError(request, error == "SAVE_FAILED" ? 500 : 409, error);
            return;
        }
    } else
#endif
''' + save)
            before = before.replace(restart, restart + ' && !FASTBEE_MODBUS_SLAVE_ENABLE')
            before = before.replace(notice, notice + '''
#if FASTBEE_ENABLE_MODBUS && FASTBEE_MODBUS_SLAVE_ENABLE
    resp["data"]["modbusStatusPending"] = modbusStaged;
#endif''')
            # Keep the hashed reference intact. The automatic-direction board
            # rejects manual DE before writing the Modbus direction pin.
            pin = '    int currentDePin = doc["modbusRtu"]["dePin"] | -1;'
            self.assertEqual(before.count(pin), 1)
            before = before.replace(pin, pin + '''
#if FASTBEE_BOARD_OSPTEK_4PRO
    if (GP("modbusRtu_dePin", String(currentDePin)) != "-1") {
        ctx->sendError(request, 400, "OSPTEK_RS485_AUTO_DIRECTION_REQUIRED");
        return;
    }
#endif''')
            # Adapt only the reviewed MQTT form changes. Keep each of the
            # original 40 fixed-field assignments and their exact order.
            ota = '    const bool updateOtaBase = hasProtocolParam(request, "mqtt_otaBaseUrl");'
            self.assertEqual(before.count(ota), 1)
            before = before.replace(ota, ota + '''
    bool mqttEnabled = false;
    if (updateMqtt) {
        const String choice = GP("mqtt_enabled", "");
        if (!FastBee::mqttSaveIntent(doc["mqtt"], hasProtocolParam(request, "mqtt_enabled"),
                                     {choice.c_str(), choice.length()}, mqttEnabled)) {
            ctx->sendError(request, 400, "MQTT_ENABLED_REQUIRED");
            return;
        }
    }''')
            before = before.replace('GP("mqtt_enabled", "true") == "true"', 'mqttEnabled')
            before = before.replace('    String requestedScheme = GP("mqtt_scheme", "mqtt");',
                                    '''    const auto defaultPort = FastBee::mqttFormPort(doc["mqtt"]);
    String requestedScheme = GP("mqtt_scheme", FastBee::mqttFormScheme(doc["mqtt"]));''')
            before = before.replace('GP("mqtt_server", "iot.fastbee.cn")',
                                    'GP("mqtt_server", doc["mqtt"]["server"] | "iot.fastbee.cn")')
            before = before.replace('GPI("mqtt_port", "1883")', 'GPI("mqtt_port", String(defaultPort))')
            first = before.index("    // Any successful Web save")
            last = before.index('    doc["mqtt"].remove("downgraded_original_port");\n', first)
            last += len('    doc["mqtt"].remove("downgraded_original_port");\n')
            before = before[:first] + '''    // Preserve persistent protection until the user explicitly enables MQTT.
    if (mqttEnabled) {
        doc["mqtt"].remove("disabled_by_memory");
        doc["mqtt"].remove("disable_mqtt_by_memory");
        doc["mqtt"].remove("downgraded_by_memory");
        doc["mqtt"].remove("downgraded_original_scheme");
        doc["mqtt"].remove("downgraded_original_port");
    }
''' + before[last:]
            before = before.replace('if (fw && fw->getHealthMonitor()) {',
                                    'if (fw && fw->getHealthMonitor() && !FastBee::mqttDisabledByMemory(doc["mqtt"])) {')
            will = '    doc["mqtt"]["willQos"] = GPI("mqtt_willQos", "0");'
            self.assertEqual(before.count(will), 1)
            before = before.replace(will, '''    const String willQos = GP("mqtt_willQos", String(doc["mqtt"]["willQos"] | 0));
    if (willQos.length() != 1 || willQos[0] < '0' || willQos[0] > '2') {
        ctx->sendError(request, 400, "MQTT_WILL_QOS_INVALID");
        return;
    }
    doc["mqtt"]["willQos"] = willQos[0] - '0';''')
            first = before.index("    // 发布主题配置（")
            last = before.index("    // Normalize the arrays", first)
            before = before[:first] + '''    JsonObject mqtt = doc["mqtt"];
    if (!updateMqttTopics(mqtt, "publishTopics", GP("mqtt_publishTopics", "[]"), true) ||
        !updateMqttTopics(mqtt, "subscribeTopics", GP("mqtt_subscribeTopics", "[]"), false)) {
        ctx->sendError(request, 400, "MQTT 主题无效，发布 QoS 仅支持 0，订阅仅支持 0/1");
        return;
    }
''' + before[last:]
        current = definition(self.source, signature)
        assignments = list(ASSIGNMENT.finditer(before))
        calls = list(CALL.finditer(current))
        self.assertEqual(expected_count, len(assignments))
        self.assertEqual(expected_count, len(calls))
        expected = ASSIGNMENT.sub(
            lambda m: f'FastBee::setFixedJsonField({m[1]}, "{m[2]}", "{m[3]}", {m[6]});',
            before)
        self.assertEqual(expected, current, "Non-call bytes, RHS or ordering changed")
        # Restore each exact original assignment, including alignment whitespace.
        # The destination/key/RHS comparison prevents a reordered or renamed
        # field from being hidden by reconstruction from the oracle.
        restored, position = [], 0
        for old, call in zip(assignments, calls):
            self.assertEqual((old[1], old[2], old[3], old[6]),
                             (call[1], call[2], call[3], call[4]))
            restored.extend((current[position:call.start()], old.group()))
            position = call.end()
        restored.append(current[position:])
        self.assertEqual(before, "".join(restored),
                         "Full method reverse transformation is not exact")

    def test_complete_normalizer_preserves_all_non_call_bytes(self):
        self.check_method("void normalizeProtocolConfig(", 4)

    def test_complete_save_preserves_all_non_call_bytes(self):
        self.check_method("void ProtocolRouteHandler::handleSaveProtocolConfig(", 41)

    def test_draft_validation_and_capability_follow_modbus(self):
        guard = '#if FASTBEE_ENABLE_MODBUS\n// Deleting an array entry'
        section = self.source.split(guard, 1)[1].split('void ensureFastBeeOtaTopic(', 1)[0]
        self.assertIn('loadMotorTravelDraft(device, draft)', section)
        self.assertTrue(section.rstrip().endswith('#endif'))
        self.assertIn('config["modbusRtu"]["motorTravelDraftSupported"] = FASTBEE_ENABLE_MODBUS != 0;', self.source)
        self.assertIn('setFixedJsonField(out, "motorTravelDraftSupported", FASTBEE_ENABLE_MODBUS != 0);', self.source)


if __name__ == "__main__":
    unittest.main()
