"""Run the real voice turn and audio owner against synthetic local I/O."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VoiceAudioWorkerTests(unittest.TestCase):
    def test_single_owner_and_local_voice_isolation(self):
        self.run_worker(["-DFASTBEE_BOARD_OSPTEK_4PRO=1"])

    def test_jc_v3_hosted_voice_and_camera_exclusion(self):
        self.run_worker(["-DFASTBEE_BOARD_JC1060P470C=1", "-DFASTBEE_JC_V3_APP=1",
                         "-DFASTBEE_JC_P4_DISPLAY=1", "-DCONFIG_IDF_TARGET_ESP32P4=1", "-DCHIP_IS_ESP32P4=1"])

    def run_worker(self, board):
        from test.unit.test_io_expander_manager import function

        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        library = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        if not library:
            candidates = sorted((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
            if not candidates:
                raise RuntimeError("Installed ArduinoJson required")
            library = candidates[0].parent
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-voice-audio-", dir=ROOT / "tmp") as folder:
            target = Path(folder)
            for path in ("core/RuntimeFeatureManager.h", "core/MemoryBudget.h", "network/VoiceHttpsChannel.h",
                         "peripherals/AudioEs8311.h", "WiFi.h", "Arduino.h", "esp_heap_caps.h",
                         "esp_mac.h", "nvs.h"):
                fake = target / path
                fake.parent.mkdir(exist_ok=True)
                fake.touch()
            binary = target / ("voice.exe" if os.name == "nt" else "voice")
            # Keep the physical identity branch even though the TLS peer is synthetic.
            channel = (ROOT / "include/network/VoiceHttpsChannel.h").read_text(encoding="utf8")
            (target / "pairing.inc").write_text(function("bool pairingMaterial(", channel), encoding="utf8")
            if "-DFASTBEE_JC_V3_APP=1" in board:
                # Exercise the screen owner's real decision while the audio worker
                # is still in the simulated peer or codec, before the next repaint.
                runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
                invalidate = function("auto invalidateTurn = [&]()", runtime)
                start = runtime.index("if (voiceTurnRevision && (")
                end = runtime.index("invalidateTurn();", start) + len("invalidateTurn();")
                (target / "voice_page.inc").write_text(invalidate + ";\n" + runtime[start:end], encoding="utf8")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST",
                       "-DFASTBEE_ENABLE_AUDIO=1", "-DFASTBEE_ENABLE_VOICE_CHAT=1",
                       *board, "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DFASTBEE_ENABLE_MODBUS=1",
                       '-DFASTBEE_VOICE_SERVER_HOST="voice.example.test"',
                       "-I" + str(target), "-Iinclude", "-I.", "-I" + str(library),
                       "src/protocols/VoiceDeviceClient.cpp", "test/unit/cpp/voice_audio_worker_harness.cpp",
                       "-o", str(binary)]
            for argv in [command, [str(binary)]]:
                result = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
