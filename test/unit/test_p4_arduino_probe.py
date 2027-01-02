"""Guard the isolated P4 Arduino candidate against generic board defaults."""
import importlib.util
from pathlib import Path
import sys
import unittest
from unittest.mock import patch


IDF = Path(__file__).resolve().parents[2] / "scripts/idf"
with patch.object(sys, "path", [str(IDF), *sys.path]):
    spec = importlib.util.spec_from_file_location("probe_p4_arduino", IDF / "probe_p4_arduino.py")
    probe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(probe)


class ArduinoP4ProbeTests(unittest.TestCase):
    def test_sdio_overrides_stock_variant(self):
        variant = probe.variant()
        for signal in ("CLK", "CMD", "D0", "D1", "D2", "D3", "RESET"):
            macro = "BOARD_SDIO_ESP_HOSTED_" + signal
            option = "GPIO_RESET_SLAVE" if signal == "RESET" else "PIN_" + signal
            self.assertIn(f"#undef {macro}\n#define {macro} CONFIG_ESP_HOSTED_SDIO_{option}", variant)
            self.assertLess(variant.index("esp32p4/pins_arduino.h"), variant.index("#undef " + macro))
            self.assertIn(macro, probe.SOURCE)

    def test_selective_framework(self):
        kconfig = "\n".join("config ARDUINO_SELECTIVE_" + key for key in
                            ("COMPILATION", "WiFi", "Network", "NetworkClientSecure", "FS", "SPI", "Wire", "BLE"))
        defaults = probe.arduino_settings(kconfig)
        self.assertIn("CONFIG_AUTOSTART_ARDUINO=n\n", defaults)
        self.assertIn("CONFIG_FREERTOS_HZ=1000\n", defaults)
        self.assertIn("CONFIG_ARDUINO_SELECTIVE_WiFi=y\n", defaults)
        self.assertIn("CONFIG_ARDUINO_SELECTIVE_BLE=n\n", defaults)
        self.assertNotIn("PARTITION_TABLE", defaults)
        with self.assertRaisesRegex(ValueError, "selection changed"):
            probe.arduino_settings(kconfig.replace("SELECTIVE_WiFi", "SELECTIVE_Other"))


if __name__ == "__main__":
    unittest.main()
