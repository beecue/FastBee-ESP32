"""Offline checks for the 08g board recipes. No SDK or connected boards needed."""

import importlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
IDF = ROOT / "scripts/idf"


class IdfBoardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        imports = patch.dict(sys.modules)
        imports.start()
        cls.addClassCleanup(imports.stop)
        for script in IDF.glob("*.py"):
            sys.modules.pop(script.stem, None)
        sys.path.insert(0, str(IDF))
        cls.addClassCleanup(sys.path.remove, str(IDF))
        cls.build = importlib.import_module("build")
        cls.baseline = importlib.import_module("baseline")

    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-board-")
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)

    def test_board_matrix_preserves_bus_stack_and_usb_choices(self):
        registry = json.loads((IDF / "libraries.json").read_text(encoding="utf-8"))
        targets = [key for key in registry if key != "common"]
        self.assertEqual(10, len(targets))
        development = json.loads((IDF / "development.json").read_text(encoding="utf-8"))
        self.assertEqual(["esp32s3-F4R0"], list(development))
        self.assertTrue(set(development).isdisjoint(targets))
        registry.update(development)
        for target in [*targets, *development]:
            with self.subTest(target=target):
                board = self.build.board_profile(target)
                flags, _ = self.build._settings(ROOT, target)
                chip = target.split("-")[0]
                native = target == "esp32s3-F16R8"
                self.assertEqual("dio_qspi" if chip == "esp32" else "qio_opi" if native else "qio_qspi",
                                 board["memoryType"])
                self.assertEqual(40 if chip == "esp32" else 80, board["flashMHz"])
                self.assertEqual(1536 if chip in ("esp32", "esp32s3") else 2304, board["idleBytes"])
                self.assertEqual(1536 if chip in ("esp32", "esp32s3") else 1024, board["ipcBytes"])
                self.assertEqual(target.endswith("R8"), "-DBOARD_HAS_PSRAM" in flags)
                self.assertEqual(native, board["nativeUSB"])
                self.assertEqual("-DFASTBEE_ENABLE_CELLULAR=1" in flags,
                                 "vshymanskyy/TinyGSM@0.12.0" in registry[target])
        for target in ("common", "native", "esp32c3-F4R8", "esp32s3-F16R8-screen"):
            with self.assertRaisesRegex(ValueError, "unsupported IDF environment"):
                self.build.board_profile(target)

    def test_platform_board_rejects_wrong_clock_flash_or_psram_bus(self):
        check = self.baseline._check_board
        target = "esp32s3-F16R8"
        build = dict(mcu="esp32s3", variant="esp32s3", flash_mode="qio", f_cpu="240000000L",
                     f_flash="80000000L", psram_type="opi", arduino=dict(memory_type="qio_opi"))
        board = dict(upload=dict(flash_size="16MB"), build=build)
        check(ROOT, target, board)
        for key, value in (("mcu", "esp32"), ("flash_mode", "dio"), ("psram_type", "qspi"),
                           ("memory_type", "qio_qspi"), ("f_image", "40000000L"),
                           ("f_boot", "40000000L"), ("f_cpu", "160000000L")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(ROOT, target, dict(board, build={**build, key: value}))
        with self.assertRaisesRegex(ValueError, "flash size"):
            check(ROOT, target, dict(board, upload=dict(flash_size="8MB")))

    def test_effective_options_reject_framework_usb_and_psram_drift(self):
        for target in ("esp32c3-F4R0", "esp32s3-F8R8", "esp32s3-F16R8"):
            profile = self.build.board_profile(target)
            flags, partition = self.build._settings(ROOT, target)
            defines = [f[2:].split("=", 1) if "=" in f else f[2:] for f in flags if f.startswith("-D")]
            if target == "esp32s3-F8R8":
                defines.append(["ARDUINO_USB_MODE", "1"])
            defines.extend(["ESP32_ARDUINO_LIB_BUILDER", "ARDUINO_PARTITION_" + partition.stem])
            path = self.folder / "build-options.txt"

            def check(items, framework="arduino"):
                fields = dict(BOARD=profile["board"], BOARD_MCU=profile["chip"], PIOFRAMEWORK=[framework],
                              PIOPLATFORM="espressif32", CPPDEFINES=items)
                path.write_text("".join(f"  '{key}': {value!r},\n" for key, value in fields.items()), encoding="utf-8")
                return self.build._flags(flags, path, profile, partition.stem)

            with self.subTest(target=target):
                check(defines)
                with self.assertRaisesRegex(ValueError, "PIOFRAMEWORK"):
                    check(defines, "espidf")
                with self.assertRaisesRegex(ValueError, "PSRAM"):
                    check([x for x in defines if x != "BOARD_HAS_PSRAM"] if profile["psramMiB"]
                          else [*defines, "BOARD_HAS_PSRAM"])
                mode = "1" if profile["nativeUSB"] else "0"
                with self.assertRaisesRegex(ValueError, "USB"):
                    check([x for x in defines if x[0] != "ARDUINO_USB_MODE"] + [["ARDUINO_USB_MODE", mode]])

    def test_defaults_replace_stale_flash_choices_and_legacy_stack_aliases(self):
        (self.folder / "Kconfig.projbuild").write_text("config ARDUINO_SELECTIVE_WiFi\n", encoding="utf-8")
        base = ('CONFIG_ESPTOOLPY_FLASHMODE_QIO=y\nCONFIG_FLASHMODE_QIO=y\n'
                'CONFIG_LIB_BUILDER_FLASHMODE="qio"\nCONFIG_LIB_BUILDER_FLASHFREQ="80m"\n'
                'CONFIG_ESPTOOLPY_FLASHFREQ_80M=y\nCONFIG_ESPTOOLPY_FLASHFREQ="80m"\n'
                'CONFIG_SPIRAM_SPEED_80M=y\nCONFIG_SPIRAM_OCCUPY_HSPI_HOST=y\n'
                'CONFIG_SPIRAM_MODE_QUAD=y\n# CONFIG_SPIRAM_BOOT_HW_INIT is not set\n'
                'CONFIG_ESP_WIFI_STATIC_TX_BUFFER=y\nCONFIG_ESP32_WIFI_STATIC_TX_BUFFER=y\n'
                'CONFIG_ESP_WIFI_RX_BA_WIN=16\nCONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS=0\n'
                'CONFIG_FREERTOS_IDLE_TASK_STACKSIZE=1024\nCONFIG_ESP_IPC_TASK_STACK_SIZE=1024\n'
                'CONFIG_IPC_TASK_STACK_SIZE=1024\nCONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN=16384\n')
        for target in ("esp32-F4R0", "esp32-F8R8", "esp32s3-F8R8", "esp32s3-F16R8"):
            with self.subTest(target=target):
                profile = self.build.board_profile(target)
                config = f'CONFIG_IDF_TARGET="{profile["chip"]}"\n' + base
                (self.folder / "sdkconfig").write_text(config, encoding="utf-8")
                text = self.build._defaults(self.folder, self.folder, profile, ["WiFi"])
                self.assertIn("CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN=16384", text)
                self.assertIn("CONFIG_FREERTOS_IDLE_TASK_STACKSIZE=1536", text)
                self.assertEqual(1, text.count("CONFIG_ESP_IPC_TASK_STACK_SIZE=1536"))
                self.assertNotIn("CONFIG_ESP_IPC_TASK_STACK_SIZE=1024", text)
                self.assertNotIn("CONFIG_IPC_TASK_STACK_SIZE=", text)
                if target.startswith("esp32-"):
                    for word in ("80M", "80m", "QIO", "OCCUPY_HSPI_HOST"):
                        self.assertNotIn(word, text)
                    for word in ("FLASHFREQ_40M=y", "FLASHMODE_DIO=y", "SPIRAM_SPEED_40M=y"):
                        self.assertIn(word, text)
                elif profile["nativeUSB"]:
                    for word in ("SPIRAM_MODE_OCT=y", "SPIRAM_BOOT_INIT=y", "ESP_WIFI_DYNAMIC_TX_BUFFER_NUM=32",
                                 "ESP_WIFI_RX_BA_WIN=6", "LWIP_TCP_OOSEQ_MAX_PBUFS=4"):
                        self.assertIn(word, text)
                    self.assertNotIn("STATIC_TX_BUFFER", text)
                    self.assertNotIn("SPIRAM_MODE_QUAD", text)
                else:
                    self.assertIn("CONFIG_SPIRAM_MODE_QUAD=y", text)
                    self.assertIn("CONFIG_ESP_WIFI_STATIC_TX_BUFFER=y", text)

    def test_board_check_uses_generated_boot_and_app_headers(self):
        profile = self.build.board_profile("esp32s3-F16R8")
        boot = ('IDF_TARGET "esp32s3"', 'ESPTOOLPY_FLASHMODE_QIO 1', 'ESPTOOLPY_FLASHMODE "dio"',
                'ESPTOOLPY_FLASHFREQ_80M 1', 'ESPTOOLPY_FLASHFREQ "80m"', 'ESPTOOLPY_FLASHSIZE_16MB 1',
                'ESPTOOLPY_FLASHSIZE "16MB"')
        app = (*boot, "SPIRAM 1", "SPIRAM_MODE_OCT 1", "SPIRAM_SPEED 80", "SPIRAM_TYPE_AUTO 1",
               "SPIRAM_BOOT_HW_INIT 1", "SPIRAM_BOOT_INIT 1", "SPIRAM_IGNORE_NOTFOUND 1",
               "SPIRAM_USE_MALLOC 1", "SPIRAM_MALLOC_ALWAYSINTERNAL 4096", "TINYUSB_ENABLED 1",
               "TINYUSB_CDC_ENABLED 1", "FREERTOS_USE_TRACE_FACILITY 1", "FREERTOS_NUMBER_OF_CORES 2",
               "FREERTOS_IDLE_TASK_STACKSIZE 1536", "ESP_IPC_TASK_STACK_SIZE 1536", "ESP_IPC_ENABLE 1",
               "ARDUINO_SELECTIVE_COMPILATION 1")
        path = self.folder / "sdkconfig.h"
        for bootloader, keys in ((True, boot), (False, app)):
            header = "".join(f"#define CONFIG_{key}\n" for key in keys)
            path.write_text(header, encoding="utf-8")
            self.build._check_board_sdk(path, profile, bootloader)
            for key in keys:
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, "SDK setting"):
                    path.write_text(header.replace(key + "\n", key + "x\n"), encoding="utf-8")
                    self.build._check_board_sdk(path, profile, bootloader)

    def test_native_usb_driver_requires_pinned_archive_and_companion_header(self):
        (self.folder / "versions.txt").write_text("tinyusb: master eae25b531\n", encoding="utf-8")
        config = "CONFIG_TINYUSB_ENABLED=y\nCONFIG_TINYUSB_CDC_ENABLED=y\nCONFIG_TINYUSB_CDC_MAX_PORTS=2\n"
        config += 'CONFIG_TINYUSB_DESC_CDC_STRING="Espressif CDC Device"\nCONFIG_UNRELATED=y\n'
        (self.folder / "sdkconfig").write_text(config, encoding="utf-8")
        archive = "afe9a1545350848486edd59b5a798c80c6fd462ffa1d2d71ec1f80a24f53848f"
        header = "219b9441ab312d181f361bb065ff4e64b531e7429fd1a47aa00e1d21cfba7bcf"
        with patch.object(self.build, "_sha", side_effect=[archive, header]):
            path, include, settings = self.build._tinyusb(self.folder)
        self.assertEqual(path.name, "libarduino_tinyusb.a")
        self.assertEqual(include.name, "arduino_tinyusb")
        self.assertIn("config TINYUSB_CDC_ENABLED\n    bool\n    default y", settings)
        self.assertIn("config TINYUSB_CDC_MAX_PORTS\n    int\n    default 2", settings)
        self.assertIn('string\n    default "Espressif CDC Device"', settings)
        self.assertNotIn("UNRELATED", settings)
        for hashes in (["0" * 64], [archive, "0" * 64]):
            with patch.object(self.build, "_sha", side_effect=hashes), self.assertRaisesRegex(ValueError, "TinyUSB"):
                self.build._tinyusb(self.folder)

    def test_psram_policy_requires_a_registered_heap_with_a_usable_block(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        start = main.index("#ifdef BOARD_HAS_PSRAM", main.index("void setup()"))
        block = main[start:main.index("#endif", start) + len("#endif")]
        source = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
struct Heap {
    uint32_t size, free, block;
    uint32_t getPsramSize() const { return size; }
    uint32_t getFreePsram() const { return free; }
    uint32_t getMaxAllocPsram() const { return block; }
} ESP;
struct Console {
    const char* last;
    void printf(const char* msg, unsigned long) { last = msg; }
    void println(const char* msg) { last = msg; }
} Serial;
bool detected;
bool psramFound() { return detected; }
int calls;
void heap_caps_malloc_extmem_enable(int limit) { assert(limit == 256); ++calls; }
void withoutRam() {
BOOT_POLICY
}
#define BOARD_HAS_PSRAM
void withRam() {
BOOT_POLICY
}
int main() {
    ESP = {4096, 3000, 2048};
    detected = true;
    withoutRam();
    assert(!calls && std::strstr(Serial.last, "disabled"));
    detected = false;
    withRam();
    assert(!calls && std::strstr(Serial.last, "unavailable"));
    detected = true;
    const Heap failures[] = {{0, 0, 0}, {4096, 0, 0}, {4096, 3000, 256}};
    for (auto heap : failures) {
        ESP = heap;
        withRam();
        assert(!calls && std::strstr(Serial.last, "unavailable"));
    }
    ESP = {4096, 3000, 2048};
    withRam();
    assert(calls == 1 && std::strstr(Serial.last, "enabled"));
}
""".replace("BOOT_POLICY", block)
        cpp, exe = self.folder / "boot.cpp", self.folder / "boot.exe"
        cpp.write_text(source, encoding="utf-8")
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(exe)], check=True, timeout=40)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
