"""Exercise real feature loading, API writes and status around restart-only flags."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class FeatureBootSnapshotTests(unittest.TestCase):
    def test_saved_intent_reload_defaults_and_restart_semantics(self):
        self.run_snapshot('')

    def test_product_keeps_saved_intent_and_isolates_runtime_reasons(self):
        self.run_snapshot('product')

    def test_csi_local_permission_and_revocation(self):
        self.run_snapshot('wifiCsi')

    def test_esp_now_local_permission_and_revocation(self):
        self.run_snapshot('espNow')

    def test_sd_media_first_query_and_local_permission(self):
        self.run_snapshot('sdBackground,sdAudio')

    def test_ble_window_cannot_resume_after_a_quick_toggle(self):
        self.run_snapshot('ble')

    def test_modbus_slave_and_independent_uart_require_fresh_boot(self):
        self.run_snapshot('modbusSlave,uartFrames')

    def test_no_psram_lora_and_its_parent_require_fresh_boot(self):
        self.run_snapshot('uartFrames,loraUart')

    def test_robot_preview_keeps_dormant_choices_without_runtime_slots(self):
        self.run_snapshot('robotPreview')

    def test_local_robot_without_ros_requires_fresh_boot(self):
        self.run_snapshot('robot')

    def test_robot_parent_budget_and_transport_admission(self):
        for trial in ('microRosUdp', 'microRosSerial'):
            with self.subTest(transport=trial):
                self.run_snapshot(trial)

    def run_snapshot(self, trial):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        json_headers = list((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        if not json_headers:
            self.skipTest("Install ArduinoJson first")
        source = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
        signatures = (
            "bool factoryDefaultEnabled(",
            "bool RuntimeFeatureManager::isLocalExtension(",
            "bool RuntimeFeatureManager::matchesDormantExtensionChoice(",
            "void RuntimeFeatureManager::syncBudgetState()",
            "void RuntimeFeatureManager::cancelRadioTrial(",
            "void RuntimeFeatureManager::registerFeature(",
            "RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(",
            "const RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(",
            "void RuntimeFeatureManager::latchBootFeatures()",
            "bool RuntimeFeatureManager::hasPendingRestart()",
            "bool RuntimeFeatureManager::loadConfig()",
            "bool RuntimeFeatureManager::shouldEnable(",
            "const char* RuntimeFeatureManager::admissionState(",
            "bool RuntimeFeatureManager::isUserEnabled(",
            "bool RuntimeFeatureManager::hasExplicitSetting(",
            "bool RuntimeFeatureManager::migrateLegacyMDNS(",
            "bool RuntimeFeatureManager::setUserEnabled(",
            "bool RuntimeFeatureManager::resetToDefaults()",
            "bool RuntimeFeatureManager::updateFromJson(",
            "bool RuntimeFeatureManager::stageUserConfig(",
            "void RuntimeFeatureManager::normalizeDependencies(",
            "bool RuntimeFeatureManager::applyDependencyRules()",
            "RuntimeFeatureManager::UserConfigSnapshot RuntimeFeatureManager::captureUserConfig()",
            "bool RuntimeFeatureManager::restoreUserConfig(",
            "RuntimeFeatureManager::ConfigUpdateResult RuntimeFeatureManager::updateAndSave(",
            "RuntimeFeatureManager::ConfigUpdateResult RuntimeFeatureManager::savePendingUpdate(",
            "void RuntimeFeatureManager::buildConfigDoc(",
            "bool RuntimeFeatureManager::saveCurrentConfig()",
            "bool RuntimeFeatureManager::saveUserConfig(",
            "uint32_t RuntimeFeatureManager::estimateFlashKB()",
            "uint32_t RuntimeFeatureManager::estimateRamB()",
            "void RuntimeFeatureManager::estimateFromJson(",
            "bool RuntimeFeatureManager::getFeatureStatusJson(",
            "void RuntimeFeatureManager::getStatusSummaryJson(",
            "void RuntimeFeatureManager::setRuntimeDisabled(",
            "void RuntimeFeatureManager::clearRuntimeDisabled(",
        )
        (ROOT / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-feature-boot-", dir=ROOT / 'tmp') as directory:
            temporary = Path(directory)
            # Compile the real registration sequence, including disabled slots.
            profile = subprocess.run(["node", "-e", r"""
const { preprocess } = require('./scripts/validate-feature-budgets');
const { resolveBuildFlagsFromIni, PLATFORMIO_INI } = require('./scripts/web-profile');
const ini = require('fs').readFileSync(PLATFORMIO_INI, 'utf8');
const trial = process.argv[1];
const env = trial === 'product' ? 'esp32c3-F4R0' : trial.includes('loraUart') ? 'esp32-F8R0' : trial ? 'esp32s3-F16R8' : 'esp32s3-F16R0';
const { plan } = require('./scripts/configure-build-features');
let base = plan(ini, [env, '--reset']).text;
if (trial === 'sdBackground,sdAudio') {
    const pins = ['BCLK','WS','DOUT'].map((k,i) => '\t-DFASTBEE_SD_I2S_' + k + '=' + (14+i)).join('\n');
    base = base.replace(/\r\n/g,'\n').replace(/(\[env:esp32s3-F16R8\][\s\S]*?\nbuild_flags =\n)/,'$1'+pins+'\n');
}
const robot = {
    robotPreview: ['--on', 'robotPreview'],
    robot: ['--on', 'dcMotor,pcnt,pidControl,motorClosedLoop,chassis,odometry'],
    microRosUdp: ['--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar'],
    microRosSerial: ['--robot-dev', '--on', 'microRos,microRosSerial,microRosScalar']
};
const selected = robot[trial] ? plan(base, [env, ...robot[trial]]).text :
    trial === 'product' ? plan(base, [env, '--product']).text :
    trial ? plan(base, [env, '--on', trial]).text : base;
const flags = resolveBuildFlagsFromIni(selected, env).buildFlags;
if (trial === 'product' || robot[trial]) console.error(flags.filter(f => /^-DFASTBEE_/.test(f)).join('\n'));
if (robot[trial]) console.error('-DUNIT_TEST\n-DCONFIG_IDF_TARGET_ESP32S3=1');
process.stdout.write(preprocess(flags, env).declarations);
""", trial], cwd=ROOT, check=True, capture_output=True, encoding="utf-8", timeout=20)
            (temporary / "feature_registry.inc").write_text(profile.stdout, encoding="utf-8")
            (temporary / "utils").mkdir()
            (temporary / "utils/PsramJsonDocument.h").write_text(
                '#include <ArduinoJson.h>\nnamespace FastBee { inline JsonDocument '
                'makeJsonDocument(size_t = 8192) { return JsonDocument(); } }\n', encoding="utf-8")
            service = (ROOT / "src/core/ManagedConfigApplyService.cpp").read_text(encoding="utf-8")
            migration = (ROOT / "src/systems/ConfigMigrationValidation.cpp").read_text(encoding="utf-8")
            adapter = service[service.index("class FeatureAdapter final"):service.index("class PeripheralAdapter final")]
            (temporary / "feature_preflight.inc").write_text(
                definition(service, "bool jsonSubset(") + "\n" +
                definition(service, "bool managedCameraAllowed(") + "\n" +
                definition(adapter, "bool validateSection(").replace(" override", "") + "\n" +
                definition(adapter, "static bool normalizeCandidate(") + "\n" +
                definition(adapter, "static bool prepareFeatureWrite(") + "\n" +
                definition(adapter, "bool preflightSection(").replace(" override", "") + "\n" +
                definition(adapter, "ManagedAdapterApplyResult applySection(").replace(" override", "") + "\n" +
                "struct Graph { JsonDocument features; uint32_t featureStateKnown = 0; "
                "bool featureStates[RuntimeFeatureManager::kMaxFeatures] = {};\n" +
                definition(migration, "bool feature(const char* key)const") + "\n};\n" +
                "bool fail(String& error, const char* code) { error = code; return false; }\n" +
                definition(migration, "bool validateFeatures("),
                encoding="utf-8")
            # Preserve the anonymous namespace and bit ordering of the real persistence codec.
            keys = source.index("constexpr const char* optionalKeys[]")
            helpers = definition(source[source.rindex("namespace {", 0, keys):], "namespace {")
            self.assertIn("uint8_t optionalBit(", helpers)
            (temporary / "feature_boot_methods.inc").write_text(
                helpers + "\n\n" + "\n\n".join(definition(source, signature) for signature in signatures),
                encoding="utf-8")
            executable = temporary / ("features.exe" if os.name == "nt" else "features")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                       *(flag for flag in profile.stderr.splitlines() if flag.startswith('-D')),
                       f"-DFASTBEE_ENABLE_WIFI_CSI={int(trial == 'wifiCsi')}",
                       f"-DFASTBEE_ENABLE_ESP_NOW={int(trial == 'espNow')}",
                       f"-DFASTBEE_ENABLE_SD_BACKGROUND={int('sdBackground' in trial)}",
                       f"-DFASTBEE_ENABLE_SD_AUDIO={int('sdAudio' in trial)}",
                       f"-DFASTBEE_ENABLE_BLE={int(trial == 'ble')}",
                       f"-DFASTBEE_MODBUS_SLAVE_ENABLE={int('modbusSlave' in trial)}",
                       f"-DFASTBEE_ENABLE_UART_FRAMES={int('uartFrames' in trial)}",
                       f"-DFASTBEE_ENABLE_LORA_UART={int('loraUart' in trial)}",
                       "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                       f"-I{temporary}", f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
                       f"-I{json_headers[0].parent}",
                       str(ROOT / "test/unit/cpp/feature_boot_snapshot_harness.cpp"),
                       str(ROOT / "src/network/FeatureStatusCatalog.cpp"),
                       str(ROOT / "src/network/FixedJsonField.cpp"), "-o", str(executable)]
            result = subprocess.run(command, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
