"""Offline tests only. No network, radio or credentials."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class LimitedProvisioning(unittest.TestCase):
    def test_atomic_network_commit(self):
        from test_periph_exec_fixed_json import definition
        source = (ROOT / "src/network/NetworkManager.cpp").read_text(encoding="utf-8")
        include = Path(os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE",
                                      ROOT / ".pio/libdeps/native/ArduinoJson/src"))
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-commit-") as directory:
            binary = Path(directory) / "commit.exe"
            (Path(directory) / "ble_commit.inc").write_text(
                definition(source, "bool FBNetworkManager::commitBleTrial("), encoding="utf-8")
            subprocess.run([shutil.which("g++") or "g++", "-std=c++17", "-Wall", "-Wextra",
                            "-Werror", "-I", "include", "-I", str(include), "-I", directory,
                            "test/unit/cpp/ble_commit.cpp", "-o", str(binary)],
                           check=True, timeout=60, cwd=ROOT)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_window_and_frame(self):
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-window-") as directory:
            binary = Path(directory) / "window.exe"
            subprocess.run([shutil.which("g++") or "g++", "-std=c++17", "-Wall", "-Wextra",
                            "-Werror", "-I", "include", "test/unit/cpp/ble_window.cpp", "-o",
                            str(binary)], check=True, timeout=60, cwd=ROOT)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_restricted_host_and_resource_release(self):
        impl = (ROOT / "src/network/BLEProvisioner.cpp").read_text(encoding="utf-8")
        for guard in ("sm_sc_only = 1", "sm_mitm = 1", "sm_bonding = 0", "passkeyIssued &&",
                      "sec_state.encrypted", "sec_state.authenticated", "sec_state.key_size != 16",
                      "ConfigTransaction::mutex()", "cfg.networks.empty()", "cfg.staSSID.isEmpty()",
                      "Window::windowMs", "esp_random()", "network->beginWifiProvisioning(",
                      "readWifiProvisioningTrial", "WIFI_AUTH_WPA2_PSK", "cfg.apPassword.length() < 12",
                      "nimble_port_stop()", "nimble_port_deinit()", "cleanupPending = !clean"):
            self.assertIn(guard, impl)
        for forbidden in ("Serial.", "LOG_INFO", "LOGGER.", "ble_store_config_init", "nvs_flash_erase",
                          "device.json", "updateDeviceConfig", "setPassword", "esp_restart"):
            self.assertNotIn(forbidden, impl)
        network = (ROOT / "src/network/NetworkManager.cpp").read_text(encoding="utf-8")
        check = network.split("void FBNetworkManager::updateWifiProvisioning(")[1].split("if (!saved)")[0]
        for guard in ("BLEProvisioner::validWindow", "WiFi.SSID() != _wifiProvSsid", "target_mismatch"):
            self.assertLess(check.index(guard), check.index("saved = saveNetworkConfig()"))
        self.assertNotIn("WiFi trial started: SSID=", network)
        status = impl.split("void BLEProvisioner::fillStatusJson")[1]
        for forbidden in ("password", "passkey", "ssid", "pairing"):
            self.assertNotIn(forbidden, status.lower())

    def test_web(self):
        subprocess.run(["node", "test/unit/test_optional_ble_web.cjs"], cwd=ROOT, check=True, timeout=15)
