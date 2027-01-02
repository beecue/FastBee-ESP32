"""Offline partition, protected-sector and board selection regressions."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    import jc1060_layout as layout
finally:
    sys.path.pop(0)


def factory(storage=0x720000):
    area = bytearray(b"\xff") * layout.CAPACITY
    table = bytearray()
    for name, kind, sub, offset, size in [
        ("nvs", 1, 2, 0x11000, 0x6000), ("phy_init", 1, 1, 0x17000, 0x1000),
        ("factory", 0, 0, 0x20000, 0x700000), ("storage", 1, 130, storage, 0x800000)
    ]:
        table.extend(struct.pack("<HBBII16sI", 0x50aa, kind, sub, offset, size, name.encode(), 0))
    table.extend(b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table).digest())
    area[0x10000:0x10000+len(table)] = table
    return area


class JcLayoutTests(unittest.TestCase):
    def test_display_draft_without_generic_pin_or_spi_access(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(dir=ROOT/"tmp", prefix="fastbee-jc-planner-") as work:
            src = Path(work)/"draft.cpp"
            src.write_text("""
#include <cassert>
#include "core/PeripheralConfig.h"
#include "core/PeripheralResourcePlanner.h"
using namespace FastBee;
int main() {
    PeripheralConfig c;
    c.id="display";
    c.type=PeripheralType::SCREEN_DISPLAY;
    initializeDisplayDefaults(c);
    auto& p=c.params.display;
    strcpy(p.backend,"dsi");strcpy(p.driver,"jd9165");strcpy(p.touchBackend,"gt911");
    p.width=1024;p.height=600;p.rst=5;p.backlight=23;
#if FASTBEE_JC_V3_APP
    p.rst=-1;
#endif
    p.touchSda=7;p.touchScl=8;p.i2cFrequency=100000;
    PreflightResult result;
    PreflightContext context{};
    const auto check = [&](){
        result.reset();
        PeripheralResourcePlanner planner(getCompiledBoardProfile(),context,result);
        return planner.addPeripheral(c,c.enabled?ClaimState::ACTIVE:ClaimState::DORMANT);
    };
    assert(check());
    unsigned addr=0,timers=0;
    for (size_t i=0;i<result.claimCount;++i) {
        const auto& r=result.claims[i];
        assert(r.kind!=ResourceKind::SPI_BUS && r.kind!=ResourceKind::SPI_CS);
        if (r.kind==ResourceKind::LEDC_TIMER) {
            ++timers;assert(r.parameterA==(FASTBEE_JC_V3_APP ? 19531U : 20000U) && r.parameterB==10);
        }
        if (r.kind==ResourceKind::I2C_ADDRESS) {
            ++addr;assert(r.index==0x5d || r.index==0x14);
        }
    }
    assert(addr==2 && timers==1);
    p.rst=0;assert(!check());p.rst=5;
    p.touchRst=22;assert(!check());p.touchRst=-1;
    p.touchInt=21;assert(!check());p.touchInt=-1;
    p.backlight=32;assert(!check());p.backlight=23;
    p.height=480;assert(!check());p.height=600;
    strcpy(p.driver,"ek79007");assert(!check());strcpy(p.driver,"jd9165");
    assert(check());c.enabled=true;assert(!check());
    c.type=PeripheralType::GPIO_DIGITAL_OUTPUT;c.pinCount=1;
    for (int pin=0;pin<=54;++pin) {c.pins[0]=pin;assert(!check());}
}
""", encoding="utf-8")
            binary = Path(work)/"draft.exe"
            command = [compiler, "-std=c++17", "-DUNIT_TEST", "-DFASTBEE_BOARD_JC1060P470C=1",
                            "-DFASTBEE_JC_P4_DISPLAY=1", "-DCONFIG_IDF_TARGET_ESP32P4=1",
                            "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                            "-Itest/unit/cpp/mocks", "-Itest/mocks", "-Iinclude", src,
                            "src/core/BoardProfile.cpp", "src/core/PeripheralResourcePlanner.cpp",
                            "src/core/PeripheralNetworkResources.cpp", "-o", binary]
            for mode in (0, 1):
                with self.subTest(v3=mode):
                    flags = ["-DCHIP_IS_ESP32P4=1", "-DFASTBEE_ENABLE_AUDIO=1"] if mode else []
                    subprocess.run([*command, f"-DFASTBEE_JC_V3_APP={mode}", *flags], check=True, cwd=ROOT)
                    subprocess.run([binary], check=True)

    def test_reject_c5_storage_overwrite(self):
        boot = dict(offset="0x2000", bytes=24896)
        self.assertEqual(layout.boot_intersection(boot), [
            dict(candidate="partitions.bin", protected="bootloader",
                 start="0x8000", endExclusive="0x8140", bytes=320)])
        self.assertEqual(layout.boot_intersection(dict(offset="0x2000", bytes=0x6000)), [])
        parts = layout.partition_map(factory())
        overlaps = layout.intersections(parts, layout.C5_LAYOUT)
        self.assertEqual([(o["candidate"], o["protected"], o["bytes"]) for o in overlaps],
                         [("factory", "storage", 0x500000), ("nvs", "storage", 0x10000),
                          ("spiffs", "storage", 0x210000)])
        self.assertFalse(layout.intersections(parts, {"adjacent": dict(offset=0xF20000, size=1)}))
        self.assertEqual(layout.intersections(parts, {"partial": dict(offset=0xF1ffff, size=2)})[0]["bytes"], 4096)
        for off, size in ((-1, 2), (0, 0), (0xffffff, 2)):
            with self.assertRaises(ValueError):
                layout.intersections(parts, {"bad": dict(offset=off, size=size)})

    def test_rehearsal_includes_unpartitioned_tail(self):
        data = factory()
        data[-1] = 5
        result = layout.rehearse(data, bytes(data))
        self.assertEqual(result["sha256"], hashlib.sha256(data).hexdigest())
        self.assertEqual(result["sectors"], 4096)
        self.assertFalse(result["physicalRestore"])
        with self.assertRaisesRegex(ValueError, "0xfff000"):
            layout.rehearse(data, factory())
        with self.assertRaises(ValueError):
            layout.rehearse(data, data[:-1])

    def test_bad_or_ambiguous_reads(self):
        data = factory()
        with self.assertRaises(ValueError):
            layout.audit(data)  # table alone is insufficient
        data[0x10080] ^= 1
        with self.assertRaises(ValueError):
            layout.partition_map(data)
        with self.assertRaises(ValueError):
            layout.audit(data, factory())
        with self.assertRaises(ValueError):
            layout.partition_map(factory(0x730000))
        data = factory()
        data[0x8000:0x8c00] = data[0x10000:0x10c00]
        with self.assertRaisesRegex(ValueError, "Ambiguous"):
            layout.partition_map(data)

    def test_board_gpio_and_wrong_targets(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(dir=ROOT/"tmp", prefix="fastbee-jc-board-") as work:
            src = Path(work)/"board.cpp"
            src.write_text("""
#include "camera/boards/Jc1060P470C.h"
#include "network/BoardProfileCatalog.h"
#include <cstdio>
#include <cassert>
#include <cstring>
using namespace FastBee;
int main() {
    const auto& b = getCompiledBoardProfile();
    assert(b.id == BoardProfileId::JC1060P470C && &getBoardProfile(b.id) == &b);
    assert(!strcmp(b.key, "jc1060p470c-i-w-y-v3") && strstr(b.displayName, "UNVERIFIED"));
    for (int i = 0; i <= 54; ++i) {
        auto pin = findBoardPin(b, i);
        assert(pin && !pin->capabilities && pin->policy == PinPolicy::HARD_FORBIDDEN);
    }
    assert(b.defaults.i2cSda == BOARD_PIN_NONE && !b.resources.spiBusCount);
    BoardProfileCatalog catalog(&b, CHIP_NAME);
    size_t size=catalog.measureLength(), received=0;
    uint8_t chunk[37];
    while (auto n=catalog.read(chunk, sizeof(chunk))) received+=fwrite(chunk,1,n,stdout);
    assert(received==size && catalog.valid());
}
""", encoding="utf-8")
            binary = Path(work)/"board.exe"
            base = [compiler, "-std=c++17", "-Iinclude", "-DFASTBEE_BOARD_JC1060P470C=1"]
            p4 = "-DCONFIG_IDF_TARGET_ESP32P4=1"
            subprocess.run([*base, p4, "src/core/BoardProfile.cpp", "src/network/BoardProfileCatalog.cpp",
                            src, "-o", binary], check=True, cwd=ROOT)
            catalog = json.loads(subprocess.check_output([binary]))["data"]
            self.assertEqual(catalog["activeProfileId"], "jc1060p470c-i-w-y-v3")
            profile, = catalog["profiles"]
            self.assertTrue(profile["active"])
            self.assertEqual(profile["chip"], "ESP32-P4")
            self.assertFalse(profile["hardwareVerified"])
            self.assertEqual(profile["pinCount"], 55)
            for bad in [["-DCONFIG_IDF_TARGET_ESP32S3=1"], [p4, "-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1"],
                        [p4, "-DFASTBEE_PROBE_WAVESHARE_KIT=32511"], [p4, "-DFASTBEE_ENABLE_CAMERA=1"]]:
                result = subprocess.run([*base, *bad, "-fsyntax-only", src], cwd=ROOT, capture_output=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"JC1060 requires", result.stderr)
