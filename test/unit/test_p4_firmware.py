"""P4 host firmware layout, revision and image composition."""
import hashlib
import importlib.util
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


IDF = Path(__file__).resolve().parents[2] / "scripts/idf"
with patch.object(sys, "path", [str(IDF), *sys.path]):
    spec = importlib.util.spec_from_file_location("p4_firmware", IDF / "p4_firmware.py")
    fw = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fw)


def partition_table(app_offset=0x800000):
    table = b""
    for kind, sub, offset, size, name in [(0, 0, app_offset, 0x500000, b"factory"),
                                          (1, 2, 0xd00000, 0x10000, b"nvs"),
                                          (1, 130, 0xd10000, 0x2f0000, b"spiffs")]:
        table += struct.pack("<HBBII16sI", 0x50aa, kind, sub, offset, size, name, 0)
    trailer = b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table, usedforsecurity=False).digest()
    return (table + trailer).ljust(0xc00, b"\xff")


class P4FirmwareTests(unittest.TestCase):
    def test_c5_radio_band_readback(self):
        root = IDF.parents[1]
        source = (root / "src/network/WiFiManager.cpp").read_text(encoding="utf-8")
        guard = "CHIP_IS_ESP32P4 && CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5 && CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G"
        network = (root / "src/network/NetworkManager.cpp").read_text(encoding="utf-8")
        ap = source.split("bool WiFiManager::startAPMode()", 1)[1]
        self.assertLess(ap.index("ensureHostedAutoBand()"), ap.index("WiFi.mode(targetMode)"))
        ap = ap.split("WiFi.mode(targetMode)", 1)[1]
        self.assertLess(ap.index("ensureHostedAutoBand()"), ap.index("WiFi.softAP("))
        sta = source.split("bool WiFiManager::connectToWiFi()", 1)[1]
        self.assertLess(sta.index("ensureHostedAutoBand()"), sta.index("selectBestNetwork("))
        for entry, action, recovery in (
            ("if (_bootStaRetryScanState == BootStaRetryScanState::DRIVER_STA_SETTLE)", "WiFi.scanNetworks(", "resetBootStaRetryScan();"),
            ("if (_apProbeState == ApProbeState::STA_SETTLE)", "WiFi.begin(", "ApProbeState::RESTORE_AP"),
            ("bool FBNetworkManager::ensureLastResortAP()", "WiFi.softAP(", "return false;"),
        ):
            before = network.split(entry, 1)[1].split(action, 1)[0]
            self.assertIn(recovery, before.split("if (!WiFiManager::ensureHostedAutoBand())", 1)[1])
        diag = source.split("BandDiagnosis WiFiManager::diagnoseBandMismatch", 1)[1]
        self.assertLess(diag.index("ensureHostedAutoBand()"), diag.index("WiFi.scanNetworks("))
        only5 = diag.split("if (has5GHz && !has24GHz)", 1)[1].split("#else", 1)[0]
        self.assertIn("#if " + guard, only5)
        self.assertIn("return BandDiagnosis::BAND_OK;", only5)
        start = source.index("bool WiFiManager::ensureHostedAutoBand()")
        helper = source[start:source.index("\n}", start) + 2].replace("WiFiManager::", "")
        self.assertIn("#if " + guard, helper)
        program = r"""
#include <cassert>
#define CHIP_IS_ESP32P4 1
#define CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5 1
#define CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G 1
#define LOG_INFOF(...)
#define LOG_ERRORF(...)
using wifi_band_mode_t = int;
constexpr int WIFI_BAND_MODE_AUTO=3, ESP_OK=0;
int current=3, writes=0, failRead=0, failWrite=0;
bool ignore=false;
int esp_wifi_get_band_mode(int* mode) { *mode=current; return failRead; }
int esp_wifi_set_band_mode(int mode) {
    ++writes;
    if (!ignore && !failWrite) current=mode;
    return failWrite;
}
""" + helper + r"""
int main() {
    assert(ensureHostedAutoBand() && writes == 0);
    current=2;
    assert(ensureHostedAutoBand() && current == 3 && writes == 1);
    current=2; ignore=true;
    assert(!ensureHostedAutoBand() && writes == 2);
    ignore=false; failWrite=1;
    assert(!ensureHostedAutoBand() && writes == 3);
    failWrite=0; failRead=1;
    assert(!ensureHostedAutoBand() && writes == 4);
}
"""
        with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-band-") as folder:
            exe = Path(folder) / "band.exe"
            subprocess.run(["g++", "-std=c++17", "-x", "c++", "-", "-o", str(exe)],
                           input=program.encode(), check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_hosted_boot_excludes_competing_web_scan(self):
        src = IDF.parents[1] / "src"
        framework = (src / "core/FastBeeFramework.cpp").read_text(encoding="utf-8")
        startup = framework.split("bool FastBeeFramework::initialize()", 1)[1]
        gate = startup.index("if (!startHostedLink())")
        self.assertIn("#if CHIP_IS_ESP32P4 && CONFIG_ESP_WIFI_REMOTE_ENABLED", startup[:gate])
        self.assertLess(gate, startup.index("new AsyncWebServer("))
        self.assertIn("return false;", startup[gate:startup.index("new AsyncWebServer(")])
        self.assertLess(gate, startup.index("network->initialize()"))
        provision = (src / "network/handlers/ProvisionRouteHandler.cpp").read_text(encoding="utf-8")
        setup = provision.split("void ProvisionRouteHandler::setupRoutes(", 1)[1].split("\n}", 1)[0]
        scan = provision.split("void ProvisionRouteHandler::handleWiFiScan(", 1)[1].split("\n}", 1)[0]
        self.assertIn("#if !(CHIP_IS_ESP32P4 && CONFIG_ESP_WIFI_REMOTE_ENABLED)", setup)
        # Resolve nested radio guards before checking each scan path.
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++ preprocessor required for the P4 scan contract")
        source = (setup + "\nSCAN_REQUEST_HANDLER\n" + scan + "\n").encode()
        for p4, remote in ((1, 1), (0, 0), (1, 0), (0, 1)):
            for csi, esp_now in ((0, 0), (1, 0), (0, 1)):
                with self.subTest(p4=p4, remote=remote, csi=csi, esp_now=esp_now):
                    result = subprocess.run(
                        [compiler, "-E", "-P", "-x", "c++", f"-DCHIP_IS_ESP32P4={p4}",
                         f"-DCONFIG_ESP_WIFI_REMOTE_ENABLED={remote}",
                         f"-DFASTBEE_ENABLE_WIFI_CSI={csi}", f"-DFASTBEE_ENABLE_ESP_NOW={esp_now}", "-"],
                        input=source, stdout=subprocess.PIPE, check=True, timeout=15)
                    boot, request = result.stdout.split(b"SCAN_REQUEST_HANDLER")
                    self.assertEqual(boot.count(b"_launchScanTask();"), 0 if p4 and remote else 1)
                    self.assertEqual(request.count(b"_launchScanTask();"), 1)

    def test_hosted_rpc_ready_and_timeout(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        root = IDF.parents[1]
        source = (root / "src/core/FastBeeFramework.cpp").read_text(encoding="utf-8")
        start = source.index("bool startHostedLink()")
        body = source[start:source.index("\n}", start) + 2]
        harness = r"""
#include <cassert>
#include <cstdint>
struct esp_hosted_coprocessor_fwver_t { uint32_t major1, minor1, patch1; };
uint32_t tick = UINT32_MAX - 500;
unsigned starts = 0, queries = 0, readyAt = 0, replies = 0;
bool cached = false, canStart = true;
struct { bool begin() { return true; } } Network;
constexpr int ESP_OK = 0;
uint32_t millis() { return tick; }
void delay(uint32_t ms) { tick += ms; }
bool hostedInitWiFi() { ++starts; return canStart; }
void hostedGetSlaveVersion(uint32_t* major, uint32_t*, uint32_t*) { *major = cached ? 2 : 0; }
int esp_hosted_get_coprocessor_fwversion(esp_hosted_coprocessor_fwver_t* v) {
    v->major1 = 2; // Even a failed RPC may have touched the output.
    return ++queries == readyAt ? ESP_OK : -1;
}
void LOG_INFOF(const char*, unsigned, unsigned, unsigned, unsigned long) { ++replies; }
""" + body + r"""
int main() {
    readyAt = 5;
    assert(startHostedLink() && starts == 1 && queries == 5 && replies == 1);
    queries = 0; readyAt = 9;
    assert(!startHostedLink() && starts == 2 && queries == 8 && replies == 1);
    cached = true;
    assert(startHostedLink() && starts == 3 && queries == 8 && replies == 2);
    canStart = false;
    assert(!startHostedLink() && starts == 4 && queries == 8 && replies == 2);
}
"""
        (root / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-hosted-") as folder:
            binary = Path(folder) / "hosted.exe"
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-x", "c++", "-",
                            "-o", binary], input=harness.encode(), timeout=90, check=True)
            subprocess.run([binary], timeout=5, check=True)

    def test_revision_and_usb_requirements(self):
        self.assertEqual(fw.ENV, "esp32p4-F16R32")
        early = fw.settings(103)
        self.assertEqual(early["ESP32P4_SELECTS_REV_LESS_V3"], "y")
        self.assertEqual(early["ESP32P4_REV_MIN_100"], "y")
        self.assertEqual(early["ESP_CONSOLE_USB_SERIAL_JTAG"], "y")
        self.assertEqual(fw.settings(300)["ESP32P4_REV_MIN_300"], "y")
        self.assertEqual(fw.settings(301)["ESP32P4_SELECTS_REV_LESS_V3"], "n")
        for invalid in (0, 99, 200, 299, 400):
            with self.assertRaises(ValueError):
                fw.settings(invalid)

    def test_flash_files_require_all_roles_and_exact_offsets(self):
        args = {"flash_files": {}}
        for role, (name, file) in fw.IDF_FILES.items():
            offset = hex(fw.OFFSETS[name])
            args[role] = {"file": file, "offset": offset, "encrypted": "false"}
            args["flash_files"][offset] = file
        fw.check_files(args)
        args["flash_files"]["0x9000"] = "nvs.bin"
        with self.assertRaises(ValueError):
            fw.check_files(args)
        del args["flash_files"]["0x9000"]
        for offset in ("0x10000", "0x20000"):
            args["app"]["offset"] = offset
            with self.assertRaises(ValueError):
                fw.check_files(args)

    def test_factory_image_excludes_vendor_regions_and_oversize_segments(self):
        blobs = {"bootloader.bin": b"boot", "partitions.bin": partition_table(),
                 "firmware.bin": b"app", "littlefs.bin": b"w" * 0x2f0000}
        result = fw.merged(blobs)
        self.assertEqual(len(result), 16 << 20)
        self.assertEqual(result[0x2000:0x2004], b"boot")
        self.assertEqual(result[0x800000:0x800003], b"app")
        self.assertEqual(result[0xd10000:], blobs["littlefs.bin"])
        self.assertFalse(result[0x9000:0x800000].strip(b"\xff"))
        self.assertFalse(result[0xd00000:0xd10000].strip(b"\xff"))
        for key, bad in (("partitions.bin", partition_table(0x20000)),
                         ("bootloader.bin", b"x" * 0x6001), ("firmware.bin", b"x" * 0x500001),
                         ("littlefs.bin", b"x"), ("unexpected.bin", b"x")):
            with self.assertRaises(ValueError):
                fw.merged({**blobs, key: bad})

    def test_p4_chip_id_digest_and_revision_header(self):
        def image(chip):
            raw = bytearray(48)
            raw[:4] = bytes([0xe9, 1, 2, 0x40])
            struct.pack_into("<HBHH", raw, 12, chip, 0, 100, 199)
            raw[23] = 1
            struct.pack_into("<II", raw, 24, 0x40000000, 4)
            raw[-1] = 0xef
            return bytes(raw) + hashlib.sha256(raw).digest()

        header = fw.images.image_header(image(18), "esp32p4", 16)
        self.assertEqual(header["chipRevision"], dict(legacyMin=0, minFull=100, maxFull=199))
        self.assertEqual(header["frequencyMHz"], "40")
        settings = dict(flash_mode="dio", flash_size="16MB", flash_freq="40m")
        args = dict(flash_settings=settings, write_flash_args=[
            field for k, v in settings.items() for field in ("--" + k, v)])
        fw.images.check_idf_flash_settings(args, {"app": header, "boot": header}, 16, "esp32p4")
        settings["flash_freq"] = args["write_flash_args"][-1] = "80m"
        with self.assertRaises(ValueError):
            fw.images.check_idf_flash_settings(args, {"app": header, "boot": header}, 16, "esp32p4")
        for invalid in (image(9), image(18)[:-1]):
            with self.assertRaises(ValueError):
                fw.images.image_header(invalid, "esp32p4", 16)


if __name__ == "__main__":
    unittest.main()
