"""Exercise real opt-in feature selection and the offline Web transformations."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class OptionalDeviceBuild(unittest.TestCase):
    def test_custom_settings(self):
        subprocess.run(["node", "scripts/test-optional-device-features.js"],
                       cwd=Path(__file__).resolve().parents[2], check=True, timeout=90)

    def test_extension_targets(self):
        root = Path(__file__).resolve().parents[2]
        (root / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-ext-") as temp:
            folder = Path(temp)
            (folder / "ArduinoJson.h").write_text("struct JsonDocument {};\n", encoding="utf-8")
            for profile, target, allowed in (
                (1, "ESP32 1", True), (2, "ESP32S3 1", True), (3, "ESP32S3 1", True),
                (1, "", False), (1, "ESP32H2 1", False), (1, "ESP32 0", False),
                (1, "ESP32S3 1", False),
                (2, "ESP32S3 0", False), (3, "ESP32 1", False), (3, "ESP32P4 1", False),
            ):
                with self.subTest(profile=profile, target=target):
                    sdk = "#define CONFIG_IDF_TARGET_" + target + "\n" if target else ""
                    (folder / "sdkconfig.h").write_text("#pragma once\n" + sdk, encoding="utf-8")
                    feature = "SD_BACKGROUND" if profile == 2 else "UART_FRAMES"
                    args = ["g++", "-std=c++17", "-fsyntax-only", "-x", "c++", "-I", temp,
                            "-I", str(root / "include"), "-DFASTBEE_CUSTOM_FEATURES=1",
                            f"-DFASTBEE_EXT_PROFILE={profile}", f"-DFASTBEE_ENABLE_{feature}=1",
                            f"-DFASTBEE_USE_PSRAM={int(profile != 1)}", "-"]
                    probe = subprocess.run(args, input=b'#include "core/FeatureFlags.h"\n',
                                           capture_output=True, timeout=20)
                    if allowed:
                        self.assertEqual(probe.returncode, 0, probe.stderr)
                    else:
                        self.assertNotEqual(probe.returncode, 0)
                        self.assertIn(b"Wrong target for this device extension", probe.stderr)

    def test_sd_media_page(self):
        subprocess.run(["node", "test/unit/test_sd_media_web.cjs"],
                       cwd=Path(__file__).resolve().parents[2], check=True, timeout=20)
