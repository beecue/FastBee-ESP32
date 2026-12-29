"""Exercise the SD status fields through the production streaming GET response."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_feature_network_fixed_json as serializers
from test_sensor_publication import definition

ROOT = serializers.ROOT


class SdStatusCatalogTests(serializers.SerializerFixtureBase):
    @classmethod
    def setUpClass(cls):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with patch.object(tempfile, "tempdir", str(ROOT / "tmp")):
            cls.prepare(("test_sd_status_catalog.cpp",), (
                "src/core/RuntimeFeatureManager.cpp", "include/core/RuntimeFeatureManager.h",
                "include/core/FeatureInstanceRegistry.h", "src/network/FeatureStatusCatalog.cpp",
                "include/network/FeatureStatusCatalog.h", "include/network/FeatureStatusResponse.h",
                "test/unit/test_sd_status_catalog.py"))
        source = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
        signatures = (
            "void RuntimeFeatureManager::registerFeature(",
            "const RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(",
            "bool RuntimeFeatureManager::shouldEnable(",
            "const char* RuntimeFeatureManager::admissionState(",
            "bool RuntimeFeatureManager::getFeatureStatusJson(",
            "void RuntimeFeatureManager::getStatusSummaryJson(",
            "void RuntimeFeatureManager::getStatusJson(")
        actual = [definition(source, "struct FeatureBundle {") + ";",
                  definition(source, "constexpr FeatureBundle kFeatureBundles[]") + ";"]
        actual.extend(definition(source, signature) for signature in signatures)
        (cls.temp / "sd_status_actual.inc").write_text("\n\n".join(actual), encoding="utf-8")
        (cls.temp / "utils").mkdir()
        (cls.temp / "utils/PsramJsonDocument.h").write_text(
            '#pragma once\n#include <ArduinoJson.h>\n'
            'namespace FastBee { inline JsonDocument makeJsonDocument(size_t) { return JsonDocument(); } }\n',
            encoding="utf-8")
        (cls.temp / "ESPAsyncWebServer.h").write_text(
            '#pragma once\n#include <cstddef>\n#include <cstdint>\n#include <string>\n'
            'struct AsyncAbstractResponse { virtual ~AsyncAbstractResponse() = default; '
            'virtual bool _sourceValid() const = 0; virtual size_t _fillBuffer(uint8_t*,size_t) = 0; '
            'int _code = 0; std::string _contentType; size_t _contentLength = 0; '
            'bool _sendContentLength = false; };\n', encoding="utf-8")

    def test_round_trip_and_capture_bounds(self):
        for background, audio in ((0, 0), (1, 0), (0, 1), (1, 1)):
            with self.subTest(background=background, audio=audio):
                flags = ["-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DUNIT_TEST=1",
                         f"-DFASTBEE_ENABLE_SD_BACKGROUND={background}",
                         f"-DFASTBEE_ENABLE_SD_AUDIO={audio}"]
                binary = self.compile("test_sd_status_catalog.cpp", f"sd-status-{background}-{audio}",
                                      flags, ("src/network/FeatureStatusCatalog.cpp",))
                self.check(binary, "roundtrip")


if __name__ == "__main__":
    unittest.main()
