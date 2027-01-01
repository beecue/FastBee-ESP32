"""Host-only JC7 live GB capture. No SIP endpoint, hardware or real images."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class TestJcGbCapture(unittest.TestCase):
    def test_live_capture(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-gb-") as tmp:
            directory = Path(tmp)
            for name in ("core/FeatureFlags", "core/AudioService", "core/I2CBusManager",
                         "camera/boards/JcOv02c10", "driver/isp", "esp_cache", "esp_cam_ctlr",
                         "esp_cam_ctlr_csi", "esp_heap_caps", "esp_ldo_regulator", "esp_attr",
                         "esp_h264_enc_single_hw"):
                header = directory / (name + ".h")
                header.parent.mkdir(exist_ok=True, parents=True)
                header.write_text("#pragma once\n", encoding="ascii")
            binary = directory / ("capture.exe" if os.name == "nt" else "capture")
            subprocess.run([compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                            *["-I" + str(p) for p in (directory, ROOT / "include", ROOT / "src",
                                                      ROOT / "vendor/jc1060-ov02c10")],
                            str(ROOT / "test/unit/cpp/jc_gb_capture.cpp"), "-o", str(binary)],
                           timeout=90, check=True)
            subprocess.run([str(binary)], timeout=20, check=True)

    def test_indicator_is_committed_and_consumes_touch(self):
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
        renderer = (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf8")
        self.assertLess(renderer.index("_stripeCache.submit("), renderer.index("_gbShown = _gb;"))
        update = renderer.split("bool updateGbIndicator", 1)[1].split("uint32_t gbShown", 1)[0]
        self.assertIn("!ticket || now - _gbShown.moved < 15000", update)
        self.assertLess(update.index("_gb.moved = now;"), update.index("if (!contact ||"))
        self.assertLess(update.index("if (!contact ||"), update.index("_gb.box ="))
        touch = runtime.split("renderer.gbStopHit(", 1)[1].split("const bool wasDriving", 1)[0]
        self.assertIn("Camera::JcStill::gbCancel();", touch)
        self.assertIn("gesture.suppressUntilRelease = true;", touch)
        commit = runtime.split("if (!renderer.render(*snapshot", 1)[1]
        self.assertLess(commit.index("gbCancel();"), commit.index("gbPresented(renderer.gbShown())"))
        self.assertIn("!Camera::JcStill::gbActive() &&", runtime)


if __name__ == "__main__":
    unittest.main()
