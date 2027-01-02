"""Contracts for the persisted runtime feature snapshot and mDNS mirror."""

import json
import pathlib
import re
import subprocess
import sys
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
MANAGER = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
NETWORK = (ROOT / "src/network/NetworkManager.cpp").read_text(encoding="utf-8")
SYSTEM_ROUTE = (ROOT / "src/network/handlers/SystemRouteHandler.cpp").read_text(
    encoding="utf-8"
)


def read_json(relative_path):
    return json.loads((ROOT / relative_path).read_text(encoding="utf-8"))


def registry_keys():
    return re.findall(
        r'registerFeature\(\s*(?:FeatureMeta\s*)?\{\s*"([^"]+)"',
        MANAGER,
    )


class FeatureConfigPersistenceContractTests(unittest.TestCase):
    def test_registry_factory_config_and_fixture_have_identical_keys(self):
        registered = registry_keys()
        source = read_json("data/config/features.json")
        fixture = read_json("test/fixtures/factory-config/features.json")

        # This is the union of declarations, including mutually exclusive
        # screen branches. Check uniqueness on preprocessed inputs below.
        # Conditional slots follow all of the shared factory entries.
        optional = ["camera", "wifiCsi", "espNow", "modbusSlave", "uartFrames",
                    "loraUart", "sdBackground", "sdAudio", "robot", "microRos"]
        self.assertEqual(registered[-len(optional):], optional)
        self.assertRegex(MANAGER, r'#if FASTBEE_ENABLE_CAMERA\s+registerFeature\(\{"camera",'
                                  r'[^}]*FASTBEE_CAMERA_RAM_BYTES, true, false,[^}]*\}\);\s+#endif')
        self.assertRegex(MANAGER, r'#if FASTBEE_ENABLE_WIFI_CSI\s+(?://[^\n]*\n\s*)?registerFeature\(\{"wifiCsi",'
                                  r'[^}]*96, 16384,\s+true, false,[^}]*"webServer", 48, true\}\);\s+#elif')
        self.assertRegex(MANAGER, r'#elif FASTBEE_ENABLE_ESP_NOW\s+registerFeature\(\{"espNow",'
                                  r'[^}]*32, 8192,\s+true, false,[^}]*"webServer", 48, true\}\);\s+#endif')
        self.assertEqual(set(registered[:-len(optional)]), set(source["features"]))
        self.assertEqual(30, len(source["features"]))
        self.assertEqual(source, fixture)

    def test_effective_registry_board_profiles(self):
        # Reuse the existing offline option builders. Synthetic camera costs
        # are restricted to preprocessing and never used to generate objects.
        sys.path.insert(0, str(ROOT / "scripts/idf"))
        try:
            import probe_jc1060
            import probe_p4_application as app
            ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
            profiles = {"display": probe_jc1060.options(ini, True, True),
                        "camera-syntax": app.syntax_flags(app.options(ini))}
        finally:
            sys.path.pop(0)
        result = subprocess.run(["node", "-e", r"""
const assert = require('node:assert/strict');
const { check } = require('./scripts/validate-feature-budgets');
const profiles = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const ordinary = check('display', profiles.display);
const camera = check('camera-syntax', profiles['camera-syntax']);
assert.deepEqual(camera, [...ordinary, 'camera']);
const { plan } = require('./scripts/configure-build-features');
const { resolveBuildFlagsFromIni, PLATFORMIO_INI } = require('./scripts/web-profile');
const ini = require('fs').readFileSync(PLATFORMIO_INI, 'utf8');
const env = 'esp32s3-F16R8';
const keys = text => check(env, resolveBuildFlagsFromIni(text, env).buildFlags);
const base = plan(ini, [env, '--reset']).text;
for (const key of ['wifiCsi', 'espNow']) {
    const selected = plan(base, [env, '--on', key]).text;
    const withRadio = keys(selected);
    assert.deepEqual(withRadio, [...ordinary, key]);
    assert.deepEqual(keys(plan(selected, [env, '--off', key]).text), ordinary);
    assert.equal(withRadio.length, 31);
}
assert.throws(() => plan(base, [env, '--on', 'wifiCsi,espNow']));
for (const [args, extra] of [
    [['--on', 'robotPreview'], []],
    [['--on', 'pcnt'], ['robot']],
    [['--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar'], ['robot', 'microRos']]
]) {
    const selected = plan(base, [env, ...args]).text;
    assert.deepEqual(keys(selected), [...ordinary, ...extra]);
    assert.deepEqual(keys(plan(selected, [env, '--reset']).text), ordinary);
}
const pins = ['BCLK','WS','DOUT'].map((k,i) => '\t-DFASTBEE_SD_I2S_' + k + '=' + (14+i)).join('\n');
const media = base.replace(/\r\n/g,'\n').replace(/(\[env:esp32s3-F16R8\][\s\S]*?\nbuild_flags =\n)/,'$1'+pins+'\n');
for (const [input, features] of [[base, ['modbusSlave','uartFrames']], [base, ['uartFrames','loraUart']],
                                 [media, ['sdBackground','sdAudio']], [base, ['ble']]]) {
    const selected = plan(input, [env, '--on', features.join(',')]).text;
    // BLE reuses a factory slot. Other opt-ins append in snapshot bit order.
    assert.deepEqual(keys(selected), [...ordinary, ...features.filter(k => k !== 'ble')]);
    assert.equal(plan(selected, [env, '--reset']).text, input);
}
assert.throws(() => plan(base, [env, '--on', 'modbusSlave,uartFrames,loraUart']));
"""], cwd=ROOT, input=json.dumps(profiles), text=True, capture_output=True, timeout=45)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_factory_snapshot_enables_only_management_services(self):
        config = read_json("data/config/features.json")
        network = read_json("data/config/network.json")
        self.assertEqual(1, config["version"])
        enabled = {
            key for key, value in config["features"].items() if value.get("enabled") is True
        }
        self.assertEqual({"webServer", "mdns"}, enabled)
        self.assertIs(network["enableMDNS"], config["features"]["mdns"]["enabled"])
        for value in config["features"].values():
            self.assertIs(type(value.get("enabled")), bool)

    def test_manager_writes_full_snapshot_and_normalizes_sparse_files(self):
        build_start = MANAGER.index("void RuntimeFeatureManager::buildConfigDoc")
        load_start = MANAGER.index("bool RuntimeFeatureManager::loadConfig", build_start)
        status_start = MANAGER.index("bool RuntimeFeatureManager::shouldEnable", load_start)
        build_body = MANAGER[build_start:load_start]
        load_body = MANAGER[load_start:status_start]

        self.assertIn("for (size_t i = 0; i < count_; ++i)", build_body)
        self.assertIn('entry["enabled"] = state.enabled(i);', build_body)
        self.assertIn("saveUserConfig(captureUserConfig())", build_body)
        self.assertIn("recognizedEntries != count_", load_body)
        self.assertIn("saveCurrentConfig()", load_body)

    def test_network_mdns_compatibility_field_is_synchronized_to_features(self):
        update_start = NETWORK.index("bool FBNetworkManager::updateConfig")
        update_end = NETWORK.index("bool FBNetworkManager::updateConfigFromJSON", update_start)
        update_body = NETWORK[update_start:update_end]

        self.assertIn('setUserEnabled("mdns", effectiveConfig.enableMDNS', update_body)
        self.assertIn("runtimeFeatures.saveCurrentConfig()", update_body)
        self.assertIn("dnsManager->setMDNSEnabled(shouldRunMDNS())", update_body)
        self.assertRegex(
            NETWORK,
            r"bool FBNetworkManager::shouldRunMDNS\(\) const\s*\{[^}]*"
            r"wifiConfig\.enableMDNS[^}]*shouldEnable\(\"mdns\"\)",
        )
        self.assertNotRegex(
            NETWORK,
            r"if\s*\(\s*wifiConfig\.enableMDNS\s*(?:\)|&&|\|\|)",
        )

    def test_factory_reset_restores_feature_defaults(self):
        # HTTP 包装与恢复出厂业务分离后，直接检查实际执行函数。
        reset_start = SYSTEM_ROUTE.index(
            "SystemRouteHandler::FactoryResetResult SystemRouteHandler::executeFactoryResetForMcp("
        )
        reset_end = SYSTEM_ROUTE.index("request->send(response);", reset_start)
        reset_body = SYSTEM_ROUTE[reset_start:reset_end]
        self.assertIn("RuntimeFeatureManager::instance().resetToDefaults()", reset_body)
        self.assertIn("resetCount++", reset_body)


if __name__ == "__main__":
    unittest.main()
