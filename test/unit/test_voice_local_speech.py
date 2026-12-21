"""Render bounded local speech offline, without a model, microphone or transport."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VoiceLocalSpeechTests(unittest.TestCase):
    def test_local_results_and_trimmed_profiles(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        library = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        if not library:
            library = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h")).parent
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-local-speech-", dir=ROOT / "tmp") as folder:
            binary = Path(folder) / ("speech.exe" if os.name == "nt" else "speech")
            for audio, voice in [(1, 1), (1, 0), (0, 0)]:
                with self.subTest(audio=audio, voice=voice):
                    command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST",
                               f"-DFASTBEE_ENABLE_AUDIO={audio}", f"-DFASTBEE_ENABLE_VOICE_CHAT={voice}",
                               "-Iinclude", "-I.", "-I" + str(library), "test/unit/cpp/voice_local_speech_harness.cpp", "-o", str(binary)]
                    for argv in [command, [str(binary)]]:
                        result = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True,
                                                encoding="utf-8", errors="replace", timeout=60)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
