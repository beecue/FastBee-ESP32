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
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST",
                       "-DFASTBEE_ENABLE_AUDIO=1", "-DFASTBEE_ENABLE_VOICE_CHAT=1",
                       "-DFASTBEE_BOARD_OSPTEK_4PRO=1", "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DFASTBEE_ENABLE_MODBUS=1", '-DFASTBEE_VOICE_SERVER_HOST="voice.example.test"',
                       "-I" + str(target), "-Iinclude", "-I.", "-I" + str(library),
                       "src/protocols/VoiceDeviceClient.cpp", "test/unit/cpp/voice_audio_worker_harness.cpp",
                       "-o", str(binary)]
            for argv in [command, [str(binary)]]:
                result = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
