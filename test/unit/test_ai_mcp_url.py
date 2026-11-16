"""Verify a partial MCP AI candidate preserves the stored custom MCP URL."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class AiMcpUrlTests(unittest.TestCase):
    def test_partial_ai_candidate_preserves_custom_mcp_url(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        json_headers = list((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        if not json_headers:
            self.skipTest("Install ArduinoJson first")
        source = (ROOT / "src/core/ManagedConfigApplyService.cpp").read_text(encoding="utf-8")
        start = source.index("class AiKeyAdapter final : public StorageSectionAdapter {")
        end = source.index("\n};\n#else", start) + len("\n};")
        adapter = source[start:end]
        self.assertIn("ManagedAdapterApplyResult applySection", adapter)
        with tempfile.TemporaryDirectory(prefix="fastbee-ai-mcp-url-") as directory:
            temporary = Path(directory)
            (temporary / "ai_mcp_url_adapter.inc").write_text(adapter, encoding="utf-8")
            executable = temporary / ("ai-mcp-url.exe" if os.name == "nt" else "ai-mcp-url")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                       "-DARDUINOJSON_ENABLE_ARDUINO_STRING=1", "-DARDUINOJSON_ENABLE_STD_STRING=0",
                       f"-I{temporary}", f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'test/helpers'}",
                       f"-I{ROOT / 'include'}", f"-I{json_headers[0].parent}",
                       str(ROOT / "test/unit/cpp/ai_mcp_url_harness.cpp"),
                       str(ROOT / "src/core/AiConfig.cpp"), "-o", str(executable)]
            result = subprocess.run(command, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
