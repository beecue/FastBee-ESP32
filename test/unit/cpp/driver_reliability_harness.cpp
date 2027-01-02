#include "core/DriverRegistry.h"
#include "core/I2CBusManager.h"
#include <cassert>
#include <cstring>
#include <memory>
#include <string>

using namespace FastBee;

static std::unique_ptr<ISensorDriver> create(const char* name) {
    std::unique_ptr<ISensorDriver> sensor(DriverRegistry::getInstance().createDriver(name));
    assert(sensor && std::strcmp(sensor->getName(), name) == 0);
    return sensor;
}

static void frame(const char* name) {
    // Synthetic midpoints from the respective data-sheet transfer functions.
    if (!std::strcmp(name, "BH1750")) Wire.input = {0, 120}; // 100 lx
    else if (!std::strcmp(name, "AHT20")) Wire.input = {8, 128, 0, 8, 0, 0, 0x51};
    else Wire.input = {0x66, 0x66, 0x93, 0x80, 0, 0xa2}; // SHT3x: 25 C, 50 %RH
    Wire.returnedCount = Wire.input.size();
}

static void invalid(const SensorReading& reading) {
    assert(!reading.success && !reading.channelCount && !reading.timestamp);
    assert(std::isnan(reading.temperature()) && std::isnan(reading.humidity()));
}

static void lifecycle(const char* name) {
    auto& manager = I2CBusManager::instance();
    auto device = create(name);
    auto replacement = create(name);
    SensorReading reading;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        Wire.txStatus = 2;
        const auto before = Wire.transmissions;
        assert(!device->init(21));
        assert(!std::strcmp(device->getLastError(), "SENSOR_I2C_WRITE_FAILED"));
        assert(!manager.clientCount() && Wire.ends == Wire.begins);
        assert(!device->read(reading));
        invalid(reading);
        assert(Wire.transmissions == before + 1);
        Wire.txStatus = 0;
        assert(replacement->init(21)); // Same address, original object still alive.
        frame(name);
        assert(replacement->read(reading) && reading.success);
        const float expected = !std::strcmp(name, "AHT20") ? 50 :
            !std::strcmp(name, "BH1750") ? 100 : 25;
        assert(std::fabs(reading.values[0] - expected) < 0.01f);
        Wire.txStatus = 5;
        assert(!replacement->read(reading));
        invalid(reading);
        Wire.txStatus = 0;
        assert(replacement->read(reading) && !*replacement->getLastError());
        replacement->deinit();
        replacement->deinit();
    }
}

static void crc() {
    auto device = create("AHT20");
    assert(device->init(21));
    SensorReading reading;
    frame("AHT20");
    sensorTestNow = UINT32_MAX - 50;
    assert(device->read(reading) && reading.timestamp == 29);
    assert(Wire.written == std::vector<uint8_t>({0xac, 0x33, 0}));
    assert(Wire.requestedLength == 7 && Wire.address == 0x38);
    for (unsigned bit = 0; bit < 56; ++bit) {
        Wire.input[bit / 8] ^= 1 << (bit % 8);
        assert(!device->read(reading));
        invalid(reading);
        assert(!std::strcmp(device->getLastError(), "AHT20_CRC_FAILED"));
        Wire.input[bit / 8] ^= 1 << (bit % 8);
    }
    for (size_t length = 0; length < 7; ++length) {
        Wire.returnedCount = length;
        assert(!device->read(reading));
        invalid(reading);
        assert(!std::strcmp(device->getLastError(), "SENSOR_I2C_SHORT_READ"));
    }
    frame("AHT20");
    assert(device->read(reading) && reading.humidity() == 50 && !*device->getLastError());
}

static void coexist(bool conflict) {
    auto& manager = I2CBusManager::instance();
    auto peer = create("SHT31");
    auto other = create(conflict ? "SHT30" : "AHT20");
    assert(peer->init(21));
    const auto before = Wire.transmissions;
    Wire.txStatus = 2;
    assert(!other->init(21));
    assert(!std::strcmp(other->getLastError(),
        conflict ? "I2C_ADDRESS_CONFLICT" : "SENSOR_I2C_WRITE_FAILED"));
    assert(Wire.transmissions == before + (conflict ? 0 : 1));
    assert(manager.clientCount() == 1 && !Wire.ends);
    Wire.txStatus = 0;
    assert(other->init(21, conflict ? "{\"addr\":69}" : "{}"));
    assert(manager.clientCount() == 2);
    other.reset();
    frame("SHT31");
    SensorReading reading;
    assert(peer->read(reading) && reading.success && Wire.address == 0x44);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string mode(argv[1]);
    if (mode == "crc") crc();
    else if (mode == "conflict" || mode == "isolation") coexist(mode == "conflict");
    else lifecycle(argv[1]);
    assert(!I2CBusManager::instance().clientCount() && Wire.begins == Wire.ends);
}
