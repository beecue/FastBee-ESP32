"""No vendor source, SDK installation or device required."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[2] / "scripts/idf/camera_bsp.py"
SPEC = importlib.util.spec_from_file_location("camera_bsp", SCRIPT)
bsp = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bsp)


def settings(values):
    return "".join(f"CONFIG_{key}={value}\n" for key, value in values.items())


class CameraBspTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="fastbee-camera-bsp-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        examples = self.root / "3.使用教程" / "ESP-IDF例程"

        def write(path, data="fixture"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(data, encoding="utf-8")

        for file in ("CMakeLists.txt", "example_init_video.c", "include/example_video_common.h"):
            write(examples / "components/example_video_common" / file)
        for mode, offset in (("STA", "0x020000"), ("AP", "0x010000")):
            project = examples / ("Image_transmission_function_" + mode)
            for file in ("CMakeLists.txt", "main/CMakeLists.txt", "main/app_main.c",
                         "main/camera_service.c", "main/network_service.c", "main/idf_component.yml"):
                write(project / file)
            write(project / "sdkconfig", settings({**bsp.RESOLVED, **bsp.SHARED, **bsp.VENDOR,
                                                   "UNRELATED": "omit-this-setting"}))
            lock = "dependencies:\n"
            for key, version in bsp.VERSIONS.items():
                package = key if key == "idf" else "espressif/" + key
                lock += f"  {package}:\n    version: {version}\n"
            write(project / "dependencies.lock", lock + "target: esp32p4\n")
            write(project / "partitions.csv", f"factory, app, factory, {offset}, 8000K,\n")
        self.ap = examples / "Image_transmission_function_AP"

    def test_only_reviewed_settings(self):
        report = bsp.audit(self.root)
        self.assertFalse(report["releaseApproved"])
        self.assertEqual(report["hardware"], "NOT_RUN")
        self.assertEqual(report["companionFirmware"], "UNKNOWN")
        defaults = bsp.probe_defaults(self.root)
        self.assertNotIn("omit-this-setting", defaults + json.dumps(report))
        self.assertIn("CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=50\n", defaults)
        self.assertNotIn("800X600_30FPS", defaults)
        self.assertNotIn("PARTITION", defaults)

    def test_ambiguous_board_blocks_generation(self):
        with (self.ap / "sdkconfig").open("a", encoding="utf-8") as file:
            file.write("CONFIG_ESP_HOSTED_SDIO_PIN_D1=23\n")
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            bsp.probe_defaults(self.root)

    def test_mismatched_release(self):
        lock = self.ap / "dependencies.lock"
        lock.write_text(lock.read_text().replace("6.1.0", "5.5.4"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "idf"):
            bsp.audit(self.root)

    def test_missing_source(self):
        (self.ap / "main/camera_service.c").unlink()
        with self.assertRaisesRegex(ValueError, "camera_service"):
            bsp.audit(self.root)

    def test_check_resolved_settings(self):
        config = settings(bsp.RESOLVED) + bsp.probe_defaults(self.root)
        restart = "CONFIG_ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE"
        bsp.validate_probe(config.replace(restart + "=n", "# " + restart + " is not set").splitlines())
        for original, replacement in ((restart + "=n", restart + "=y"), ("RESET_SLAVE=50", "RESET_SLAVE=54"),
                                      ("640X480_15FPS", "800X600_30FPS"), ("ESP32C5", "ESP32C6")):
            with self.subTest(original=original), self.assertRaises(ValueError):
                bsp.validate_probe(config.replace(original, replacement).splitlines())


if __name__ == "__main__":
    unittest.main()
