"""Whole-file exact reverse-map for 64 MQTT nested fixed-field writes.

Source-equivalence evidence only: no new route behavioral coverage is claimed.
Reviewed route, TLS, literal-match edits and 16 staging writes are reversed
exactly before checking the historical whole-file hash. Unreviewed drift fails.
The shared helper's real ArduinoJson differential/OOM suite covers its semantics.
"""
import hashlib
import json
import os
from pathlib import Path
import unittest

from test_mqtt_test_fixed_json import fixed_assignments, SIGNATURES, ORACLE_SHA256
from test_periph_exec_fixed_json import definition

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", next(
    path for path in Path(__file__).resolve().parents if (path / "platformio.ini").is_file())))
HERE = Path(__file__).resolve().parent
CPP = HERE if (HERE / "mqtt_nested_write_manifest.json").is_file() else ROOT / "test/unit/cpp"
MANIFEST_SHA256 = "424d65ecef831851f524988cc9ab024116a14254f1ac85197e1ab74a25378fb3"
BEFORE_SHA256 = "2d61db383911c8058ba80f27467e3324d5916528d77c1f2c53181354b57ac3c7"


class MqttNestedFixedJsonTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.manifest_bytes = (CPP / "mqtt_nested_write_manifest.json").read_bytes()
        cls.manifest = json.loads(cls.manifest_bytes.decode("utf-8"))
        cls.current = (ROOT / cls.manifest["sourcePath"]).read_text(encoding="utf-8")

    def test_manifest_is_frozen(self):
        self.assertEqual(MANIFEST_SHA256, hashlib.sha256(self.manifest_bytes).hexdigest())
        self.assertEqual(BEFORE_SHA256, self.manifest["normalizedBeforeSha256"])

    def historical_input(self):
        oracle = (CPP / "mqtt_test_fixed_json_before.inc").read_text(encoding="utf-8")
        self.assertEqual(ORACLE_SHA256, hashlib.sha256(oracle.encode("utf-8")).hexdigest())
        restored = self.current
        # The frozen manifest already includes the MCP additions (62284d03).
        # Reverse just the later route registration and protocol edits.
        bridge_edits = (
            ('#include "network/handlers/DirectRequestRoutes.h"\n', ''),
            ('void MqttRouteHandler::setupRoutes(AsyncWebServer* web) {\n'
             '#if FASTBEE_COMPACT_HTTP_ROUTES\n'
             '    using RouteOwner = std::remove_pointer_t<decltype(this)>;\n'
             '    FastBee::DirectRequestRoutes registrations{web, this};\n'
             '    auto* server = &registrations;\n'
             '#else\n'
             '    auto* server = web;\n'
             '#endif\n',
             'void MqttRouteHandler::setupRoutes(AsyncWebServer* server) {\n'),
            ('#include "protocols/MqttSecureIntent.h"\n', ''),
            ('    if (recoveredEnabled) *recoveredEnabled = FastBee::mqttMayStart(original);',
             '    if (recoveredEnabled) *recoveredEnabled = original["enabled"] | true;'),
            ('    port = FastBee::mqttFormPort(mqtt);', '    port = mqtt["port"] | 1883;'),
            ('    if (!mqtt["enabled"].is<bool>() || !FastBee::mqttProtectionValid(mqtt)) return false;\n'
             '    enabled = FastBee::mqttMayStart(mqtt);',
             '    enabled = mqtt["enabled"] | true;'),
            ('    // The legacy marker wins over an enabled bit even on a fresh boot.\n'
             '    if (disabledByMemory) *disabledByMemory = FastBee::mqttDisabledByMemory(mqtt);',
             '    // HealthMonitor writes the canonical marker below when it disables MQTT\n'
             '    // under memory pressure. Accept the older alias as well so devices that\n'
             '    // reboot with an earlier protocol.json still expose the right reason.\n'
             '    if (disabledByMemory) {\n'
             '        *disabledByMemory = (mqtt["disabled_by_memory"] | false) ||\n'
             '                            (mqtt["disable_mqtt_by_memory"] | false);\n'
             '    }'),
            ('    if (tlsMemoryFailure && (code == -2 || code == -4)) return "TLS 内存或连续块不足，将重试";\n', ''),
            ('        case -4: return "MQTT 连接超时，请检查 Broker 地址和端口";',
             '        case -4: return tlsMemoryFailure\n'
             '                    ? "TLS 内存不足，已进入慢速重试；建议切换 mqtt"\n'
             '                    : "MQTT 连接超时，请检查 Broker 地址和端口";'),
            ('#include "network/LiteralStringMatch.h"\n', ''),
            ('FastBee::stringEqualsIgnoreCaseLiteral(authTypeStr, "ENCRYPTED")',
             'authTypeStr.equalsIgnoreCase("ENCRYPTED")'),
            ('FastBee::stringEqualsIgnoreCaseLiteral(authTypeStr, "SIMPLE")',
             'authTypeStr.equalsIgnoreCase("SIMPLE")'),
        )
        bridge_edits += tuple(
            (f'              FASTBEE_DIRECT_REQUEST({handler}(request)));',
             '              [this](AsyncWebServerRequest* request) {\n'
             f'        {handler}(request);\n'
             '    });')
            for handler in ('handleTestMqttConnection', 'handleGetMqttStatus',
                            'handleMqttReconnect', 'handleMqttDisconnect', 'handleMqttNtpSync')
        )
        for replacement, original in bridge_edits:
            self.assertEqual(1, restored.count(replacement),
                             "Reviewed MQTT edit is not unique")
            restored = restored.replace(replacement, original, 1)
        for signature, expected_count in zip(SIGNATURES, (3, 13)):
            original = definition(oracle, signature)
            replacement, count = fixed_assignments(original)
            self.assertEqual(expected_count, count)
            current_method = definition(restored, signature)
            self.assertEqual(replacement, current_method,
                             "Later staging method drifted beyond its reviewed writes")
            self.assertEqual(1, restored.count(current_method))
            restored = restored.replace(current_method, original, 1)
        return restored

    def test_whole_file_reverse_preserves_every_other_character(self):
        changes = self.manifest["changes"]
        self.assertEqual(64, len(changes))
        current = self.historical_input()
        shift = 0
        spans = []
        counts = {}
        for change in changes:
            self.assertEqual("JsonDocument", change["rootType"])
            self.assertEqual(2, len(change["keys"]))
            self.assertIn(change["root"], ("doc", "busy", "resp"))
            start = change["offset"] + shift
            replacement = change["replacement"]
            self.assertEqual(replacement, current[start:start + len(replacement)])
            spans.append((start, len(replacement), change["original"]))
            shift += len(replacement) - len(change["original"])
            counts[change["method"]] = counts.get(change["method"], 0) + 1
        self.assertEqual({"handleTestMqttConnection": 25, "handleMqttReconnect": 33,
                          "handleMqttDisconnect": 5, "handleMqttNtpSync": 1}, counts)
        restored = current
        for start, length, original in reversed(spans):
            restored = restored[:start] + original + restored[start + length:]
        self.assertEqual(BEFORE_SHA256, hashlib.sha256(restored.encode("utf-8")).hexdigest(),
                         "Full file differs outside the 64 exact replacements")
        # Forward replay confirms identical call order and unchanged RHS,
        # including the multiline ternary and both string-internal semicolons.
        replay = restored
        for change in reversed(changes):
            start = change["offset"]
            self.assertEqual(change["original"], replay[start:start + len(change["original"])])
            replay = replay[:start] + change["replacement"] + replay[start + len(change["original"]):]
        self.assertEqual(current, replay)

    def test_complex_rhs_remains_complete(self):
        values = [entry["rhs"] for entry in self.manifest["changes"]]
        self.assertEqual(1, sum("\n" in rhs for rhs in values))
        self.assertEqual(2, sum(";" in rhs for rhs in values))
        self.assertIn('doc["data"]["errorMessage"]', values)


if __name__ == "__main__":
    unittest.main()
