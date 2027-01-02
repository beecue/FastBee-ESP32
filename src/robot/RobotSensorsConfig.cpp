#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200

#include "RobotSensorsConfig.h"
#include "robot/SenseServices.h"
#include "core/PeripheralManager.h"
#include "core/MemoryBudget.h"
#include "core/AsyncExecTypes.h"
#include "core/UartPortPolicy.h"
#include "core/UartReceiveFault.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include "core/SensorConfigSupport.h"
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "core/I2CBusManager.h"
#endif
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#if !FASTBEE_USE_PSRAM && defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif
#include <atomic>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <new>

namespace FastBee::Robot {
namespace {
using Sensors::Selection;
constexpr char Path[] = "/config/robot-sensors.json";
constexpr size_t MaxBytes = 2048;
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
std::atomic<RobotSensorVerifier> verifyBoard{nullptr};
#endif

bool knownKeys(JsonObjectConst obj, std::initializer_list<const char*> names) {
    if (obj.isNull()) return false;
    for (JsonPairConst field : obj) {
        bool found = false;
        for (const char* name : names) {
            if (field.key() == JsonString(name)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

bool identifier(JsonString id, char (&out)[32]) {
    if (!id || !id.size() || id.size() >= sizeof(out)) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const char c = id.c_str()[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    std::memcpy(out, id.c_str(), id.size());
    out[id.size()] = 0;
    return true;
}

bool identifier(JsonVariantConst v, char (&out)[32]) {
    return identifier(v.as<JsonString>(), out);
}

#if FASTBEE_ENABLE_ROBOT_BATTERY
constexpr std::initializer_list<const char*> BatteryKeys = {"source", "peripheralId", "maxAgeMs",
    "divider", "gain", "offsetV", "alpha", "minV", "tripV", "recoverV", "maxV"};

bool validBattery(SenseBatteryConfig& b) {
    b.epoch = SensorConfigEpoch::current();
    SenseBattery check;
    return check.begin(b);
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P
bool number(JsonVariantConst value, float& target) {
    if (!value.is<float>()) return false;
    target = value.as<float>();
    return std::isfinite(target);
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
bool parseBattery(JsonObjectConst obj, SenseBatteryConfig& b) {
    if (!knownKeys(obj, BatteryKeys) ||
        !identifier(obj["peripheralId"], b.peripheralId) || !obj["maxAgeMs"].is<uint32_t>()) return false;
    const auto source = obj["source"].as<JsonString>();
    if (source == JsonString("adc")) b.source = BatterySource::Adc;
    else if (source == JsonString("ina226")) b.source = BatterySource::Ina226;
    else return false;
    b.maxAgeMs = obj["maxAgeMs"].as<uint32_t>();
    if (!number(obj["divider"], b.divider) || !number(obj["gain"], b.gain) ||
        !number(obj["offsetV"], b.offsetV) || !number(obj["alpha"], b.alpha) ||
        !number(obj["minV"], b.minV) || !number(obj["tripV"], b.tripV) ||
        !number(obj["recoverV"], b.recoverV) || !number(obj["maxV"], b.maxV)) return false;
    // The R4 battery algorithm validates all calibration, range and hysteresis
    // constraints without touching the ADC or instantiating an I2C driver.
    return validBattery(b);
}
#endif

#if FASTBEE_ENABLE_IMU_ICM42670P
constexpr std::initializer_list<const char*> ImuKeys =
    {"model", "busId", "int1Id", "address", "accelG", "gyroDps", "maxAgeMs", "bias"};
constexpr std::initializer_list<const char*> BiasKeys = {"ax", "ay", "az", "gx", "gy", "gz"};

float& component(ImuBias& bias, size_t index) {
    return index < 3 ? bias.accelMps2[index] : bias.gyroRadps[index - 3];
}

bool validImu(const Sensors::ImuSelection& i) {
    return i.bias.validFor(i.accelG, i.gyroDps) &&
           (i.address == 0x68 || i.address == 0x69) && i.maxAgeMs > 20 && i.maxAgeMs <= 1000 &&
           (i.accelG == 2 || i.accelG == 4 || i.accelG == 8 || i.accelG == 16) &&
           (i.gyroDps == 250 || i.gyroDps == 500 || i.gyroDps == 1000 || i.gyroDps == 2000);
}

bool parseImu(JsonObjectConst obj, Sensors::ImuSelection& i) {
    if (!knownKeys(obj, ImuKeys) ||
        !(obj["model"].as<JsonString>() == JsonString("ICM42670P")) ||
        !identifier(obj["busId"], i.busId) ||
        (!obj["int1Id"].isUnbound() && !identifier(obj["int1Id"], i.int1Id)) ||
        !obj["address"].is<uint8_t>() || !obj["accelG"].is<uint8_t>() ||
        !obj["gyroDps"].is<uint16_t>() || !obj["maxAgeMs"].is<uint32_t>()) return false;
    i.address = obj["address"].as<uint8_t>();
    i.accelG = obj["accelG"].as<uint8_t>();
    i.gyroDps = obj["gyroDps"].as<uint16_t>();
    i.maxAgeMs = obj["maxAgeMs"].as<uint32_t>();
    if (!obj["bias"].isUnbound()) {
        const auto bias = obj["bias"].as<JsonObjectConst>();
        if (!knownKeys(bias, BiasKeys)) return false;
        size_t index = 0;
        for (const auto* key : BiasKeys)
            if (!number(bias[key], component(i.bias, index++))) return false;
        i.bias.calibrated = true;
    }
    return validImu(i);
}
#endif

#if FASTBEE_ENABLE_LIDAR_MS200
constexpr std::initializer_list<const char*> LidarKeys =
    {"model", "uartId", "maxAgeMs", "sectors", "fullScan", "sectorIndex", "tripMm"};

bool validLidar(const Selection& s, bool hasSector, bool hasTrip) {
    if (hasSector != hasTrip || (hasSector && (s.sectorIndex >= s.lidar.sectors ||
                                                s.tripMm < 30 || s.tripMm > 12000))) return false;
    const auto& l = s.lidar;
    return l.maxAgeMs > 66 && l.maxAgeMs <= 2000 && l.sectors && l.sectors <= LidarSample::MaxSectors &&
           (!l.fullScan || FASTBEE_ENABLE_LIDAR_FULL_SCAN);
}

bool parseLidar(JsonObjectConst obj, Selection& s) {
    if (!knownKeys(obj, LidarKeys) ||
        !(obj["model"].as<JsonString>() == JsonString("MS200")) ||
        !identifier(obj["uartId"], s.uartId) || !obj["maxAgeMs"].is<uint32_t>() ||
        !obj["sectors"].is<uint8_t>() || !obj["fullScan"].is<bool>()) return false;
    auto& l = s.lidar;
    l.maxAgeMs = obj["maxAgeMs"].as<uint32_t>();
    l.sectors = obj["sectors"].as<uint8_t>();
    l.fullScan = obj["fullScan"].as<bool>();
    const bool sector = !obj["sectorIndex"].isUnbound(), trip = !obj["tripMm"].isUnbound();
    if (sector) {
        if (!obj["sectorIndex"].is<uint8_t>() || !obj["tripMm"].is<uint16_t>()) return false;
        s.sectorIndex = obj["sectorIndex"].as<uint8_t>();
        s.tripMm = obj["tripMm"].as<uint16_t>();
    }
    return validLidar(s, sector, trip);
}
#endif

const char* parse(JsonObjectConst obj, Selection& s, bool stored) {
    if (!knownKeys(obj, {"revision", "dryRun", "battery", "imu", "lidar"}) ||
        !obj["revision"].is<uint32_t>() || measureJson(obj) > MaxBytes ||
        (!obj["dryRun"].isUnbound() && (stored || !obj["dryRun"].is<bool>()))) return "SENSORS_INVALID";
    s.revision = obj["revision"].as<uint32_t>();
    if (stored && !s.revision) return "SENSORS_INVALID";
    if (!obj["battery"].isUnbound()) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!parseBattery(obj["battery"].as<JsonObjectConst>(), s.battery)) return "BATTERY_INVALID";
#else
        return "BATTERY_NOT_COMPILED";
#endif
    }
    if (!obj["imu"].isUnbound()) {
#if FASTBEE_ENABLE_IMU_ICM42670P
        if (!parseImu(obj["imu"].as<JsonObjectConst>(), s.imu)) return "IMU_INVALID";
#else
        return "IMU_NOT_COMPILED";
#endif
    }
    if (!obj["lidar"].isUnbound()) {
#if FASTBEE_ENABLE_LIDAR_MS200
        if (!parseLidar(obj["lidar"].as<JsonObjectConst>(), s)) return "LIDAR_INVALID";
#else
        return "LIDAR_NOT_COMPILED";
#endif
    }
    return nullptr;
}

bool same(const Selection& a, const Selection& b) {
    if (a.revision != b.revision) return false;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    const auto& x = a.battery;
    const auto& y = b.battery;
    if (x.source != y.source || std::strcmp(x.peripheralId, y.peripheralId) ||
        x.maxAgeMs != y.maxAgeMs || x.divider != y.divider || x.gain != y.gain ||
        x.offsetV != y.offsetV || x.alpha != y.alpha || x.minV != y.minV || x.maxV != y.maxV ||
        x.tripV != y.tripV || x.recoverV != y.recoverV) return false;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    if (std::strcmp(a.imu.busId, b.imu.busId) || std::strcmp(a.imu.int1Id, b.imu.int1Id) ||
        a.imu.address != b.imu.address || a.imu.accelG != b.imu.accelG ||
        a.imu.gyroDps != b.imu.gyroDps || a.imu.maxAgeMs != b.imu.maxAgeMs ||
        a.imu.bias.calibrated != b.imu.bias.calibrated) return false;
    for (unsigned i = 0; i < 3; ++i)
        if (a.imu.bias.accelMps2[i] != b.imu.bias.accelMps2[i] ||
            a.imu.bias.gyroRadps[i] != b.imu.bias.gyroRadps[i]) return false;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    if (std::strcmp(a.uartId, b.uartId) || a.lidar.sectors != b.lidar.sectors ||
        a.lidar.fullScan != b.lidar.fullScan || a.lidar.maxAgeMs != b.lidar.maxAgeMs ||
        a.sectorIndex != b.sectorIndex || a.tripMm != b.tripMm) return false;
#endif
    return true;
}

// Hold the configuration transaction across compare, atomic replacement and
// readback. Do not turn corruption or a firmware downgrade into an empty file.
const char* readSelection(const String& path, JsonDocument& doc, Selection& s) {
    if (path.length() != sizeof(Path) - 1) return "NO_MEMORY";
    using Result = ConfigStorage::JsonLoad;
    const auto result = ConfigStorage::getInstance().loadJSONConfigChecked(path, doc, false, MaxBytes);
    if (result == Result::Missing) return nullptr;
    if (result == Result::Invalid) return "SENSORS_INVALID";
    if (result != Result::Ok || doc.overflowed()) return "STORAGE_UNAVAILABLE";
    return parse(doc.as<JsonObjectConst>(), s, true);
}

// The caller holds the PM lock across preflight. No borrowed reference may
// escape it. In particular avoid two full PeripheralConfig copies for INT1.
const PeripheralConfig* ready(const char* id, uint32_t epoch, uint8_t* port = nullptr) {
    auto& pm = PeripheralManager::getInstance();
    const String key(id);
    if (!key.length() || key != id || !SensorConfigEpoch::matches(epoch)) return nullptr;
    const auto* config = pm.getPeripheral(key);
    if (!config || config->id != id || !config->enabled) return nullptr;
    const auto* state = pm.getRuntimeState(key);
    if (!state || state->memorySuspended || state->memoryCleanupPending ||
        (state->status != PeripheralStatus::PERIPHERAL_INITIALIZED &&
         state->status != PeripheralStatus::PERIPHERAL_RUNNING)) return nullptr;
#if FASTBEE_ENABLE_IMU_ICM42670P
    if (config->type == PeripheralType::GPIO_INTERRUPT_RISING && !state->state.gpio.interruptAttached) return nullptr;
#endif
    if (port) {
        if (config->type != PeripheralType::UART || !state->state.comm.isConnected) return nullptr;
        *port = state->state.comm.port;
    }
    return config;
}

#if FASTBEE_ENABLE_IMU_ICM42670P
const char* checkAddress(const PeripheralConfig& c, uint8_t address) {
    // A lazily initialized sensor can own this address in the PM graph
    // before it appears in the runtime bus lease snapshot.
    if (senseImuAddressReserved(address)) return "IMU_ADDRESS_BUSY";
    // Keep the 16-lease snapshot off the worker stack. It is released
    // before either live sensor is allocated, including on failed admission.
    std::unique_ptr<I2CResourceSnapshot> snapshot(new (std::nothrow) I2CResourceSnapshot);
    if (!snapshot) return "NO_MEMORY";
    auto& bus = *snapshot;
    I2CBusManager::instance().snapshotResources(bus);
    if (bus.status != ResourceObservation::Observed || !bus.initialized ||
        bus.sda != c.pins[0] || bus.scl != c.pins[1] || bus.frequency != c.params.i2c.frequency)
        return "IMU_ADDRESS_BUSY";
    for (size_t j = 0; j < bus.count; ++j) {
        const auto& lease = bus.leases[j];
        if (lease.address != address) continue;
        // Permit editing a running selection. The live owner must still
        // release its lease before a replacement can claim this address.
        return !lease.retiring && lease.consumer.role == ResourceConsumerRole::Sensor &&
               !std::strcmp(lease.consumer.id, "ICM42670P") ? nullptr : "IMU_ADDRESS_BUSY";
    }
    return bus.count < I2CResourceSnapshot::CAPACITY ? nullptr : "IMU_ADDRESS_BUSY";
}
#endif

}  // namespace

#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
bool installRobotSensorVerifier(RobotSensorVerifier verifier) {
    RobotSensorVerifier expected = nullptr;
    return verifier && verifyBoard.compare_exchange_strong(expected, verifier);
}
#endif

bool Sensors::Selection::empty() const {
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (battery.peripheralId[0]) return false;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    if (imu.busId[0]) return false;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    if (uartId[0]) return false;
#endif
    return true;
}

bool Sensors::sameSelection(const Selection& a, const Selection& b) {
    return same(a, b);
}

const char* Sensors::preflight(Selection& s) {
    if (s.empty()) return nullptr;
    auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard guard(pm.getMutex(), 0);
    if (!guard.isLocked()) return "PERIPHERAL_BUSY";
    s.epoch = SensorConfigEpoch::current();
#if FASTBEE_ENABLE_ROBOT_BATTERY
    auto& b = s.battery;
    if (b.peripheralId[0]) {
        b.epoch = s.epoch;
        const auto* source = ready(b.peripheralId, s.epoch);
        if (!source) return "BATTERY_UNAVAILABLE";
        const auto& c = *source;
        if (b.source == BatterySource::Adc) {
            const auto& adc = c.params.adc;
            if ((c.type != PeripheralType::ADC && c.type != PeripheralType::GPIO_ANALOG_INPUT) ||
                c.pinCount != 1 || adc.resolution < 9 || adc.resolution > 12 ||
                !adc.conversionEnabled || !adc.calibratedVoltage ||
                adc.signalMode != static_cast<uint8_t>(AnalogSignalMode::VOLTAGE_0_10V) ||
                adc.voltageRatio != b.divider) return "BATTERY_ADC_MISMATCH";
        } else {
#if FASTBEE_ENABLE_I2C_SENSORS
            String error;
            uint8_t sda = 255, scl = 255;
            uint32_t frequency = 0;
            if (c.type != PeripheralType::SENSOR_GENERIC ||
                std::strncmp(c.params.sensor.driver, "INA226", sizeof(c.params.sensor.driver)) ||
                !validateSensorConfig(c, error) || !resolveSenseInaBus(c, sda, scl, frequency, error))
                return "BATTERY_INA226_MISMATCH";
#else
            return "INA226_NOT_COMPILED";
#endif
        }
    }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    const auto verify = verifyBoard.load();
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    auto& i = s.imu;
    if (i.busId[0]) {
#if FASTBEE_USE_PSRAM || !FASTBEE_ENABLE_ROBOT_BATTERY || !FASTBEE_ENABLE_I2C_SENSORS
        i.epoch = s.epoch;
#endif
        const auto* bus = ready(i.busId, s.epoch);
        if (!bus || bus->type != PeripheralType::I2C || bus->pinCount != 2 ||
            !bus->params.i2c.isMaster || bus->params.i2c.address) return "IMU_BUS_UNAVAILABLE";
        const auto* irq = i.int1Id[0] ? ready(i.int1Id, s.epoch) : nullptr;
        if (i.int1Id[0] && (!irq || irq->type != PeripheralType::GPIO_INTERRUPT_RISING || irq->pinCount != 1 ||
            irq->params.gpio.ioSource || irq->params.gpio.invertLogic)) return "IMU_INTERRUPT_UNAVAILABLE";
        if (!verify || !verify("ICM42670P", *bus, i.address, irq))
            return "IMU_MODEL_UNVERIFIED";
        if (!SensorConfigEpoch::matches(s.epoch)) return "PERIPHERAL_CHANGED";
        if (const char* error = checkAddress(*bus, i.address)) return error;
    }
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    if (s.uartId[0]) {
        s.lidar.epoch = s.epoch;
        if (isProtocolUartId(s.uartId)) return "LIDAR_UART_UNAVAILABLE";
        const auto* uart = ready(s.uartId, s.epoch, &s.port);
        if (!uart || uart->pinCount != 2 || uart->pins[0] == uart->pins[1]) return "LIDAR_UART_UNAVAILABLE";
        const auto& c = *uart;
        s.receiveGeneration = pm.getUartReceiveGeneration(c.id);
        if (!UartReceiveFault::healthy(s.port, s.receiveGeneration)) return "LIDAR_UART_UNAVAILABLE";
        const auto& u = c.params.uart;
        if (u.baudRate != 230400 || u.dataBits != 8 || u.parity || u.stopBits != 1)
            return "LIDAR_UART_MISMATCH";
#if FASTBEE_ENABLE_UART_FRAMES
        if (u.frame.mode) return "LIDAR_UART_BUSY";
#endif
        if (!verify || !verify("MS200", c, 0, nullptr)) return "LIDAR_MODEL_UNVERIFIED";
        if (!SensorConfigEpoch::matches(s.epoch)) return "PERIPHERAL_CHANGED";
        if (senseUartUse(c.id) != SenseUartUse::Available) return "LIDAR_UART_BUSY";
    }
#endif
    return SensorConfigEpoch::matches(s.epoch) ? nullptr : "PERIPHERAL_CHANGED";
}

namespace {
#if !FASTBEE_USE_PSRAM
// Only the fixed sensor schema (including one six-field bias) is admitted. No DOM, key
// allocations, recursive descent into user-defined trees or whole-file copy.
// Both readers use the same field names, identifiers and range checks.
class RecoveryReader {
    using Result = ConfigStorage::JsonLoad;
    using Keys = std::initializer_list<const char*>;
    Selection& selection_;
    uint32_t& peak_;
    const uint32_t limit_;
    const uint32_t before_ = MemoryBudget::dram8Free();
#if defined(ESP_PLATFORM)
    static uint32_t minimum() {
        return heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    const uint32_t lowBefore_ = minimum();
#endif
    int (*read_)(void*) = nullptr;
    void* source_ = nullptr;
    int ch_ = -1;
    char token_[64]{};  // Same numeric token bound as ArduinoJson.
    bool incomplete_ = false;
    const char* error_ = nullptr;

    bool budget() {
        const uint32_t now = MemoryBudget::dram8Free();
        if (now < before_ && before_ - now > peak_) peak_ = before_ - now;
#if defined(ESP_PLATFORM)
        // A temporary open/fstat allocation can be gone by decode. Count
        // new per-region lows as an additional signal. Never reset global
        // heap monitoring or charge a low from an unrelated earlier boot phase.
        const uint32_t low = minimum();
        if (low < lowBefore_ && lowBefore_ - low > peak_) peak_ = lowBefore_ - low;
#endif
        if (peak_ <= limit_ && now >= Sensors::FreeFloor &&
            MemoryBudget::dram8Largest() >= Sensors::BlockFloor) return true;
        error_ = "NO_MEMORY";
        return false;
    }

    void advance() { ch_ = read_(source_); }
    void space() {
        while (ch_ == ' ' || ch_ == '\t' || ch_ == '\n' || ch_ == '\r') advance();
    }
    bool take(char c) {
        if (ch_ < 0) incomplete_ = true;
        if (ch_ != c) return false;
        advance();
        return true;
    }

    // Every permitted string (including IDs) is ASCII. Decode escaped
    // ASCII too, without admitting embedded NULs or truncating long IDs.
    bool text() {
        if (!take('"')) return false;
        size_t n = 0;
        while (ch_ >= 0 && ch_ != '"') {
            if (n == sizeof(token_) - 1) return false;
            int c = ch_;
            advance();
            if (c == '\\') {
                if (!take('u')) return false;
                c = 0;
                for (unsigned j = 0; j < 4; ++j) {
                    int digit = ch_;
                    if (digit >= '0' && digit <= '9') digit -= '0';
                    else if (digit >= 'a' && digit <= 'f') digit -= 'a' - 10;
                    else if (digit >= 'A' && digit <= 'F') digit -= 'A' - 10;
                    else return false;
                    c = (c << 4) | digit;
                    advance();
                }
            }
            if (c < 32 || c > 126) return false;
            token_[n++] = static_cast<char>(c);
        }
        token_[n] = 0;
        return take('"');
    }

    bool id(char (&out)[32]) { return text() && identifier(JsonString(token_), out); }
    bool digit() const { return ch_ >= '0' && ch_ <= '9'; }
    template <typename T>
    bool integer(T& value) {
        if (!digit()) return false;
        value = 0;
        if (take('0')) return true;
        do {
            const auto d = static_cast<unsigned>(ch_ - '0');
            if (value > (uint32_t(static_cast<T>(-1)) - d) / 10) return false;
            value = static_cast<T>(value * 10u + d);
            advance();
        } while (digit());
        return true;
    }

#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P
    bool decimal(float& value) {
        size_t n = 0;
        while (digit() || ch_ == '-' || ch_ == '+' || ch_ == '.' || ch_ == 'e' || ch_ == 'E') {
            if (n == sizeof(token_) - 1) return false;
            token_[n++] = static_cast<char>(ch_);
            advance();
        }
        token_[n] = 0;
        // Validate the entire number before converting a borrowed string.
        // Invalid conversions must never supply a plausible zero.
        const char* p = token_;
        auto digits = [&]() {
            const auto* begin = p;
            while (*p >= '0' && *p <= '9') ++p;
            return p != begin;
        };
        if (*p == '-') ++p;
        if (*p == '0') ++p;
        else if (!digits()) return false;
        if (*p == '.') { ++p; if (!digits()) return false; }
        if (*p == 'e' || *p == 'E') {
            ++p;
            if (*p == '-' || *p == '+') ++p;
            if (!digits()) return false;
        }
        if (*p) return false;
        // Conversion uses ArduinoJson's numeric rules, with no pool or
        // fallback allocation even if the library's string policy changes.
        struct NoHeap final : ArduinoJson::Allocator {
            void* allocate(size_t) override { return nullptr; }
            void* reallocate(void*, size_t) override { return nullptr; }
            void deallocate(void*) override {}
        } noHeap;
        JsonDocument scalar(&noHeap);
        if (!scalar.set(JsonString(token_, n, true))) {
            error_ = "NO_MEMORY";
            return false;
        }
        value = scalar.as<float>();
        return std::isfinite(value);
    }
#endif

    template <typename Member>
    bool object(Keys keys, uint16_t required, Member member) {
        if (!take('{')) return false;
        uint16_t seen = 0;
        do {
            space();
            if (!text()) return false;
            size_t i = 0;
            while (i < keys.size() && std::strcmp(token_, keys.begin()[i])) ++i;
            if (i == keys.size() || (seen & (1u << i))) return false;
            seen |= 1u << i;
            space();
            if (!take(':')) return false;
            space();
            if (!member(i)) return false;
            space();
        } while (take(','));
        return take('}') && (seen & required) == required;
    }

    bool section(size_t key) {
        if (key == 0) return integer(selection_.revision) && selection_.revision;
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (key == 1) {
            auto& b = selection_.battery;
            return object(BatteryKeys, (1u << BatteryKeys.size()) - 1, [&](size_t i) {
                if (i == 0) {
                    if (!text()) return false;
                    if (!std::strcmp(token_, "adc")) b.source = BatterySource::Adc;
                    else if (!std::strcmp(token_, "ina226")) b.source = BatterySource::Ina226;
                    else return false;
                    return true;
                }
                if (i == 1) return id(b.peripheralId);
                if (i == 2) return integer(b.maxAgeMs);
                float* values[] = {&b.divider, &b.gain, &b.offsetV, &b.alpha, &b.minV, &b.tripV, &b.recoverV, &b.maxV};
                static_assert(BatteryKeys.size() == 3 + sizeof(values) / sizeof(values[0]));
                return decimal(*values[i - 3]);
            }) && validBattery(b);
        }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if (key == 2) {
            auto& imu = selection_.imu;
            // int1Id and the complete bias record are optional.
            return object(ImuKeys, 0x7b, [&](size_t i) {
                switch (i) {
                    case 0: return text() && !std::strcmp(token_, "ICM42670P");
                    case 1: return id(imu.busId);
                    case 2: return id(imu.int1Id);
                    case 3: return integer(imu.address);
                    case 4: return integer(imu.accelG);
                    case 5: return integer(imu.gyroDps);
                    case 6: return integer(imu.maxAgeMs);
                    case 7:
                        imu.bias.calibrated = true;
                        return object(BiasKeys, (1u << BiasKeys.size()) - 1, [&](size_t index) {
                            return decimal(component(imu.bias, index));
                        });
                    default: return false;
                }
            }) && validImu(imu);
        }
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        if (key == 3) {
            auto& l = selection_.lidar;
            bool sector = false, trip = false;
            return object(LidarKeys, 0x1f, [&](size_t i) {
                switch (i) {
                    case 0: return text() && !std::strcmp(token_, "MS200");
                    case 1: return id(selection_.uartId);
                    case 2: return integer(l.maxAgeMs);
                    case 3: return integer(l.sectors);
                    case 4:
                        l.fullScan = ch_ == 't';
                        for (const char* p = l.fullScan ? "true" : "false"; *p; ++p)
                            if (!take(*p)) return false;
                        return true;
                    case 5: sector = true; return integer(selection_.sectorIndex);
                    case 6: trip = true; return integer(selection_.tripMm);
                    default: return false;
                }
            }) && validLidar(selection_, sector, trip);
        }
#endif
        return false;
    }

    static Result decode(void* self, int (*read)(void*), void* source) {
        auto& r = *static_cast<RecoveryReader*>(self);
        if (!r.budget()) return Result::Unavailable;
        r.selection_ = Selection{};
        r.read_ = read;
        r.source_ = source;
        r.incomplete_ = false;
        r.advance();
        r.space();
        const bool valid = r.object({"revision", "battery", "imu", "lidar"}, 1,
                                    [&](size_t key) { return r.section(key); });
        r.space();
        if (!r.budget() || r.error_) return Result::Unavailable;
        if (valid && r.ch_ < 0) return Result::Ok;
        // Only an incomplete JSON object permits backup recovery. Reject
        // schema/firmware mismatches without switching to an older revision.
        if (r.incomplete_) return Result::Invalid;
        r.error_ = "SENSORS_INVALID";
        return Result::Unavailable;
    }

public:
    RecoveryReader(Selection& selection, uint32_t& peak, uint32_t limit)
        : selection_(selection), peak_(peak), limit_(limit) {}
    const char* load() {
        const String path(Path);
        if (path.length() != sizeof(Path) - 1) return "NO_MEMORY";
        const auto result = ConfigStorage::getInstance().readBoundedStream(path, MaxBytes, decode, this);
        // Failed open/stat, missing files and close may bypass the decoder.
        if (!budget()) return error_;
        if (error_) return error_;
        if (result == Result::Invalid) return "SENSORS_INVALID";
        if (result == Result::Missing) selection_ = Selection{};
        return result == Result::Ok || result == Result::Missing ? nullptr : "STORAGE_UNAVAILABLE";
    }
};
#endif

// Observe the internal heap while the file and parser pools coexist, before
// ArduinoJson shrinks the DOM. These are system-wide samples, not exclusive
// byte counts. Delegate to the normal allocator, including its PSRAM policy.
class LoadAllocator final : public ArduinoJson::Allocator {
public:
    LoadAllocator(ArduinoJson::Allocator* upstream, uint32_t& peak)
        : allocator_(upstream), peak_(peak), before_(MemoryBudget::dram8Free()) {}

    void* allocate(size_t bytes) override {
        if (low_) return nullptr;
        void* result = allocator_->allocate(bytes);
        observe(bytes);
        return result;
    }

    void* reallocate(void* ptr, size_t bytes) override {
        if (low_ && bytes) return nullptr;
        void* result = allocator_->reallocate(ptr, bytes);
        observe(bytes);
        return result;
    }

    void deallocate(void* ptr) override { allocator_->deallocate(ptr); }
    bool low() const { return low_; }

private:
    void observe(size_t bytes) {
        const uint32_t now = MemoryBudget::dram8Free();
        if (now < before_ && before_ - now > peak_) peak_ = before_ - now;
        // Avoid a full heap walk for every JSON key. Check the file-open and
        // pool allocations here, then admission rechecks after destroying the DOM.
        if (now < Sensors::FreeFloor ||
            ((first_ || bytes >= 256) && MemoryBudget::dram8Largest() < Sensors::BlockFloor)) low_ = true;
        first_ = false;
    }
    ArduinoJson::Allocator* allocator_;
    uint32_t& peak_;
    const uint32_t before_;
    bool low_ = false, first_ = true;
};
}  // namespace

const char* Sensors::load(Selection& result, uint32_t& startupScratch, [[maybe_unused]] bool stream,
                          [[maybe_unused]] uint32_t streamLimit) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    if (needsReadback()) return "SENSORS_READBACK_FAILED";
#if !FASTBEE_USE_PSRAM
    if (stream) {
        if (!streamLimit) return "NO_MEMORY";
        const auto error = RecoveryReader(result, startupScratch, streamLimit).load();
        if (!error) confirmReadback(result, &startupScratch);
        return error;
    }
#endif
    LoadAllocator allocator(makeJsonDocument().allocator(), startupScratch);
    JsonDocument doc(&allocator);
    const char* error = readSelection(Path, doc, result);
    if (allocator.low()) return "NO_MEMORY";
    // Publish under the same transaction as the read. A delayed worker
    // must never overwrite a more recent confirmed Web save.
    if (!error) confirmReadback(result, &startupScratch);
    return error;
}

const char* robotSensorsConfig(JsonObject out) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto doc = makeJsonDocument();
    Selection saved;
    if (const char* error = readSelection(Path, doc, saved)) return error;
    if (saved.revision ? !out.set(doc.as<JsonObjectConst>()) : !out["revision"].set(0)) return "NO_MEMORY";
    Sensors::confirmReadback(saved);
    return nullptr;
}

const char* updateRobotSensors(JsonObjectConst body, JsonObject out) {
    Selection next;
    if (const char* error = parse(body, next, false)) return error;
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto doc = makeJsonDocument();
    const String path(Path);
    Selection saved;
    if (const char* error = readSelection(path, doc, saved)) return error;
    // Selection owns its values. Release the old DOM before PM snapshots,
    // resource admission and allocation of the replacement or readback.
    doc.clear();
    if (Sensors::needsReadback()) return "SENSORS_READBACK_REQUIRED";
    if (saved.revision != next.revision) return "REVISION_CONFLICT";
    if (const char* error = Sensors::preflight(next)) return error;
    const bool dryRun = body["dryRun"] | false;
    const bool changed = !same(saved, next);
    if (changed && next.revision == UINT32_MAX) return "REVISION_EXHAUSTED";
    if (changed && !Sensors::fits(next, true)) return "NO_MEMORY";
    if (!dryRun && changed) ++next.revision;
    // Allocate the response before any writes so OOM cannot hide a commit.
    if (!out["revision"].set(next.revision) || !out["dryRun"].set(dryRun) ||
        !out["persisted"].set(false) || !out["readback"].set(false)) return "NO_MEMORY";
    if (dryRun) return nullptr;
    if (changed) {
        if (!doc.set(body)) return "NO_MEMORY";
        doc.remove("dryRun");
        if (!doc["revision"].set(next.revision) || doc.overflowed()) return "NO_MEMORY";
        if (measureJson(doc) > MaxBytes) return "CONFIG_TOO_LARGE";
        if (!next.empty() && !SensorConfigEpoch::matches(next.epoch)) return "PERIPHERAL_CHANGED";
        if (!ConfigStorage::getInstance().saveImportedJSONConfig(path, doc)) return "STORAGE_UNAVAILABLE";
        Sensors::invalidateSelection(true);
        doc.clear();
        saved = Selection{};
        if (readSelection(path, doc, saved) || !same(saved, next)) return "SENSORS_READBACK_FAILED";
    }
    // Keep only stored fields. PM epochs and UART leases are worker-local.
    Sensors::confirmReadback(saved);
    out["persisted"] = next.revision != 0;
    out["readback"] = true;
    return nullptr;
}

}  // namespace FastBee::Robot
#endif
