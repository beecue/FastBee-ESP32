"""Run the OSPTEK adapter with a fake PCA9557 lease service, without hardware."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class OsptekIoProviderTests(unittest.TestCase):
    def test_direction_safety_freshness_and_shutdown(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        source = r"""
#include <cassert>
#include "peripherals/OsptekIoProvider.h"
using namespace FastBee;
static bool failRead, failWrite, busy, failInit;
static const void *inputs, *outputs;
static int writes;
static uint8_t shadow;
OsptekPca9557& OsptekPca9557::instance() {
    static OsptekPca9557 chip;
    return chip;
}
bool OsptekPca9557::acquire(const void* id, Role role, String&, uint8_t safe) {
    if (role == Role::Inputs) {
        assert(!inputs);
        inputs = id;
    } else {
        assert(role == Role::Outputs && id != inputs && !outputs && safe == 8);
        outputs = id;
        shadow = safe;
    }
    return true;
}
bool OsptekPca9557::initialize(const void* id) {
    assert(id && (id == inputs || id == outputs));
    return !failInit;
}
bool OsptekPca9557::readInputs(const void* id, uint8_t& value) {
    assert(id == inputs);
    value = 4;
    return !failRead;
}
bool OsptekPca9557::write(const void* id, uint8_t mask, uint8_t high) {
    assert(id && id == outputs && !(mask & ~DOUT) && !(high & ~mask));
    ++writes;
    if (failWrite) return false;
    shadow = (shadow & ~mask) | high;
    return true;
}
bool OsptekPca9557::release(const void* id) {
    if (busy) return false;
    if (id == inputs) inputs = nullptr;
    else {
        assert(id && id == outputs);
        outputs = nullptr;
        shadow = 8;
    }
    return true;
}
int main() {
    OsptekIoProvider di(0xff);
    assert(di.channelMask() == 6);
    assert(!di.begin(8, 0, 20, 0));
    assert(!di.begin(0, 0, 20, 0, 8));
    assert(!di.begin(0, 0, 19, 0, 6));
    assert(!inputs && !outputs);
    assert(di.begin(0, 6, 20, 0xfffffff0U, 6));
    bool high = false;
    assert(di.readChannel(2, false, 2, high) && high);
    assert(di.readChannel(1, false, 2, high) && !high);
    assert(!di.readChannel(1, true, 2, high));
    assert(!di.writeChannel(2, true, 2) && !outputs);
    const auto old = di.generation();
    failRead = true;
    assert(!di.poll(4) && di.failures() == 1);
    high = true;
    assert(!di.readChannel(1, false, 4, high) && high);
    failRead = false;
    assert(di.poll(24) && di.generation() != old && !di.failures());
    assert(!di.readChannel(1, false, 85, high));
    assert(di.shutdown(0) == IoExpanderResult::Ok && !inputs && !writes);

    OsptekIoProvider faulty(0xff);
    failInit = true;
    assert(!faulty.begin(0, 6, 20, 0, 6) && !inputs);
    failInit = false;
    OsptekIoProvider io(8);
    assert(io.channelMask() == 0x1e);
    assert(!io.begin(8, 0, 20, 0, 6));
    assert(!io.begin(2, 0, 20, 0, 6));
    assert(io.begin(24, 14, 20, 0, 6) && shadow == 8);
    assert(!io.writeChannel(5, true, 0));
    assert(io.writeChannel(4, true, 0) && shadow == 24);
    assert(io.configure(8, 30, 1, 6) && shadow == 8);
    assert(!io.writeChannel(4, true, 1));
    failWrite = true;
    assert(!io.writeChannel(3, false, 1));
    failWrite = false;
    assert(!io.poll(30) && !io.writeChannel(3, false, 30) && writes == 3);
    busy = true;
    assert(io.shutdown(0) == IoExpanderResult::Busy && io.closing() && outputs && inputs);
    busy = false;
    assert(io.shutdown(0) == IoExpanderResult::Ok && !outputs && !inputs && shadow == 8);
}
"""
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-osptek-io-") as folder:
            path = pathlib.Path(folder)
            (path / "Arduino.h").write_text("#include <string>\nusing String = std::string;\n", encoding="utf-8")
            cpp = path / "io.cpp"
            cpp.write_text(source, encoding="utf-8")
            binary = path / ("io.exe" if os.name == "nt" else "io")
            subprocess.run([compiler, "-std=c++17", "-DFASTBEE_BOARD_OSPTEK_4PRO=1",
                            f"-I{path}", f"-I{ROOT / 'include'}", str(cpp), "-o", str(binary)],
                           check=True, timeout=40)
            subprocess.run([str(binary)], check=True, timeout=10)
