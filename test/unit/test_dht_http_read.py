"""Compile the real ONE_WIRE HTTP response path with a known DHT sample."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DhtHttpReadTests(unittest.TestCase):
    def test_executor_does_not_skip_bounded_dht_on_web_busy(self):
        source = (ROOT / 'src/core/PeriphExecExecutor.cpp').read_text(encoding='utf8')
        start = source.index('    } else if (strcmp(category, "dht11") == 0 || strcmp(category, "dht22") == 0) {')
        end = source.index('    } else if (strcmp(category, "ds18b20") == 0) {', start)
        branch = source[start:end]
        self.assertNotIn('isWebBusy()', branch)
        self.assertIn('SensorDriver::getInstance().readDHT', branch)

    def test_one_wire_returns_temperature_and_humidity(self):
        source_path = ROOT / 'src/network/handlers/PeripheralReadRoutes.cpp'
        before = hashlib.sha256(source_path.read_bytes()).hexdigest()
        source = source_path.read_text(encoding='utf8')
        start = source.index('    } else if (config.type == PeripheralType::ONE_WIRE) {')
        end = source.index('    HandlerUtils::sendJsonStream(request, doc);', start)
        response_path = source[start:end]
        program = r'''
#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <cstring>
#include <iostream>
#include "core/PeripheralTypes.h"
#include "network/FixedJsonField.h"
enum class SensorDriverType { DHT11 = 0, DHT22 = 1, DS18B20 = 2 };
namespace FastBee { struct SensorSampleMetadata { uint64_t sampledAtMs = 0, capturedAtMs = 0; uint32_t maxAgeMs = 0; }; }
struct PeripheralConfig {
    PeripheralType type = PeripheralType::ONE_WIRE;
    uint8_t pins[2] = {10, 255};
    struct { struct { char driver[16] = {}; unsigned char sensorType = 0; } sensor; struct { uint8_t channel = 0; } dac; } params;
    uint8_t getPrimaryPin() const { return pins[0]; }
};
struct AsyncWebServerRequest { String message; };
struct PeripheralManager {
    static PeripheralManager& getInstance() { static PeripheralManager manager; return manager; }
    bool readRadarState(const String&, bool&) { return false; }
    bool readRfLevel(const String&, bool&) { return false; }
    bool readData(const String&, uint8_t*, size_t& len) { len = 0; return false; }
};
struct SensorDriver {
    static SensorDriver& getInstance() { static SensorDriver driver; return driver; }
    float readDHT(uint8_t pin, SensorDriverType type, const String& field,
                  FastBee::SensorSampleMetadata* sample = nullptr) {
        if (pin != 10 || type != SensorDriverType::DHT11) return NAN;
        if (sample) {
            sample->sampledAtMs = 1234;
            sample->capturedAtMs = 1235;
            sample->maxAgeMs = 2000;
        }
        if (field == "temperature") return 23.5f;
        if (field == "humidity") return 61.0f;
        return NAN;
    }
};
namespace HandlerUtils {
void sendJsonStream(AsyncWebServerRequest* request, JsonDocument& doc) { serializeJson(doc, request->message); }
}
int main() {
    AsyncWebServerRequest request;
    auto& pm = PeripheralManager::getInstance();
    const String id = "dht11_1";
    PeripheralConfig config;
    config.type = PeripheralType::ONE_WIRE;
    config.pins[0] = 10;
    config.params.sensor.sensorType = 0;
    JsonDocument doc;
    doc["success"] = true;
    JsonObject data = doc["data"].to<JsonObject>();
    FastBee::setFixedJsonField(data, "id", "dht11_1");
    FastBee::setFixedJsonField(data, "type", static_cast<int>(config.type));
    FastBee::setFixedJsonField(data, "typeName", "OneWire");
    if (false) {
// @response_path@
    HandlerUtils::sendJsonStream(&request, doc);
    JsonDocument response;
    auto error = deserializeJson(response, request.message);
    assert(!error);
    const float value = response["data"]["value"] | -1000.0f;
    const float humidity = response["data"]["humidity"] | -1000.0f;
    assert(response["data"]["valueValid"].as<bool>());
    assert(response["data"]["sampledAtMs"].as<uint64_t>() == 1234);
    assert(response["data"]["maxAgeMs"].as<uint32_t>() == 2000);
    if (value != 23.5f || humidity != 61.0f) {
        std::cerr << request.message.c_str() << std::endl;
        return 2;
    }
    std::cout << "DHT HTTP returns real temperature and humidity\n";
}
'''.replace('// @response_path@', response_path)
        compiler = shutil.which('g++') or shutil.which('clang++')
        self.assertIsNotNone(compiler, 'C++17 compiler required')
        json_header = next((ROOT/'.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'), None)
        self.assertIsNotNone(json_header, 'ArduinoJson headers required')
        with tempfile.TemporaryDirectory(prefix='fastbee-dht-http-read-') as directory:
            temp = Path(directory)
            cpp = temp / 'read.cpp'; cpp.write_text(program, encoding='utf8')
            binary = temp / ('read.exe' if os.name == 'nt' else 'read')
            built = subprocess.run([compiler, '-std=c++17', '-O2', '-pthread', '-Wall', '-Wextra', '-Werror',
                '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                '-I'+str(ROOT/'test/mocks'), '-I'+str(ROOT/'include'),
                '-I'+str(json_header.parent), str(cpp), str(ROOT/'src/network/FixedJsonField.cpp'), '-o', str(binary)],
                capture_output=True, text=True, timeout=90)
            self.assertEqual(built.returncode, 0, ' '.join(built.args) + '\n' + built.stdout + built.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
            print(result.stdout.strip())
        self.assertEqual(before, hashlib.sha256(source_path.read_bytes()).hexdigest())


if __name__ == '__main__': unittest.main()
