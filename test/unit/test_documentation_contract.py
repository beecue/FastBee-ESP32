import hashlib
import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PLATFORMIO = (ROOT / "platformio.ini").read_text(encoding="utf-8")
README_ZH = (ROOT / "README.md").read_text(encoding="utf-8")
README_EN = (ROOT / "README.en.md").read_text(encoding="utf-8")
DOCS_INDEX = (ROOT / "docs" / "README.md").read_text(encoding="utf-8")
PACKAGE = json.loads((ROOT / "package.json").read_text(encoding="utf-8"))


def firmware_environments():
    return [
        name
        for name in re.findall(r"^\[env:([^\]]+)\]\s*$", PLATFORMIO, re.MULTILINE)
        if name != "native"
    ]


class DocumentationContractTests(unittest.TestCase):
    def test_readmes_list_every_release_environment(self):
        registry = json.loads((ROOT / "scripts/idf/libraries.json").read_text(encoding="utf-8"))
        environments = [name for name in registry if name != "common"]
        self.assertEqual(10, len(environments))
        self.assertNotIn("esp32s3-F4R0", environments)
        self.assertCountEqual(firmware_environments(), [*environments, "esp32s3-F4R0"])
        for environment in environments:
            with self.subTest(environment=environment, language="zh"):
                self.assertIn(f"`{environment}`", README_ZH)
            with self.subTest(environment=environment, language="en"):
                self.assertIn(f"`{environment}`", README_EN)

    def test_readmes_document_the_separate_development_targets(self):
        for readme in (README_ZH, README_EN):
            prose = "\n".join(line for line in readme.splitlines() if not line.lstrip().startswith("|"))
            for target in ("esp32s3-F4R0", "esp32s3-F4R0-ros", "esp32s3-F4R2-ros"):
                self.assertIn(f"`{target}`", prose)

    def test_readmes_describe_the_effective_feature_gate(self):
        gate = re.compile(
            r"compiled(?:（[^\n]+）)?\s+AND\s+userEnabled(?:（[^\n]+）)?\s+"
            r"AND\s+budgetPassed(?:（[^\n]+）)?\s+AND\s+NOT\s+runtimeDisabled"
        )
        self.assertRegex(README_ZH, gate)
        self.assertRegex(README_EN, gate)

    def test_readmes_keep_release_protocol_scope_explicit(self):
        for readme in (README_ZH, README_EN):
            self.assertRegex(readme, r"MQTT/MQTTS.+Modbus RTU")
            for unsupported in ("Modbus TCP", "CoAP"):
                self.assertIn(unsupported, readme)

    def test_docs_index_keeps_seven_distinct_public_device_examples(self):
        expected = {
            "docs/examples/pending/esp32c3-oled/config",
            "docs/examples/pending/esp32c6-rgb/config",
            "docs/examples/pending/puzhong-esp32/config",
            "docs/examples/pending/ecm50-a/config",
            "docs/examples/pending/waveshare-s3-relay-6ch/config",
            "docs/examples/pending/waveshare-s3-touch/config",
            "docs/examples/pending/osptek-4-pro/config",
        }
        normalized = DOCS_INDEX.replace("\\", "/")
        for source in expected:
            with self.subTest(source=source):
                self.assertIn(source.removeprefix("docs/"), normalized)

    def test_osptek_public_example_is_consistent_and_offline_only(self):
        folder = ROOT / "docs/examples/pending/osptek-4-pro"

        def load(name):
            return json.loads((folder / name).read_text(encoding="utf-8"))

        meta = load("manifest.json")
        self.assertIs(meta["deploymentAllowed"], False)
        self.assertIs(meta["sanitized"], True)
        self.assertEqual(meta["target"]["boardVerification"], "UNVERIFIED")
        self.assertEqual(meta["target"]["environment"], load("rgb-build-contract.json")["environment"])
        names = {"device", "network", "features", "peripherals", "periph_exec", "rule_scripts", "protocol", "screen_panel"}
        expected = {f"config/{name}.json" for name in names}
        self.assertEqual({p.relative_to(folder).as_posix() for p in (folder / "config").rglob("*") if p.is_file()}, expected)
        self.assertCountEqual([f["path"] for f in meta["configuration"]["files"]], expected)
        for entry in meta["configuration"]["files"]:
            data = (folder / entry["path"]).read_bytes()
            self.assertEqual((len(data), hashlib.sha256(data).hexdigest()), (entry["bytes"], entry["sha256"]))
        config = {name: load(f"config/{name}.json") for name in names}
        self.assertNotIn("ai", config["device"])
        for field in ("apSSID", "apPassword", "staSSID", "staPassword", "staticIP", "customDomain"):
            self.assertEqual(config["network"][field], "")
        self.assertEqual(config["protocol"]["mqtt"], {"enabled": False})
        for name in ("periph_exec", "rule_scripts"):
            self.assertEqual(config[name]["rules"], [])
        for feature in ("screenPanel", "audio", "voiceChat", "modbus"):
            self.assertTrue(config["features"]["features"][feature]["enabled"])
        panel = config["screen_panel"]["config"]
        devices = {p["id"]: p for p in config["peripherals"]["peripherals"]}
        self.assertEqual(devices[panel["displayRef"]]["params"]["rgbInitProfile"], "osptek_395_st7701s")
        self.assertEqual(panel["settings"]["bottomNavPageIds"], [p["id"] for p in panel["pages"]])
        self.assertEqual(panel["settings"]["bottomNavPageIds"], ["overview", "voice", "motor", "home"])
        cards = {c["id"]: c for p in panel["pages"] for c in p["cards"]}
        self.assertEqual(len(cards), meta["configuration"]["publicCounts"]["cards"])
        self.assertEqual(config["screen_panel"]["revision"], meta["source"]["screenRevision"])
        self.assertEqual(len(cards), 14)
        self.assertEqual([c["systemActionId"] for c in panel["pages"][-1]["cards"]],
                         ["local-audio", "brightness", "volume", "sleep-time", "confirm-idle",
                          "touch-beep", "sleep", "restart"])
        self.assertTrue(panel["settings"]["allowSystemRestart"])
        self.assertTrue(cards["restart"]["requireConfirmation"])
        self.assertEqual(cards["volume"]["visualType"], "slider")
        self.assertNotIn("actionValue", cards["volume"])
        self.assertEqual(cards["ask"]["systemActionId"], "voice-chat")
        weather, = config["protocol"]["weatherSources"]
        self.assertEqual((weather["provider"], weather["apiKey"], weather["url"]), ("open-meteo", "", ""))
        self.assertEqual(cards["overview-weather"]["sourceRef"], "weather." + weather["id"])
        bus = config["protocol"]["modbusRtu"]
        self.assertEqual(devices[bus["peripheralId"]]["pins"], [45, 13])
        self.assertEqual(bus["master"]["tasks"], [])
        motor, = bus["master"]["devices"]
        self.assertEqual((motor["slaveAddress"], motor["motorRegs"]), (8, [0, 1, 2, 5, 7]))
        self.assertTrue(motor["motorProtocol"]["finitePulseMove"])
        self.assertEqual(cards["motor_control"]["controlRef"], "motor.8.0a1795a9")
        self.assertIs(cards["motor_control"]["requireConfirmation"], True)

    def test_documented_default_test_command_matches_package_entry(self):
        self.assertEqual("npm run test:host", PACKAGE["scripts"]["test"])
        self.assertIn("npm test", README_ZH)
        self.assertIn("npm test", README_EN)

    def test_readmes_document_the_regression_layers(self):
        expected = (
            "npm test",
            "npm run test:regression",
            "npm run test:firmware -- <",
            "npm run test:e2e:collect",
        )
        for readme in (README_ZH, README_EN):
            for command in expected:
                with self.subTest(command=command):
                    self.assertIn(command, readme)

    def test_upgrade_checks_precede_flash_in_both_quick_starts(self):
        for readme in (README_ZH, README_EN):
            flash = readme.index('-Port "<serial-port>"')
            for marker in ("-BuildOnly", "-SkipFs", "0x350000", "0x710000", "0x750000", "704 KiB"):
                with self.subTest(marker=marker):
                    self.assertIn(marker, readme[:flash])
            for command in ("npm ci --prefix test/browser", "npm run test:e2e:offline"):
                self.assertIn(command, readme)

    def test_docs_index_keeps_the_five_device_port_map_without_pinning_dhcp(self):
        expected = {
            "esp32s3-F16R8": "COM15",
            "esp32c3-F4R0": "COM4",
            "esp32c6-F4R0": "COM11",
            "esp32-F4R0": "COM16",
            "esp32s3-F8R0": "COM7",
        }
        for environment, port in expected.items():
            with self.subTest(environment=environment):
                self.assertIn(f"`{environment}`", DOCS_INDEX)
                self.assertIn(f"`{port}`", DOCS_INDEX)
        self.assertIn("DHCP 变化后以串口或路由器实际分配结果为准", DOCS_INDEX)


if __name__ == "__main__":
    unittest.main()
