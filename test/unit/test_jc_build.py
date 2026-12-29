"""JC1060 offline compilation contract. No SDK build or device access here."""
import importlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(ROOT / "scripts/idf"), *sys.path]):
    probe = importlib.import_module("probe_jc1060")
INI = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")


class JcBuildTests(unittest.TestCase):
    def test_board_and_revision_isolation(self):
        self.assertEqual(probe.ENVIRONMENT, "esp32p4-F16R32")
        self.assertEqual(probe.PROFILE, "jc1060p470c-i-w-y-v3")
        for revision in (0, 103, 300, 400):
            with self.assertRaises(ValueError):
                probe.settings(revision)
        for revision in (301, 399):
            values = {**probe.BOARD, **probe.settings(revision)}
            self.assertEqual(values["ESPTOOLPY_FLASHSIZE_16MB"], "y")
            self.assertEqual(values["ESP32P4_REV_MIN_301"], "y")
            self.assertEqual(values["ESP_CONSOLE_USB_SERIAL_JTAG"], "y")
            self.assertEqual(values["ESP_HOSTED_SDIO_GPIO_RESET_SLAVE"], "54")
            self.assertEqual(values["ESP_HOSTED_CP_TARGET_ESP32C6"], "y")
            self.assertEqual(values["ESP_WIFI_SOFTAP_SUPPORT"], "y")
            self.assertEqual(values["ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE"], "n")
            self.assertEqual(values["ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE"], "n")
            self.assertFalse(any("C5" in k or "PARTITION_TABLE" in k or "CAMERA_" in k for k in values))
        self.assertEqual(probe.host.ARDUINO["ARDUINO_VARIANT"], '"fastbee_p4c5"')
        self.assertEqual(probe.camera_bsp.SHARED["ESP_HOSTED_SDIO_GPIO_RESET_SLAVE"], "50")

    def test_resolved_kconfig_mismatch_is_fatal(self):
        expected = {**probe.BOARD, **probe.settings(301), **probe.RESOLVED, **probe.app.ELF_TLS}
        lines = [f"CONFIG_{k}={v}" if v != "n" else f"# CONFIG_{k} is not set" for k, v in expected.items()]
        probe.check_settings(lines, 301)
        for key, bad in (("ESP_CONSOLE_USB_SERIAL_JTAG", "n"),
                         ("ESP_HOSTED_IDF_SLAVE_TARGET", '"esp32c5"'), ("ESP_HOSTED_SDIO_PIN_D3", "13"),
                         ("ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE", "50"), ("ESP_HOSTED_SDIO_SLOT", "0"),
                         ("SPIRAM_MODE_HEX", "n"), ("ESP_WIFI_SOFTAP_SUPPORT", "n"),
                         ("ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE", "y"),
                         ("ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE", "y")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                probe.check_settings([f"CONFIG_{k}={v}" for k, v in {**expected, key: bad}.items()], 301)
        for extra in ("CONFIG_SLAVE_IDF_TARGET_ESP32C5=y", "CONFIG_PARTITION_TABLE_CUSTOM=y",
                      "CONFIG_ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP=y", lines[0]):
            with self.assertRaises(ValueError):
                probe.check_settings([*lines, extra], 301)

    def test_app_flags_and_competing_profiles(self):
        for display in (False, True):
            for audio in (False, True):
                flags = probe.options(INI, display, audio)
                keys = [flag[2:].split("=")[0] for flag in flags]
                self.assertEqual(len(keys), len(set(keys)))
                self.assertIn("-DFASTBEE_BOARD_JC1060P470C=1", flags)
                self.assertIn(f"-DFASTBEE_JC_P4_DISPLAY={int(display)}", flags)
                self.assertNotIn("-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1", flags)
                self.assertIn(f"-DFASTBEE_ENABLE_AUDIO={int(audio)}", flags)
                for feature in ("SCREEN_UI", "SCREEN_PANEL"):
                    self.assertIn(f"-DFASTBEE_ENABLE_{feature}={int(display)}", flags)
                for feature in ("MQTT", "MODBUS", "WEB_SERVER", "AP_MODE", "PERIPH_EXEC"):
                    self.assertIn(f"-DFASTBEE_ENABLE_{feature}=1", flags)
                for feature in ("VOICE_CHAT", "CAMERA", "CAMERA_PERSON", "OTA", "OTA_FS", "ETHERNET"):
                    self.assertIn(f"-DFASTBEE_ENABLE_{feature}=0", flags)
        for feature in ("CAMERA", "CAMERA_PERSON", "VOICE_CHAT", "AUDIO"):
            with self.assertRaises(ValueError):
                probe.options(INI.replace(f"-DFASTBEE_ENABLE_{feature}=0", f"-DFASTBEE_ENABLE_{feature}=1"),
                              True, True)
        for flag in ("BOARD_HIWONDER_P4C5_CAM=1", "PROBE_WAVESHARE_KIT=32511", "CAMERA_PROFILE_VERIFIED=1"):
            with self.assertRaisesRegex(ValueError, "board selection"):
                probe.options(INI.replace("-DNDEBUG", f"-DNDEBUG -DFASTBEE_{flag}"), False, False)
        self.assertIn("-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1", probe.app.options(INI))

    def test_link_requires_real_drivers_and_excludes_capture_and_slave_update(self):
        base = "esp_hosted_get_coprocessor_fwversion"
        panel = ["createJcDisplayBackend", "esp_lcd_new_dsi_bus", "Gt911TouchBackend"]
        all_symbols = [base, *panel, "AudioEs8311"]
        probe.check_symbols(base, False, False)
        probe.check_symbols("\n".join(all_symbols), True, True)
        for missing in all_symbols:
            with self.assertRaisesRegex(ValueError, missing):
                probe.check_symbols("\n".join(s for s in all_symbols if s != missing), True, True)
        for forbidden in ("esp_video_init", "esp_h264_enc_hw_new", "hostedBeginUpdate", "hostedWriteUpdate",
                          "hostedActivateUpdate", "AudioEs8311", *panel):
            with self.assertRaisesRegex(ValueError, forbidden):
                probe.check_symbols(base + "\n" + forbidden, False, False)

    def test_receipt_is_offline_only_and_rejects_drift(self):
        argv = ["probe_jc1060.py", "--revision", "301", "--display", "--libraries", str(ROOT / ".pio")]
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-") as temp:
            root = Path(temp)
            (root / "platformio.ini").write_text(INI, encoding="utf-8")
            with patch.object(sys, "argv", argv), patch.object(probe.entry, "ROOT", root), \
                    patch.object(probe.entry, "require_lock") as lock, patch.object(probe.entry, "check_python"), \
                    patch.object(probe.entry, "find_tools"), patch.object(probe, "link", return_value={}), \
                    patch.object(probe, "inputs", side_effect=[{"a": 1}, {"a": 1}, {"a": 1}, {"a": 2}]), \
                    patch("builtins.print"):
                argv[-1] = str(root / "libraries")
                probe.main()
                self.assertEqual(lock.call_count, 2)
                with self.assertRaisesRegex(ValueError, "source mismatch"):
                    probe.main()
            receipts = list(root.rglob("receipt.json"))
            self.assertEqual(len(receipts), 1)
            receipt = json.loads(receipts[0].read_text(encoding="utf-8"))
            for field in ("releaseApproved", "written", "verified", "camera", "voiceChat", "sdioVerified"):
                self.assertIs(receipt[field], False)
            self.assertTrue(receipt["temporaryElfOnly"])
            self.assertEqual(receipt["hardware"], "NOT_RUN")
            self.assertEqual(receipt["profileStatus"], "UNVERIFIED")
            self.assertFalse(list(root.rglob("*.bin")))


if __name__ == "__main__":
    unittest.main()
