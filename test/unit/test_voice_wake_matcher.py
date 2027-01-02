"""Exercise the on-device isolated word matcher without a microphone or network."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VoiceWakeMatcherTests(unittest.TestCase):
    def test_streaming_templates_and_rejection(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-wake-", dir=ROOT / "tmp") as folder:
            binary = Path(folder) / ("wake.exe" if os.name == "nt" else "wake")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I.",
                       "test/unit/cpp/voice_wake_matcher_harness.cpp", "-o", str(binary)]
            for argv in [command, [str(binary)]]:
                result = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
