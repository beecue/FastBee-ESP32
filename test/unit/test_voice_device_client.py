"""Production voice turn client with a synthetic, offline enterprise handoff."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("FASTBEE_VOICE_CLIENT_ROOT", ROOT))


class VoiceDeviceClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.compiler = shutil.which("g++") or shutil.which("clang++")
        if not cls.compiler:
            raise unittest.SkipTest("C++17 compiler required")
        library = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        if not library:
            candidates = sorted((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
            if not candidates:
                raise RuntimeError("Installed ArduinoJson required")
            library = candidates[0].parent
        cls.library = library

    def run_peer(self, host, *features):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-voice-", dir=ROOT / "tmp") as folder:
            binary = Path(folder) / ("peer.exe" if os.name == "nt" else "peer")
            flags = [] if host is None else [f'-DFASTBEE_VOICE_SERVER_HOST="{host}"']
            command = [self.compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST", *flags, *features,
                       "-I" + str(SOURCE / "include"), "-I" + str(self.library),
                       str(SOURCE / "src/protocols/VoiceDeviceClient.cpp"),
                       str(ROOT / "test/unit/cpp/voice_device_client_harness.cpp"), "-o", str(binary)]
            for argv in [command, [str(binary)]]:
                result = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_turn_lifecycle_consent_replay_framing_and_late_responses(self):
        expected = hashlib.sha256(bytes(range(32)) + b"021234ABCDEF").hexdigest()
        fixture = (ROOT / "test/unit/cpp/voice_device_client_harness.cpp").read_text(encoding="utf-8")
        self.assertIn('challengeHex[] = "' + expected + '"', fixture)
        self.run_peer("voice.example.test")

    def test_panel_negotiation_requires_dedicated_board_screen_and_modbus(self):
        for board, screen, modbus, expected in [(1, 1, 1, 1), (0, 1, 1, 0), (1, 1, 0, 0), (1, 0, 1, 0)]:
            with self.subTest(board=board, screen=screen, modbus=modbus):
                self.run_peer("voice.example.test", f"-DFASTBEE_BOARD_OSPTEK_4PRO={board}",
                              f"-DFASTBEE_ENABLE_SCREEN_UI={screen}", f"-DFASTBEE_ENABLE_MODBUS={modbus}",
                              f"-DEXPECT_PANEL={expected}")
        for v3, modbus in [(True, True), (False, True), (True, False)]:
            with self.subTest(v3=v3, modbus=modbus):
                self.run_peer("voice.example.test", "-DFASTBEE_BOARD_JC1060P470C=1",
                              f"-DFASTBEE_JC_V3_APP={int(v3)}", "-DFASTBEE_ENABLE_SCREEN_UI=1",
                              f"-DFASTBEE_ENABLE_MODBUS={int(modbus)}", f"-DEXPECT_PANEL={int(v3 and modbus)}")

    def test_no_endpoint_configured(self):
        self.run_peer(None)

    def test_url_cannot_be_substituted_for_a_host(self):
        self.run_peer("https://other.invalid/path")


if __name__ == "__main__":
    unittest.main()
