"""Execute the real WiFi provisioning state machine against driver-state regressions."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "test/unit"))
from test_periph_exec_fixed_json import definition


class WifiProvisioningDriverTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            raise unittest.SkipTest("C++17 compiler required")
        source_path = Path(os.environ.get(
            "FASTBEE_WIFI_PROVISION_SOURCE", str(ROOT / "src/network/NetworkManager.cpp")))
        source = source_path.read_text(encoding="utf-8")
        methods = "\n\n".join(definition(source, signature) for signature in (
            "bool FBNetworkManager::beginWifiProvisioning(",
            "bool FBNetworkManager::readWifiProvisioningTrial(",
            "void FBNetworkManager::updateWifiProvisioning(",
            "void FBNetworkManager::failWifiProvisioning(",
            "bool FBNetworkManager::staRetryDue(",
        ))
        cls.temp = tempfile.TemporaryDirectory(prefix="fastbee-wifi-provisioning-driver-")
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        generated = directory / "wifi_provisioning_driver_methods.inc"
        generated.write_text(methods, encoding="utf-8")
        cls.binary = directory / ("wifi-provisioning-driver.exe" if os.name == "nt" else "wifi-provisioning-driver")
        environment = dict(os.environ)
        environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
        cls.environment = environment
        built = subprocess.run([
            compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST",
            "-I" + str(directory), "-I" + str(ROOT / "test/mocks"), "-I" + str(ROOT / "include"),
            str(HERE / "cpp/wifi_provisioning_driver_harness.cpp"),
            "-o", str(cls.binary),
        ], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120,
            env=environment)
        if built.returncode:
            raise AssertionError(built.stdout + built.stderr)

    def check(self, mode):
        ran = subprocess.run([str(self.binary), mode], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=10, env=self.environment)
        self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
        self.assertIn("PASS " + mode, ran.stdout)


for _mode in (
    "ap-failure-cooldown-rollover",
    "provisioning-internal-byte-heap-only",
    "transaction-busy-retries",
    "stale-no-ssid-first-success",
    "stale-connect-failed-first-success",
    "stale-idle-is-reset",
    "clean-disconnected-is-not-reset",
    "fresh-no-ssid-still-fails",
    "fresh-connect-failed-still-fails",
    "connecting-submission-is-single-flight",
    "disconnected-sta-rejects-provisioning",
    "connected-state-rejects-provisioning",
    "connected-without-ip-does-not-succeed",
    "real-failure-allows-one-explicit-retry",
):
    setattr(WifiProvisioningDriverTests, "test_" + _mode.replace("-", "_"),
        lambda self, mode=_mode: self.check(mode))


if __name__ == "__main__":
    unittest.main(verbosity=2)
