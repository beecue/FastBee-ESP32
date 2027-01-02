#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/SenseServices.h"
#include "core/PeripheralManager.h"
#include "core/AsyncExecTypes.h"
#include <cstring>
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "core/I2CBusManager.h"
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include "core/SensorConfigSupport.h"
#include "core/SensorDriverCache.h"
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
#include "core/PeriphExecManager.h"
#include "core/UartPortPolicy.h"
#include "core/UartReceiveFault.h"
#include <atomic>
#endif

namespace FastBee::Robot {
namespace {
// Call only under the PM lock. A persisted enabled flag alone is insufficient.
bool running(const PeripheralRuntimeState* state) {
    return state && !state->memorySuspended && !state->memoryCleanupPending &&
           (state->status == PeripheralStatus::PERIPHERAL_INITIALIZED ||
            state->status == PeripheralStatus::PERIPHERAL_RUNNING);
}

#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
bool running(PeripheralManager& pm, const String& id, PeripheralRuntimeState& state) {
    return pm.getRuntimeStateSnapshot(id, state) && running(&state);
}
#endif
} // namespace

#if FASTBEE_ENABLE_IMU_ICM42670P
// PM has a single shared I2C bus. A lazy driver may have a configured
// address before its first conversion takes a runtime address lease.
bool senseImuAddressReserved(uint8_t address) {
    bool reserved = false;
    PeripheralManager::getInstance().forEachPeripheral([&](const PeripheralConfig& other) {
        if (reserved || !other.enabled) return;
        switch (other.type) {
            case PeripheralType::I2C: reserved = other.params.i2c.address == address; break;
            case PeripheralType::SENSOR_GENERIC: reserved = other.params.sensor.address == address; break;
            case PeripheralType::IO_EXPANDER: reserved = other.params.ioExpander.address == address; break;
            case PeripheralType::PCA9685_PWM: reserved = other.params.pca9685.address == address; break;
            case PeripheralType::SCREEN_DISPLAY:
                reserved = other.params.display.controlAddress == address ||
                           other.params.display.claimsTouchAddress(address);
                break;
            default: break;
        }
    });
    return reserved;
}

SenseI2c::~SenseI2c() {
    if (!close()) I2CBusManager::instance().deferRelease(this);
}

bool SenseI2c::open(const SenseImuConfig& c) {
    if (address_ || (c.address != 0x68 && c.address != 0x69) ||
        !std::memchr(c.busId, 0, sizeof(c.busId)) || !std::memchr(c.int1Id, 0, sizeof(c.int1Id))) return false;
    auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard guard(pm.getMutex(), 0);
    if (!guard.isLocked() || !SensorConfigEpoch::matches(c.epoch)) return false;
    const String busId(c.busId);
    if (!busId.length() || busId != c.busId) return false;
    const auto* cfg = pm.getPeripheral(busId);
    if (!cfg || cfg->id != busId || !cfg->enabled || cfg->type != PeripheralType::I2C ||
        !cfg->params.i2c.isMaster || cfg->params.i2c.address != 0 || !running(pm.getRuntimeState(busId))) return false;
    uint8_t sda = 255, scl = 255;
    uint32_t frequency = 0;
    String error;
    if (!pm.resolveI2cConfig(*cfg, sda, scl, frequency, error) || senseImuAddressReserved(c.address)) return false;
    // INT1 is opt-in, latched active-high push-pull. The existing PM GPIO
    // interrupt owns the ISR and queue. Do not replace any callback.
    if (c.int1Id[0] && !pm.isRisingInterruptReadyByCStr(c.int1Id)) return false;
    I2CBusLock admission(0);
    if (!admission.locked() || !pm.getManagedI2cWire(busId)) return false;
    auto& manager = I2CBusManager::instance();
    if (!manager.acquire(this, sda, scl, frequency, error, ResourceConsumerRole::Sensor, "ICM42670P")) return false;
    if (!manager.claimAddress(this, c.address, error)) {
        if (!manager.release(this, 0)) manager.deferRelease(this);
        return false;
    }
    address_ = c.address;
    epoch_ = c.epoch;
    std::memcpy(int1Id_, c.int1Id, sizeof(int1Id_));
    return true;
}

bool SenseI2c::read(uint8_t reg, uint8_t* bytes, size_t length) {
    if (!address_ || !bytes || !length || length > 12) return false;
    I2CBusLock guard(0);
    auto& manager = I2CBusManager::instance();
    if (!guard.locked() || !manager.ownsAddress(this, address_)) return false;
    auto* wire = manager.wire(this);
    if (!wire) return false;
    wire->beginTransmission(address_);
    const bool complete = wire->write(reg) == 1;
    if (wire->endTransmission(!complete) != 0 || !complete) return false;
    if (wire->requestFrom(address_, static_cast<uint8_t>(length)) != length || wire->available() != int(length)) {
        for (size_t i = 0; i < length && wire->available() > 0; ++i) wire->read();
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const int value = wire->read();
        if (value < 0 || value > 255) return false;
        bytes[i] = static_cast<uint8_t>(value);
    }
    return true;
}

bool SenseI2c::write(uint8_t reg, uint8_t value) {
    if (!address_) return false;
    I2CBusLock guard(0);
    auto& manager = I2CBusManager::instance();
    if (!guard.locked() || !manager.ownsAddress(this, address_)) return false;
    auto* wire = manager.wire(this);
    if (!wire) return false;
    uint8_t pair[] = {reg, value};
    wire->beginTransmission(address_);
    const size_t written = wire->write(pair, sizeof(pair));
    return wire->endTransmission() == 0 && written == sizeof(pair);
}

bool SenseI2c::interruptReady(bool& high) {
    high = false;
    auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard guard(pm.getMutex(), 0);
    if (!guard.isLocked() || !int1Id_[0] || !SensorConfigEpoch::matches(epoch_)) return false;
    if (!pm.isRisingInterruptReadyByCStr(int1Id_)) return false;
    const auto level = pm.readPinByCStr(int1Id_);
    high = level == GPIOState::STATE_HIGH;
    return high || level == GPIOState::STATE_LOW;
}

uint32_t SenseI2c::clockMs() const { return millis(); }

bool SenseI2c::close() {
    if (address_ && !I2CBusManager::instance().release(this, 0)) return false;
    address_ = 0;
    epoch_ = 0;
    int1Id_[0] = 0;
    return true;
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
#if FASTBEE_ENABLE_I2C_SENSORS
bool resolveSenseInaBus(const PeripheralConfig& device, uint8_t& sda, uint8_t& scl,
                        uint32_t& frequency, String& error) {
    if (device.type != PeripheralType::SENSOR_GENERIC) return false;
    const auto& reference = device.params.sensor.busPeripheralId;
    if (!std::memchr(reference, 0, sizeof(reference))) return false;
    auto& pm = PeripheralManager::getInstance();
    return pm.isI2cSensorReady(device.id) && pm.resolveI2cConfig(device, sda, scl, frequency, error);
}
#endif

bool sampleBattery(SenseBattery& battery, const char* sourceId, uint32_t epoch) {
    const auto& c = battery.config();
    if (!sourceId || epoch != c.epoch || !SensorConfigEpoch::matches(epoch) ||
        std::strcmp(sourceId, c.peripheralId)) return battery.fault(SenseFault::Config);
    const String id(sourceId);
    if (!id.length() || id != sourceId) return battery.fault(SenseFault::Memory);
    auto& pm = PeripheralManager::getInstance();
    PeripheralConfig cfg;
    uint32_t timestamp = 0;
    float input = NAN;
    {
        RecursiveMutexGuard guard(pm.getMutex(), 0);
        if (!guard.isLocked()) return battery.fault(SenseFault::Busy);
        PeripheralRuntimeState state;
        if (!SensorConfigEpoch::matches(epoch) || !pm.getPeripheralSnapshot(id, cfg) ||
            cfg.id != id || !cfg.enabled || !running(pm, id, state)) return battery.fault(SenseFault::Config);
        if (c.source == BatterySource::Adc) {
            if ((cfg.type != PeripheralType::ADC && cfg.type != PeripheralType::GPIO_ANALOG_INPUT) ||
                !cfg.params.adc.conversionEnabled || !cfg.params.adc.calibratedVoltage ||
                cfg.params.adc.signalMode != static_cast<uint8_t>(AnalogSignalMode::VOLTAGE_0_10V) ||
                cfg.params.adc.voltageRatio != c.divider) return battery.fault(SenseFault::Config);
            AnalogReadSample reading;
            if (!pm.readAnalogSample(id, reading) || !reading.sampled) return battery.fault(SenseFault::Bus);
            const uint8_t bits = cfg.params.adc.resolution;
            if (bits < 9 || bits > 12 || !reading.raw || reading.raw >= ((1UL << bits) - 1) ||
                reading.quality != AnalogInputQuality::VALID || !std::isfinite(reading.value))
                return battery.fault(SenseFault::Range);
            input = reading.pinVoltage; // calibrated pin V, apply divider exactly once
            timestamp = static_cast<uint32_t>(reading.sampledAtMs);
        }
    }
    if (c.source == BatterySource::Ina226) {
#if FASTBEE_ENABLE_I2C_SENSORS
        // TI SBOS547C: 0..36 V bus, 1.25 mV/LSB. The existing driver owns
        // identification, shunt calibration, overflow checks and conversion.
        // https://www.ti.com/lit/ds/symlink/ina226.pdf
        String error, unit;
        uint8_t sda = 255, scl = 255;
        uint32_t frequency = 0;
        if (cfg.type != PeripheralType::SENSOR_GENERIC ||
            !std::memchr(cfg.params.sensor.driver, 0, sizeof(cfg.params.sensor.driver)) ||
            std::strcmp(cfg.params.sensor.driver, "INA226") || !validateSensorConfig(cfg, error))
            return battery.fault(SenseFault::Config);
        {
            RecursiveMutexGuard guard(pm.getMutex(), 0);
            if (!guard.isLocked() || !SensorConfigEpoch::matches(epoch) ||
                !resolveSenseInaBus(cfg, sda, scl, frequency, error)) return battery.fault(SenseFault::Config);
        }
        JsonDocument doc;
        buildSensorDriverParams(doc, cfg, sda, scl, frequency);
        char params[513];
        const size_t required = measureJson(doc);
        if (doc.overflowed() || !required || required >= sizeof(params) ||
            serializeJson(doc, params, sizeof(params)) != required) return battery.fault(SenseFault::Memory);
        SensorSampleMetadata metadata;
        if (!SensorDriverCache::instance().readChannel(id, "INA226", sda, params, "voltage",
                input, unit, error, sensorSampleIntervalMs(cfg), &timestamp, epoch, nullptr, &metadata) ||
            unit != "V" || metadata.quality != SensorSampleQuality::Good) return battery.fault(SenseFault::Bus);
        RecursiveMutexGuard guard(pm.getMutex(), 0);
        if (!guard.isLocked() || !SensorConfigEpoch::matches(epoch) || !pm.isI2cSensorReady(id))
            return battery.fault(SenseFault::Busy);
#else
        return battery.fault(SenseFault::Config);
#endif
    }
    return battery.update(input, timestamp, millis());
}
#endif

#if FASTBEE_ENABLE_LIDAR_MS200
namespace {
// One decoder per admitted profile. PM retains the physical UartPortLease.
// The consumer token never grants permission to (re)configure or write UART.
std::atomic<uint32_t> reader{0};

// The PM mutex covers the complete call including recursive readData().
// No public bypass token, task identity, or permission survives this call.
const uint8_t* permittedDestination = nullptr;
bool receive(PeripheralManager& pm, const String& id, uint8_t* bytes, size_t& count) {
    if (permittedDestination) return false;
    struct ClearPermission {
        ~ClearPermission() { permittedDestination = nullptr; }
    } clear;
    permittedDestination = bytes;
    return pm.readData(id, bytes, count);
}

uint32_t afterRead(uint32_t previous, size_t count) {
    return count > UINT32_MAX - previous ? UINT32_MAX : previous + static_cast<uint32_t>(count);
}

} // namespace

SenseUartUse senseUartUse(const String& id) {
    auto& rules = PeriphExecManager::getInstance();
    if (!rules.isInitialized()) return SenseUartUse::Busy;
    MutexGuard guard(rules.getRulesMutex(), 0);
    if (!guard.isLocked()) return SenseUartUse::Busy;
    for (const auto& entry : rules.getRules()) {
        const auto& rule = entry.second;
        if (!rule.enabled) continue;
        for (const auto& trigger : rule.triggers)
            if (trigger.triggerPeriphId == id ||
                (trigger.eventId.startsWith("ds:") && id == trigger.eventId.c_str() + 3))
                return SenseUartUse::Conflict;
        for (const auto& action : rule.actions)
            if (action.targetPeriphId == id ||
                (action.actionType == static_cast<uint8_t>(ExecActionType::ACTION_SCRIPT) &&
                 action.actionValue.indexOf(id) >= 0)) return SenseUartUse::Conflict;
    }
    return SenseUartUse::Available;
}

bool senseUartBound(uint32_t generation) {
    return generation && reader.load() == generation;
}

bool senseUartReadAllowed(uint32_t generation, const uint8_t* destination) {
    return generation && destination && (!senseUartBound(generation) || permittedDestination == destination);
}

bool SenseUart::begin(SenseLidar& lidar, const char* uartId, uint32_t epoch,
                      uint8_t expectedPort, uint32_t expectedGeneration) {
    if (lidar_ || !lidar.active(epoch) || !uartId || !*uartId ||
        strnlen(uartId, sizeof(id_)) >= sizeof(id_) || isProtocolUartId(uartId)) return false;
    const String id(uartId);
    if (id != uartId || senseUartUse(id) != SenseUartUse::Available) return false;
    auto& pm = PeripheralManager::getInstance();
    RecursiveMutexGuard guard(pm.getMutex(), 0);
    PeripheralConfig cfg;
    PeripheralRuntimeState state;
    if (!guard.isLocked() || !lidar.active(epoch) || !pm.getPeripheralSnapshot(id, cfg) ||
        cfg.id != id || !cfg.enabled || cfg.type != PeripheralType::UART || !running(pm, id, state) ||
        cfg.pinCount != 2 || cfg.pins[0] == cfg.pins[1] || !state.state.comm.isConnected ||
        !state.state.comm.port || state.state.comm.port >= UartPortLease::PORT_COUNT ||
        cfg.params.uart.baudRate != 230400 || cfg.params.uart.dataBits != 8 ||
        cfg.params.uart.stopBits != 1 || cfg.params.uart.parity != 0) return false;
#if FASTBEE_ENABLE_UART_FRAMES
    if (cfg.params.uart.frame.mode) return false;
#endif
    const uint32_t generation = pm.getUartReceiveGeneration(id);
    if (expectedPort != state.state.comm.port || expectedGeneration != generation) return false;
    if (!UartReceiveFault::healthy(state.state.comm.port, generation)) return false;
    uint32_t unbound = 0;
    if (!generation || !reader.compare_exchange_strong(unbound, generation)) return false;
    generation_ = generation;
    port_ = state.state.comm.port;
    epoch_ = epoch;
    revoked_ = false;
    lidar_ = &lidar;
    std::memcpy(id_, uartId, id.length() + 1);
    // A full first read does not establish the end of pre-binding data.
    // Bound startup work to two polls, never wait for a future packet.
    uint8_t previous[SenseLidar::BatchBytes];
    received_ = state.state.comm.bytesReceived;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        size_t length = sizeof(previous);
        if (!current() || generation != pm.getUartReceiveGeneration(id) ||
            !receive(pm, id, previous, length) || !current() || generation != pm.getUartReceiveGeneration(id) ||
            (attempt == 1 && length == sizeof(previous))) {
            end();
            return false;
        }
        received_ = afterRead(received_, length);
        if (length < sizeof(previous)) break;
    }
    lidar.invalidate(SenseFault::Waiting);
    sent_ = state.state.comm.bytesSent;
    lidar.receiveGeneration_ = generation_;
    lidar.port_ = port_;
    lastMs_ = millis();
    return true;
}

bool SenseUart::current() const {
    return lidar_ && !revoked_ && senseUartBound(generation_) && lidar_->active(epoch_) &&
           UartReceiveFault::healthy(port_, generation_);
}

bool SenseUart::poll(uint32_t nowMs) {
    if (!lidar_) return false;
    const String id(id_);
    if (!current() || id != id_) {
        lidar_->invalidate(SenseFault::Bus);
        return false;
    }
    const auto use = senseUartUse(id);
    if (use != SenseUartUse::Available) {
        revoked_ = use == SenseUartUse::Conflict;
        lidar_->invalidate(SenseFault::Busy);
        return false;
    }
    auto& pm = PeripheralManager::getInstance();
    uint8_t bytes[SenseLidar::BatchBytes];
    size_t count = sizeof(bytes);
    {
        RecursiveMutexGuard guard(pm.getMutex(), 0);
        PeripheralRuntimeState state;
        if (!guard.isLocked()) {
            lidar_->invalidate(SenseFault::Busy);
            return false;
        }
        if (!current() || pm.getUartReceiveGeneration(id) != generation_ ||
            !running(pm, id, state) || !state.state.comm.isConnected || state.state.comm.port != port_) {
            revoked_ = true;
            lidar_->invalidate(SenseFault::Bus);
            return false;
        }
        // Detect uncoordinated raw PM access even if the other reader took
        // exactly a packet. Saturating PM counters are only a secondary check.
        if (received_ != state.state.comm.bytesReceived || sent_ != state.state.comm.bytesSent) {
            revoked_ = true;
            lidar_->invalidate(SenseFault::Busy);
            return false;
        }
        if (!receive(pm, id, bytes, count) || !current() || pm.getUartReceiveGeneration(id) != generation_) {
            lidar_->invalidate(SenseFault::Bus);
            return false;
        }
        received_ = afterRead(received_, count);
    }
    // 230400 8N1 delivers up to 231 bytes in 10 ms. Never stamp a backlog
    // with the current time after a delayed worker / stalled consumer.
    const uint32_t gap = nowMs - lastMs_;
    lastMs_ = nowMs;
    if (gap > 10 || count == sizeof(bytes)) {
        lidar_->invalidate(SenseFault::Overrun);
        return false;
    }
    lidar_->feed(bytes, count, nowMs);
    return true;
}

bool SenseUart::end() {
    if (!lidar_) return true;
    lidar_->invalidate(SenseFault::Off);
    lidar_->receiveGeneration_ = lidar_->port_ = 0;
    uint32_t owner = generation_;
    if (!reader.compare_exchange_strong(owner, 0)) return false;
    lidar_ = nullptr;
    generation_ = epoch_ = port_ = 0;
    id_[0] = 0;
    return true;
}
#endif
} // namespace FastBee::Robot
#endif
