"""Offline USB, clock and ESP-IDF doubles around the real firmware collector."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class EspNowServiceTest(unittest.TestCase):
    def test_opt_in_pairing_lifecycle_and_freshness(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("Requires C++17")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="esp-now-service-") as work:
            folder = Path(work)
            for name in ("core/FeatureFlags.h", "core/RuntimeFeatureManager.h", "core/MemoryBudget.h",
                         "network/NetworkManager.h", "network/OTAManager.h", "WiFi.h", "esp_event.h",
                         "esp_wifi.h", "esp_now.h", "esp_random.h", "esp_psram.h", "mbedtls/platform_util.h"):
                header = folder / name
                header.parent.mkdir(exist_ok=True)
                header.touch()
            binary = folder / "collector.exe"
            source = ROOT / "test/unit/cpp/esp_now_service_harness.cpp"
            subprocess.run([compiler, "-std=c++17", "-DFASTBEE_ENABLE_ESP_NOW=1", "-DFASTBEE_ENABLE_OTA=1",
                            "-DCONFIG_IDF_TARGET_ESP32S3=1", "-I", str(folder), "-I", str(ROOT / "include"),
                            "-I", str(ROOT / "src"), str(source), "-o", str(binary)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)
