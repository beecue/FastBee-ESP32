"""Exercise production OneWire GPIO paths without starting a sensor conversion."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_periph_exec_config_persistence import cpp_function

ROOT = Path(__file__).resolve().parents[2]


class OneWirePinTests(unittest.TestCase):
    def test_invalid_pin_and_release_reentry(self):
        source = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf8")
        signature = "if (config.type == PeripheralType::ONE_WIRE) {"
        setup = cpp_function(source, signature)
        cleanup = cpp_function(source[source.index(signature) + len(setup):], signature)
        program = """
#include <cassert>
#include <cstdint>
#define LOG_WARNINGF(...) ((void)0)
#define LOG_INFOF(...) ((void)0)
enum class PeripheralType { ONE_WIRE };
enum Mode { INPUT, INPUT_PULLUP };
static Mode mode = INPUT;
static unsigned calls = 0;
void pinMode(uint8_t pin, Mode value) {
    assert(pin == 7);
    mode = value;
    ++calls;
}
struct Config {
    PeripheralType type = PeripheralType::ONE_WIRE;
    uint8_t pin = 255;
    uint8_t getPrimaryPin() const { return pin; }
};
bool start(const Config& config) { @setup@ return false; }
void stop(const Config& config) { @cleanup@ }
int main() {
    Config config;
    assert(!start(config));
    stop(config);
    assert(calls == 0);
    config.pin = 7;
    for (unsigned i = 0; i < 100; ++i) {
        assert(start(config) && mode == INPUT_PULLUP);
        stop(config);
        assert(mode == INPUT && calls == 2 * (i + 1));
    }
}
""".replace("@setup@", setup).replace("@cleanup@", cleanup)
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp") as directory:
            exe = Path(directory) / ("pin.exe" if os.name == "nt" else "pin")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Werror", "-x", "c++", "-", "-o", str(exe)],
                           input=program, encoding="utf8", check=True, timeout=60)
            subprocess.run([str(exe)], check=True, timeout=10)
