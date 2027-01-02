#include "robot/RobotSensors.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/SenseServices.h"
#include "robot/RobotSensorEvents.h"
#include "../../../src/robot/RobotSensorsConfig.h"
#include "core/FeatureBudget.h"
#include "core/PeripheralManager.h"
#include "core/PeriphExecManager.h"
#include "core/SensorConfigSupport.h"
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "core/RuntimeResourceSnapshot.h"
#endif
#if FASTBEE_ENABLE_I2C_SENSORS
#include "core/RuntimeFeatureManager.h"
#include "core/SensorDriverCache.h"
#include "../../../src/robot/RobotSensorsBattery.h"
#include <freertos/semphr.h>
#endif
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#include <esp_heap_caps.h>
#include <freertos/task.h>
#include <esp_timer.h>
#include <cmath>
#include <cassert>
#include <cstring>

using namespace FastBee;
using namespace FastBee::Robot;

namespace {
auto& storage = ConfigStorage::getInstance();
auto& pm = PeripheralManager::getInstance();
auto& bus = I2CBusManager::instance();
UartPortLease physical;
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
uint32_t startupPressure = 0;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
bool replaceDuringAdmission = false;
#endif

JsonDocument status() {
    JsonDocument result;
    robotSensorsStatus(result.to<JsonObject>());
    assert(!result.overflowed());
    return result;
}

JsonDocument config(const char* expected = nullptr) {
    JsonDocument result;
    const char* error = robotSensorsConfig(result.to<JsonObject>());
    assert(expected ? error && std::strcmp(error, expected) == 0 : !error);
    return result;
}

JsonDocument save(const JsonDocument& request, const char* expected = nullptr) {
    JsonDocument result;
    const char* error = updateRobotSensors(request.as<JsonObjectConst>(), result.to<JsonObject>());
    assert(expected ? error && std::strcmp(error, expected) == 0 : !error);
    return result;
}

JsonDocument draft(uint32_t revision = 0) {
    JsonDocument d;
    d["revision"] = revision;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    auto b = d["battery"].to<JsonObject>();
    b["peripheralId"] = "pack";
    b["source"] = "adc";
    b["maxAgeMs"] = 200;
    b["divider"] = 4;
    b["gain"] = 1;
    b["offsetV"] = 0;
    b["alpha"] = 0.25;
    b["minV"] = 4;
    b["tripV"] = 6;
    b["recoverV"] = 7;
    b["maxV"] = 9;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    auto i = d["imu"].to<JsonObject>();
    i["model"] = "ICM42670P";
    i["busId"] = "bus";
    i["int1Id"] = "irq";
    i["address"] = 104;
    i["accelG"] = 4;
    i["gyroDps"] = 500;
    i["maxAgeMs"] = 100;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    auto l = d["lidar"].to<JsonObject>();
    l["model"] = "MS200";
    l["uartId"] = "laser";
    l["sectors"] = 8;
    l["maxAgeMs"] = 300;
    l["fullScan"] = bool(FASTBEE_ENABLE_LIDAR_FULL_SCAN);
#endif
    return d;
}

#if FASTBEE_ENABLE_IMU_ICM42670P
void bias(JsonDocument& request) {
    auto b = request["imu"]["bias"].to<JsonObject>();
    b["ax"] = 0.25;
    b["ay"] = -0.75;
    b["az"] = 0;
    b["gx"] = -0.01;
    b["gy"] = 0.02;
    b["gz"] = 0.005;
}
#endif

void fixtures() {
    // All instances, addresses and pin pairs in this file are test fixtures.
    // The real service has no default device or board wiring.
    auto& pack = pm.devices[0];
    pack.id = "pack";
    pack.enabled = true;
    pack.type = PeripheralType::ADC;
    pack.pinCount = 1;
    pack.params.adc.resolution = 12;
    pack.params.adc.calibratedVoltage = pack.params.adc.conversionEnabled = true;
    pack.params.adc.signalMode = static_cast<uint8_t>(AnalogSignalMode::VOLTAGE_0_10V);
    pack.params.adc.voltageRatio = 4;
#if FASTBEE_ENABLE_IMU_ICM42670P
    auto& i = pm.devices[1];
    i.id = "bus";
    i.type = PeripheralType::I2C;
    i.enabled = i.params.i2c.isMaster = true;
    i.pinCount = 2; i.pins[0] = 1; i.pins[1] = 2;
    i.params.i2c.frequency = 400000;
    auto& irq = pm.devices[2];
    irq.id = "irq";
    irq.type = PeripheralType::GPIO_INTERRUPT_RISING;
    irq.pinCount = 1;
    irq.enabled = true;
    String error;
    assert(bus.acquire(&pm, 1, 2, 400000, error));
    Wire.regs[0x75] = 0x67;
    Wire.regs[0x35] = 0x10;
    Wire.regs[0x0b] = 0x20;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    auto& uart = pm.devices[3];
    uart.id = "laser";
    uart.type = PeripheralType::UART;
    uart.pinCount = 2; uart.pins[0] = 3; uart.pins[1] = 4;
    uart.enabled = true;
    uart.params.uart.baudRate = 230400;
    uart.params.uart.dataBits = 8;
    uart.params.uart.stopBits = 1;
    assert(physical.acquire(1, ResourceConsumerRole::Peripheral, "laser"));
    UartReceiveFault::arm(1, pm.generation);
#endif
}

#if !FASTBEE_USE_PSRAM
void streamCases() {
    using Sensors::Selection;
    const auto original = freeInternal;
    auto load = [&](const char* expected = nullptr) {
        Selection result;
        uint32_t peak = 0;
        const auto error = Sensors::load(result, peak, true);
        assert(expected ? error && !std::strcmp(error, expected) : !error);
        assert(!storage.openHandles && freeInternal == original);
        return result;
    };
    auto matchDom = [&] {
        Selection dom;
        uint32_t peak = 0;
        assert(!Sensors::load(dom, peak));
        for (size_t chunk : {1u, 7u, 64u}) {
            storage.chunk = chunk;
            assert(Sensors::sameSelection(dom, load()));
        }
    };
    auto full = draft(42);
#if FASTBEE_ENABLE_ROBOT_BATTERY
    full["battery"]["alpha"] = 0.125;
    full["battery"]["offsetV"] = -0.025;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    full["imu"]["busId"] = "abcdefghijklmnopqrstuvwxyz12345";
    bias(full);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    full["lidar"]["sectorIndex"] = 7;
    full["lidar"]["tripMm"] = 800;
#endif
    serializeJson(full, storage.primary);
    const auto valid = storage.primary;
    matchDom();
#if FASTBEE_ENABLE_IMU_ICM42670P
    full["imu"].remove("int1Id");
    storage.primary.clear();
    serializeJson(full, storage.primary);
    matchDom();
#endif
    storage.primary = valid;
    storage.primary.append(2048 - storage.primary.size(), ' ');
    matchDom();
    storage.backup = R"({"revision":41})";
    const auto backupReads = storage.backupReads;
    storage.primary.push_back(' ');
    load("STORAGE_UNAVAILABLE");
    storage.primary = valid;
    storage.failStat = true;
    load("STORAGE_UNAVAILABLE");
    storage.failStat = false;
    storage.shortAt = 9;
    load("STORAGE_UNAVAILABLE");
    storage.shortAt = SIZE_MAX;
    storage.grow = true;
    load("STORAGE_UNAVAILABLE");
    storage.grow = false;
    storage.failClose = true;
    load("STORAGE_UNAVAILABLE");
    storage.failClose = false;
    storage._initialized = false;
    load("STORAGE_UNAVAILABLE");
    storage._initialized = true;
#if FASTBEE_ENABLE_STORAGE_CACHE
    storage.dirty = true;
    load("STORAGE_UNAVAILABLE");
    storage.dirty = false;
    storage._cacheMutex = true;
    load("STORAGE_UNAVAILABLE");
    storage._cacheMutex = false;
#endif
    storage.readPressure = 1537;
    load("NO_MEMORY");
    storage.readPressure = 1536;
    assert(load().revision == 42);
    storage.readPressure = 0;
    // Temporary file allocations have already gone away before decode.
    // The SDK low point also catches a failed fstat that skips decoding.
    storage.openLowDrop = 1537;
    load("NO_MEMORY");
    storage.failStat = true;
    load("NO_MEMORY");
    storage.failStat = false;
    storage.openLowDrop = 0;
    assert(load().revision == 42);  // An earlier low must not poison retries.
#if FASTBEE_ENABLE_IMU_ICM42670P
    const auto busId = valid.find("abcdefghijklmnopqrstuvwxyz12345");
    assert(busId != std::string::npos);
    storage.primary = valid;
    storage.primary.replace(busId, 1, R"(\u0061)");
    matchDom();
    storage.primary = valid;
    storage.primary.insert(busId, "x");
    load("SENSORS_INVALID");
    storage.primary = valid;
    storage.primary.replace(busId, 1, R"(\u0000)");
    load("SENSORS_INVALID");
#endif
    for (const char* bad : {R"({"revision":0})", R"({"revision":4294967296})",
                           R"({"revision":1,"revision":2})", R"({"revision":1,"dryRun":false})",
                           R"({"revision":1,"alien":{}})", R"({"revision":1}x)",
                           R"({"revision":1,"imu":{}})", R"({"revision":"42"})"}) {
        storage.primary = bad;
        load("SENSORS_INVALID");
    }
#if FASTBEE_ENABLE_ROBOT_BATTERY
    auto replaceNumber = [&](const char* token) {
        storage.primary = valid;
        const auto pos = storage.primary.find("0.125");
        assert(pos != std::string::npos);
        storage.primary.replace(pos, 5, token);
    };
    for (const char* bad : {"1e", "0.", "+1", "NaN", "1e500", "1.1", "\"0.125\""}) {
        replaceNumber(bad);
        load("SENSORS_INVALID");
    }
    replaceNumber("1.25e-1");
    matchDom();
#endif
    assert(storage.backupReads == backupReads);
    storage.primary = R"({"revision":42,)";
    assert(load().revision == 41 && storage.primary == R"({"revision":42,)");
    storage.primary.clear();
    assert(load().revision == 41 && storage.primary.empty());
    storage.backup.clear();
    assert(load().empty() && !storage.writes);
    assert(!pm.samples && !Wire.writes && !Schedule::created);
}
#endif

void setupRecoveryCases() {
    // An allocator low point while the file is open must veto the entire
    // read, even though the mock releases the pressure before returning.
    serializeJson(draft(1), storage.primary);
    const auto freeBefore = freeInternal;
    freeInternal = 40 * 1024;
    storage.readPressure = freeInternal - 25599;
    const auto before = storage.reads;
    preloadRobotSensors();
    assert(storage.reads == before + 1 && !Schedule::allocated);
    pollRobotSensors(true);
    assert(status()["sensors"]["reason"] == "NO_MEMORY" && !Schedule::queued);
    freeInternal = freeBefore;
    storage.readPressure = 0;
    storage.primary.clear();
    storage.unavailable = true;

    // First delay crosses millis() wrap. Rapid toggles do not reset the
    // storage backoff, and only the queued job can touch the file.
    for (uint32_t wait : {1000u, 2000u, 4000u, 8000u, 16000u, 30000u, 30000u}) {
        const auto reads = storage.reads;
        pollRobotSensors(false);
        pollRobotSensors(true);
        fakeMs += wait - 1;
        pollRobotSensors(true);
        assert(!Schedule::queued && storage.reads == reads);
        ++fakeMs;
        pollRobotSensors(true);
        assert(Schedule::queued && storage.reads == reads);
        Schedule::run();
        assert(storage.reads == reads + 1 && !Schedule::allocated);
        assert(status()["sensors"]["reason"] == "STORAGE_UNAVAILABLE");
        assert(!Wire.writes && !pm.samples && !scanAllocations);
    }
    const auto reads = storage.reads;
    storage.unavailable = false;
    storage.primary = R"({"revision":1})";
    constexpr uint32_t recovery = FASTBEE_USE_PSRAM ? 4096 : 1536;
    storage.readPressure = FASTBEE_USE_PSRAM ? 2048 : status()["sensors"]["recoveryLimitBytes"].as<unsigned>();
    fakeMs += 30000;
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
    constexpr uint32_t taskBytes = 4096 + sizeof(StaticTask_t) + 128;
#else
    constexpr uint32_t taskBytes = 4096 + 1024;
#endif
    freeInternal = 25600 + taskBytes + recovery - 1;
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == reads);
    assert(status()["sensors"]["reason"] == "NO_MEMORY");
    assert(status()["sensors"]["admissionBytes"] == taskBytes + recovery);
    ++freeInternal;
    pollRobotSensors(false);
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == reads);
    fakeMs += 1000;
    const auto previousLargest = largestInternal;
    largestInternal = (FASTBEE_USE_PSRAM ? 12000 : 10000) + taskBytes + recovery - 1;
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == reads);
    assert(status()["sensors"]["reason"] == "NO_MEMORY");
    ++largestInternal;
    fakeMs += 1000;
    pollRobotSensors(true);
    assert(Schedule::queued && storage.reads == reads);
    Schedule::run();
    assert(storage.reads == reads + 1 && !robotSensorsBusy());
    assert(status()["sensors"]["reason"] == "SENSORS_NOT_CONFIGURED");
    const auto openAllowance = status()["sensors"]["openAllowanceBytes"].as<unsigned>();
    assert(status()["sensors"]["startupEstimateBytes"] == taskBytes + storage.readPressure + openAllowance);
    assert(status()["sensors"]["admissionBytes"] == taskBytes + recovery);
    largestInternal = previousLargest;
    freeInternal = 128 * 1024;
    storage.readPressure = 0;
    storage.primary.clear();
    pollRobotSensors(false);
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == reads + 1);
    pollRobotSensors(false);
}

void preflightCases() {
    const auto created = Schedule::created;
    const auto original = draft();
    JsonDocument bad;
    bad["revision"] = "0";
    save(bad, "SENSORS_INVALID");
    bad = draft();
    bad["pin"] = 9;
    save(bad, "SENSORS_INVALID");
    bad = draft();
    bad["dryRun"] = 1;
    save(bad, "SENSORS_INVALID");
    pm.available = false;
    save(original, "PERIPHERAL_BUSY");
    pm.available = true;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    bad = draft();
    bad["battery"]["recoverV"] = 6;
    save(bad, "BATTERY_INVALID");
    bad = draft();
    bad["battery"]["peripheralId"] = JsonString("pack\0x", 6);
    save(bad, "BATTERY_INVALID");
    bad = draft();
    bad["battery"]["divider"] = 2;
    save(bad, "BATTERY_ADC_MISMATCH");
    pm.devices[0].params.adc.calibratedVoltage = false;
    save(original, "BATTERY_ADC_MISMATCH");
    pm.devices[0].params.adc.calibratedVoltage = true;
    pm.suspended = true;
    save(original, "BATTERY_UNAVAILABLE");
    pm.suspended = false;
#if !FASTBEE_ENABLE_I2C_SENSORS
    bad = draft();
    bad["battery"]["source"] = "ina226";
    bad["battery"]["divider"] = 1;
    save(bad, "INA226_NOT_COMPILED");
#endif
#else
    bad = draft();
    bad["battery"].to<JsonObject>();
    save(bad, "BATTERY_NOT_COMPILED");
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    save(original, "IMU_MODEL_UNVERIFIED");
    bad = draft();
    bad["imu"]["model"] = "MPU6050";
    save(bad, "IMU_INVALID");
    bad = draft();
    bad["imu"]["bias"] = true;
    save(bad, "IMU_INVALID");
    for (const char* key : {"ax", "ay", "az", "gx", "gy", "gz"}) {
        bias(bad);
        bad["imu"]["bias"].remove(key);
        save(bad, "IMU_INVALID");
        bias(bad);
        bad["imu"]["bias"][key] = 100;
        save(bad, "IMU_INVALID");
        bad["imu"]["bias"][key] = "0";
        save(bad, "IMU_INVALID");
    }
    bias(bad);
    bad["imu"]["bias"]["valid"] = true;
    save(bad, "IMU_INVALID");
    pm.devices[2].params.gpio.invertLogic = true;
    save(original, "IMU_INTERRUPT_UNAVAILABLE");
    pm.devices[2].params.gpio.invertLogic = false;
#elif FASTBEE_ENABLE_LIDAR_MS200
    save(original, "LIDAR_MODEL_UNVERIFIED");
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    const auto verified = +[](const char* model, const PeripheralConfig& c, uint8_t address,
                              const PeripheralConfig* irq) {
        if (!std::strcmp(model, "ICM42670P")) {
            assert(freeInternal >= startupPressure);
            freeInternal -= startupPressure;
            return c.id == "bus" && address == 104 && irq && irq->id == "irq";
        }
#if FASTBEE_ENABLE_LIDAR_MS200
        if (replaceDuringAdmission) UartReceiveFault::arm(1, ++pm.generation);
#endif
        return !std::strcmp(model, "MS200") && c.id == "laser" && !address && !irq;
    };
    assert(!installRobotSensorVerifier(nullptr));
    assert(installRobotSensorVerifier(verified) && !installRobotSensorVerifier(verified));
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    bad = draft();
    bad["imu"]["address"] = 105;
    save(bad, "IMU_MODEL_UNVERIFIED");
    int other = 1;
    String error;
    assert(bus.acquire(&other, 1, 2, 400000, error) && bus.claimAddress(&other, 104, error));
    save(original, "IMU_ADDRESS_BUSY");
    assert(bus.release(&other));
    pm.devices[4].enabled = true;
    pm.devices[4].type = PeripheralType::SENSOR_GENERIC;
    pm.devices[4].params.sensor.address = 104;
    save(original, "IMU_ADDRESS_BUSY");
    pm.devices[4].type = PeripheralType::IO_EXPANDER;
    pm.devices[4].params.ioExpander.address = 104;
    save(original, "IMU_ADDRESS_BUSY");
    pm.devices[4].type = PeripheralType::PCA9685_PWM;
    pm.devices[4].params.pca9685.address = 104;
    save(original, "IMU_ADDRESS_BUSY");
    pm.devices[4].type = PeripheralType::SCREEN_DISPLAY;
    pm.devices[4].params.display.controlAddress = 104;
    save(original, "IMU_ADDRESS_BUSY");
    pm.devices[4].enabled = false;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    bad = draft();
    bad["lidar"]["uartId"] = "rs485-1";
    save(bad, "LIDAR_UART_UNAVAILABLE");
    bad = draft();
    bad["lidar"]["sectors"] = FASTBEE_USE_PSRAM ? 65 : 33;
    save(bad, "LIDAR_INVALID");
    bad = draft();
    bad["lidar"]["sectorIndex"] = 0;
    save(bad, "LIDAR_INVALID");
    for (int mm : {0, 29, 12001}) {
        bad["lidar"]["tripMm"] = mm;
        save(bad, "LIDAR_INVALID");
    }
    bad["lidar"]["tripMm"] = 30;
    bad["lidar"]["sectorIndex"] = 8;
    save(bad, "LIDAR_INVALID");
    bad["lidar"].remove("sectorIndex");
    save(bad, "LIDAR_INVALID");
    pm.devices[3].params.uart.baudRate = 115200;
    save(original, "LIDAR_UART_MISMATCH");
    pm.devices[3].params.uart.baudRate = 230400;
    auto& rule = PeriphExecManager::getInstance().rules[0];
    rule.enabled = true;
    rule.triggers[0].eventId = "ds:laser";
    save(original, "LIDAR_UART_BUSY");
    rule.enabled = false;
#if !FASTBEE_ENABLE_LIDAR_FULL_SCAN
    bad = draft();
    bad["lidar"]["fullScan"] = true;
    save(bad, "LIDAR_INVALID");
#else
    freeExternal = 262144;
    save(original, "NO_MEMORY");
    freeExternal = 512 * 1024;
#endif
#endif
    bad = draft();
    bad["dryRun"] = true;
    largestInternal = 4096;
    save(bad, "NO_MEMORY");
    largestInternal = 65536;
    const auto preview = save(bad);
    assert(preview["dryRun"] == true && preview["persisted"] == false && preview["revision"] == 0);
    assert(!storage.writes && !pm.samples && !Wire.writes && !scanAllocations && Schedule::created == created);
}

void persistenceCases() {
    assert(config()["revision"] == 0);
    storage.primary.assign(2049, ' ');
    config("STORAGE_UNAVAILABLE");
    save(draft(), "STORAGE_UNAVAILABLE");
    assert(storage.primary.size() == 2049 && !storage.writes);
    storage.primary = "{";
    config("SENSORS_INVALID");
    save(draft(), "SENSORS_INVALID");
    assert(storage.primary == "{");
    storage.primary.clear();
    failAllocation = true;
    save(draft(), "NO_MEMORY");
    assert(!storage.writes);
    failAllocation = false;
    storage.failWrite = true;
    save(draft(), "STORAGE_UNAVAILABLE");
    assert(config()["revision"] == 0);
    storage.failWrite = false;
    storage.failReadback = true;
    save(draft(), "SENSORS_READBACK_FAILED");
    storage.unavailable = storage.failReadback = false;
    const auto reads = storage.reads;
    preloadRobotSensors();
    pollRobotSensors(true);
    assert(storage.reads == reads);
    assert(!Schedule::queued && status()["sensors"]["reason"] == "SENSORS_READBACK_FAILED");
    assert(robotSensorsBusy());  // Unknown persistence outcome also blocks shutdown.
    save(draft(1), "SENSORS_READBACK_REQUIRED");
    const auto recovered = config();
    assert(!robotSensorsBusy());
    assert(recovered.as<JsonVariantConst>() == draft(1).as<JsonVariantConst>());
    save(draft(), "REVISION_CONFLICT");
    const auto same = save(draft(1));
    assert(same["persisted"] == true && same["readback"] == true && storage.writes == 1);
    pollRobotSensors(false);
}

#if FASTBEE_ENABLE_LIDAR_MS200
// Feed two synthetic MS200 packets per 5 ms. Keep a gap in the first
// sector to distinguish a missing return from a numeric obstacle at zero.
void replay(uint8_t* out, size_t& size) {
    static int packet = -1;
    if (packet < 0) { size = 0; ++packet; return; }  // initial drain
    assert(size >= 94);
    size = 94;
    for (int n = 0; n < 2; ++n, ++packet, out += 47) {
        std::memset(out, 0, 47);
        auto put = [&](unsigned pos, unsigned value) {
            out[pos] = value & 255;
            out[pos + 1] = value >> 8;
        };
        out[0] = 0x54; out[1] = 0x2c;
        put(2, 3600);
        put(4, packet * 960 % 36000);
        put(42, (packet * 960 + 880) % 36000);
        put(44, packet * 8 / 3 % 30000);
        for (int k = 0; k < 12; ++k) {
            put(6 + 3 * k, 800);
            out[8 + 3 * k] = packet < 5 ? 0 : 90;
        }
        unsigned remainder = 0;
        for (int j = 0; j < 46; ++j) {
            remainder = (remainder ^ out[j]) << 8;
            for (int shift = 7; shift >= 0; --shift)
                if (remainder & (0x100u << shift)) remainder ^= 0x14du << shift;
        }
        out[46] = static_cast<uint8_t>(remainder);
    }
}

void uartRecoveryCases() {
    // The preflight generation changes before the first R4 read. A stale
    // admission must not even drain the replacement stream.
    const auto original = pm.generation;
    pm.receive = [](uint8_t*, size_t&) { assert(false && "unexpected UART read"); };
    Schedule::delayed = [](uint32_t interval) {
        assert(interval <= 52 && status()["sensors"]["reason"] == "SENSOR_CLEANUP_PENDING");
    };
    replaceDuringAdmission = true;
    pollRobotSensors(true);
    Schedule::run();
    replaceDuringAdmission = false;
    assert(pm.generation != original && !senseUartBound(pm.generation));
    assert(status()["sensors"]["reason"] == "LIDAR_UART_BUSY");
    assert(physical.owned() && !scanAllocations);
    pm.receive = {};

    // A receive fault by itself (no config epoch change) must retire the
    // old worker. A retry cannot arm hardware or publish an old sector.
    fakeMs += 1000;
    const auto start = millis();
    bool revoked = false;
    Schedule::delayed = [&](uint32_t interval) {
        if (interval >= 1000 || millis() - start < 65) return;
        assert(!revoked && senseUartBound(pm.generation));
        UartReceiveFault::disarm(1, pm.generation);
        revoked = true;
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(revoked && !senseUartBound(pm.generation) && !scanAllocations && physical.owned());
    assert(status()["sensors"]["reason"] == "LIDAR_UART_REVOKED");
    pollRobotSensors(true);
    assert(!Schedule::queued);
    fakeMs += 1000;
    pollRobotSensors(true);
    Schedule::run();
    assert(status()["sensors"]["reason"] == "LIDAR_UART_UNAVAILABLE");
    assert(!UartReceiveFault::healthy(1, pm.generation));

    // Explicit PM restart, then re-admit and require a new complete turn.
    UartReceiveFault::arm(1, ++pm.generation);
    fakeMs += 1000;
    const auto restarted = millis();
    bool recovered = false;
    pm.receive = replay;
    Schedule::delayed = [&](uint32_t interval) {
        if (interval >= 1000) return;
        const auto report = status();
        assert(senseUartBound(pm.generation));
        if (millis() - restarted < 65) assert(report["sensors"]["lidar"]["valid"] == false);
        if (millis() - restarted < 230) return;
        assert(report["sensors"]["lidar"]["valid"] == true);
        recovered = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    pm.receive = {};
    assert(recovered && !senseUartBound(pm.generation) && !scanAllocations && physical.owned());
}
#endif

void lifecycleCases() {
    const auto reads = storage.reads;
    Schedule::failCreate = true;
    pollRobotSensors(true);
    assert(!Schedule::queued && status()["sensors"]["reason"] == "SENSOR_WORKER_FAILED");
    assert(!robotSensorsBusy());
    Schedule::failCreate = false;
    pollRobotSensors(false);
    fakeMs += 999;
    pollRobotSensors(true);
    assert(!Schedule::queued);  // retry limit
    assert(status()["sensors"]["reason"] == "SENSOR_WORKER_FAILED");
    assert(storage.reads == reads);
    ++fakeMs;
    pollRobotSensors(false);
    // A busy PM forces new admission on the next attempt, without a new
    // storage load or a driver operation in the framework thread.
    pm.available = false;
    pollRobotSensors(true);
    assert(Schedule::queued && storage.reads == reads);
    Schedule::run();
    assert(status()["sensors"]["reason"] == "PERIPHERAL_BUSY");
    assert(storage.reads == reads && !Wire.writes && !pm.samples);
    pm.available = true;
    fakeMs += 999;
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == reads);
    ++fakeMs;
#if FASTBEE_ENABLE_LIDAR_MS200
    pm.receive = replay;
#endif
    const uint32_t start = millis();
    bool seen = false;
    Schedule::delayed = [&](uint32_t) {
        Wire.regs[0x39] = 1;
        if (millis() - start < 115) return;
        const auto live = status();
        const auto s = live["sensors"];
        assert(s["revision"] == 1 && s["reason"].isNull());
#if FASTBEE_ENABLE_ROBOT_BATTERY
        assert(live["batteryV"] == 8 && s["battery"]["valid"] == true &&
               s["battery"]["motionAllowed"] == false);
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        assert(s["imu"]["valid"] == true && s["imu"]["calibrated"] == false);
        assert(s["imu"]["accelMps2"].size() == 3 && s["imu"]["gyroRadps"].size() == 3);
        assert(live["yawRad"].isNull());
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        assert(s["lidar"]["valid"] == true && s["lidar"]["minMm"].size() == 8);
        assert(s["lidar"]["minMm"][0].isNull() && s["lidar"]["minMm"][7] == 800);
        assert(live["frontM"].isNull() && scanAllocations == 2u * FASTBEE_ENABLE_LIDAR_FULL_SCAN);
#endif
        fakeMs += 500;
        const auto expired = status();
        for (const char* key : {"imu", "lidar", "battery"}) {
            const auto entry = expired["sensors"][key];
            if (!entry.isNull()) assert(entry["valid"] == false && entry["fault"] == "STALE");
        }
        assert(expired["batteryV"].isNull() && expired["sensors"]["lidar"]["minMm"].isNull());
#if FASTBEE_ENABLE_LIDAR_MS200
        fakeMs -= 500;
        UartReceiveFault::disarm(1, pm.generation);
        const auto fault = status();
        assert(fault["sensors"]["lidar"]["valid"] == false && fault["sensors"]["lidar"]["minMm"].isNull());
        fakeMs += 500;
#endif
        SensorConfigEpoch::advance();
        assert(status()["sensors"]["reason"] == "PERIPHERAL_CHANGED");
        seen = true;
    };
    pollRobotSensors(true);
    pollRobotSensors(true);
    assert(!Wire.writes && !pm.samples);
    assert(robotSensorsBusy());
    Schedule::run();
    assert(seen && !scanAllocations && !robotSensorsBusy());
    pm.receive = {};
    pollRobotSensors(false);
#if FASTBEE_ENABLE_IMU_ICM42670P
    assert(bus.clientCount() == 1 && !Wire.regs[0x1f]);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    assert(physical.owned());
    UartReceiveFault::arm(1, ++pm.generation);
    uartRecoveryCases();
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    Wire.regs[0x39] = 0;
    const auto resetStart = millis();
    Schedule::delayed = [&](uint32_t interval) {
        if (interval >= 1000) return;
        if (millis() - resetStart >= 70) Wire.regs[0x1f] = 0;
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(status()["sensors"]["reason"] == "IMU_MODE_CHANGED");
    assert(!scanAllocations && bus.clientCount() == 1 && !Wire.regs[0x1f]);
    pollRobotSensors(false);
#endif
    bool pending = false;
    const auto stopStart = millis();
    Schedule::delayed = [&](uint32_t interval) {
        if (interval > 10) {
            assert(millis() - stopStart >= 50 && millis() - stopStart <= 52);
            assert(status()["sensors"]["reason"] == "SENSOR_CLEANUP_PENDING");
            assert(robotSensorsBusy());
            pollRobotSensors(true);
            assert(!Schedule::queued);
            pending = true;
        }
        pollRobotSensors(false);
        assert(robotSensorsBusy());  // Worker still owns the activation.
        assert(status()["batteryV"].isNull());
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(pending == bool(FASTBEE_ENABLE_IMU_ICM42670P));
    assert(!scanAllocations);
    Schedule::delayed = [&](uint32_t interval) {
        if (interval > 10) return;
        JsonDocument clear;
        clear["revision"] = 1;
        assert(save(clear)["revision"] == 2);
        assert(status()["batteryV"].isNull());
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(config().size() == 1 && config()["revision"] == 2);
    pollRobotSensors(true);
    assert(!Schedule::queued && !robotSensorsBusy());
    assert(status()["sensors"]["reason"] == "SENSORS_NOT_CONFIGURED");
    fakeMs += 3000;
    pollRobotSensors(true);
    assert(!Schedule::queued);
    pollRobotSensors(false);
}

#if FASTBEE_ENABLE_I2C_SENSORS && FASTBEE_ENABLE_ROBOT_BATTERY
void cacheCompatibilityCases(const PeripheralConfig& pack) {
    // Start with the actual legacy JSON path, then reuse its sample from
    // the managed path. The ordinary consumer must retain ownership.
    auto& cache = SensorDriverCache::instance();
    const auto& sensor = pack.params.sensor;
    JsonDocument legacy;
    buildSensorDriverParams(legacy, pack, 1, 2, 400000);
    char encoded[513];
    assert(serializeJson(legacy, encoded, sizeof(encoded)) < sizeof(encoded));
    float volts = NAN;
    String error, unit;
    uint32_t timestamp = 0;
    const auto epoch = SensorConfigEpoch::current();
    const auto interval = sensorSampleIntervalMs(pack);
    Wire.readyAfterMs = 0;
    assert(cache.readChannel("pack", "INA226", 1, encoded, "voltage", volts, unit, error, interval,
                             &timestamp, epoch));
    const uint32_t original = timestamp;
    const unsigned triggers = Wire.triggers, waits = blockingDelays;
    assert(volts == 7.75f && unit == "V" && !sensorTestBusLockDepth && !adsTestCacheLockDepth);

    SensorDriverCache::Conversion input;
    input.params = {400000, sensor.shuntResistance, sensor.maxCurrent, sensor.conversionTimeUs,
                    sensor.averaging, sensor.address, 1, 2};
    SensorSampleMetadata metadata;
    const auto read = [&] {
        return cache.readChannel("pack", "INA226", 1, nullptr, "voltage", volts, unit, error,
                                 interval, &timestamp, epoch, nullptr, &metadata, &input);
    };
    assert(read() && !input.pending() && volts == 7.75f && timestamp == original);
    assert(metadata.quality == SensorSampleQuality::Good && Wire.triggers == triggers);
    assert(cache.cancel(input) && cache.activeCount() == 1);

    // A different calibration is a different cache key even for the same
    // PM id, epoch and voltage. Never republish the old reading on a miss.
    input.params.maxCurrent = 4.5f;
    assert(!read() && input.pending() && std::isnan(volts) && !timestamp);
    assert(Wire.triggers == triggers + 1 && blockingDelays == waits);
    // A late request with the old calibration must not evict this live
    // conversion. A second managed owner cannot replace it either.
    assert(!cache.readChannel("pack", "INA226", 1, encoded, "voltage", volts, unit, error, interval,
                              &timestamp, epoch) && error == "SENSOR_DRIVER_BUSY");
    SensorDriverCache::Conversion contender;
    contender.params = input.params;
    contender.params.maxCurrent = 4.25f;
    assert(!cache.readChannel("pack", "INA226", 1, nullptr, "voltage", volts, unit, error,
                              interval, &timestamp, epoch, nullptr, &metadata, &contender));
    assert(error == "SENSOR_DRIVER_BUSY" && !contender.inFlight() && cache.cancel(contender));
    assert(!read() && input.pending() && Wire.triggers == triggers + 1 && blockingDelays == waits);
    assert(cache.cancel(input) && !cache.activeCount());

    input.params.shuntResistance = 0;
    assert(!read() && !input.pending() && std::isnan(volts));
    assert(Wire.triggers == triggers + 1 && cache.cancel(input) && !cache.activeCount());
    input.params.shuntResistance = sensor.shuntResistance;
    input.params.address = 0;
    assert(!read() && error == "SENSOR_ADDRESS_INVALID" && !input.pending());
    assert(Wire.triggers == triggers + 1 && cache.cancel(input) && !cache.activeCount());

    // Invalid rule requests do not transfer ownership of a private driver.
    input.params.address = sensor.address;
    input.params.maxCurrent = sensor.maxCurrent;
    const auto clients = bus.clientCount();
    assert(!read() && input.pending());
    fakeMs += 300;
    assert(read() && volts == 7.75f && !input.inFlight());
    assert(!cache.readChannel("pack", "INA226", 1, encoded, "missing", volts, unit, error, interval,
                              &timestamp, epoch) && error.startsWith("SENSOR_CHANNEL_UNKNOWN"));
    assert(cache.cancel(input) && !cache.activeCount() && bus.clientCount() == clients);
}

void inaCases() {
    auto& pack = pm.devices[0];
    pack.type = PeripheralType::SENSOR_GENERIC;
    std::memset(&pack.params, 0, sizeof(pack.params));
    std::strcpy(pack.params.sensor.driver, "INA226");
    pack.pinCount = 0;
    std::strcpy(pack.params.sensor.busPeripheralId, "bus");
    pack.params.sensor.frequency = 400000;
    pack.params.sensor.sampleInterval = 100;
    pack.params.sensor.address = 0x40;
    auto d = draft(2);
    d["battery"]["source"] = "ina226";
    d["battery"]["divider"] = 1;
    save(d, "BATTERY_INA226_MISMATCH");
    pack.params.sensor.shuntResistance = 0.01f;
    pack.params.sensor.maxCurrent = 5;
    pack.params.sensor.conversionTimeUs = 1100;
    pack.params.sensor.averaging = 128;
    // 282 ms nominal, simulated ready at 300 ms. Admission must not charge
    // the old second 6 KiB stack, even without external RAM.
    d.remove("lidar");
    const auto before = storage.writes;
    std::memset(pack.params.sensor.busPeripheralId, 'x', sizeof(pack.params.sensor.busPeripheralId));
    assert(!pm.isI2cSensorReady("pack"));
    save(d, "BATTERY_INA226_MISMATCH");
    std::strcpy(pack.params.sensor.busPeripheralId, "missing");
    save(d, "BATTERY_INA226_MISMATCH");
    std::strcpy(pack.params.sensor.busPeripheralId, "bus");
    pm.parentSuspended = true;
    save(d, "BATTERY_INA226_MISMATCH");
    pm.parentSuspended = false;
    pm.parentState.memoryCleanupPending = true;
    save(d, "BATTERY_INA226_MISMATCH");
    pm.parentState.memoryCleanupPending = false;
    freeInternal = 25600 + 4095;
    save(d, "NO_MEMORY");
    assert(before == storage.writes);
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
    constexpr uint32_t taskBytes = 4096 + sizeof(StaticTask_t) + 128;
    static_assert(sizeof(StaticSemaphore_t) == 92 && sizeof(portMUX_TYPE) == 8);
    static_assert(taskBytes + 1536 == (ROBOT_TEST_TCB_BYTES == 352 ? 6112 : 6144));
    freeInternal = 25600 + 6 * 1024;
#else
    constexpr uint32_t taskBytes = 4096 + 1024;
    freeInternal = 25600 + 8192;
#endif
    assert(save(d)["revision"] == 3);
    freeInternal = 128 * 1024;
    auto& cache = SensorDriverCache::instance();
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P
    static_assert(sizeof(Sensors::ImuSelection) + sizeof(uint32_t) == sizeof(SenseImuConfig));
#if !FASTBEE_ENABLE_LIDAR_MS200
    static_assert(sizeof(Sensors::Selection) == 156 + sizeof(ImuBias));
#endif
    // Before any sensor access, a low stack watermark vetoes the worker.
    // Then fail after the selection slot has changed into an IMU. Neither
    // failure may leave a lease or cause a warm restart to reopen the file.
    const auto initialReads = storage.reads, initialWrites = Wire.writes;
    Schedule::watermark = 1023;
    pollRobotSensors(true);
    Schedule::run();
    assert(status()["sensors"]["reason"] == "SENSOR_STACK_LOW");
    assert(!Schedule::allocated && !Wire.triggers && !cache.activeCount());
    pollRobotSensors(false);
    // Admission and the PM check fit. The lower watermark in the live
    // battery frame must veto startup before taking a bus lease.
    Schedule::healthyChecks = 2;
    pollRobotSensors(true);
    Schedule::run();
    assert(!Schedule::healthyChecks && status()["sensors"]["reason"] == "SENSOR_STACK_LOW");
    assert(!Wire.triggers && Wire.writes == initialWrites && bus.clientCount() == 1);
    pollRobotSensors(false);
    Schedule::watermark = 1600;
    const auto identity = Wire.regs[0x75];
    Wire.regs[0x75] = 0;
    startupPressure = 2048;
    pollRobotSensors(true);
    Schedule::run();
    Wire.regs[0x75] = identity;
    const auto failedStart = status();
    const auto failedSensors = failedStart["sensors"];
    assert(failedSensors["reason"] == "IMU_IDENTITY_MISMATCH");
    assert(failedSensors["acquisitionEstimateBytes"] == taskBytes + startupPressure);
    assert(failedSensors["totalEstimateBytes"] == taskBytes + startupPressure + failedSensors["fixedBytes"].as<unsigned>());
    freeInternal += startupPressure;
    startupPressure = 0;
    assert(freeInternal == 128 * 1024);
    assert(!robotSensorsBusy() && !Schedule::allocated && !Wire.triggers && !cache.activeCount());
    assert(bus.clientCount() == 1 && Wire.writes == initialWrites && storage.reads == initialReads);
    pollRobotSensors(false);
#endif
    const unsigned created = Schedule::created, delays = blockingDelays;
    static_assert(sizeof(ManagedIna226Params) <= 20, "Keep the managed cache key compact");
    static_assert(sizeof(Sensors::InaInput) <= sizeof(SensorDriverCache::Conversion) + sizeof(String) + 8,
                  "Only the source ID belongs to the INA226 binding");
    uint32_t estimate = 0, admission = 0, fixed = 0;
    const auto openAllowance = status()["sensors"]["openAllowanceBytes"].as<unsigned>();
    [[maybe_unused]] uint32_t dualAcquisition = 0;
    constexpr uint32_t preflight = taskBytes + sizeof(I2CResourceSnapshot) + 128;
    Wire.readyAfterMs = 300;
    fakeMs = UINT32_MAX - 150;
    bool imuWhilePending = false, complete = false;
    Schedule::watermark = 1024;
    Schedule::delayed = [&](uint32_t interval) {
        assert(interval <= 10 && Schedule::created == created + 1);
        assert(Schedule::allocated == 4096 && blockingDelays == delays);
        assert(Wire.triggers == 1);
        Wire.regs[0x39] = 1;
        const auto live = status();
        const auto s = live["sensors"];
        assert(s["reason"].isNull() && s["stackBytes"] == 4096 && s["stackMinFreeBytes"] == 1024);
        estimate = s["internalEstimateBytes"].as<uint32_t>();
        admission = s["admissionBytes"].as<uint32_t>();
        fixed = s["fixedBytes"].as<uint32_t>();
        assert(fixed >= s["selectionStorageBytes"].as<uint32_t>() + 8 + sizeof(void*) + 12);
        assert(s["totalEstimateBytes"] == estimate + fixed);
        const auto startup = s["startupEstimateBytes"].as<uint32_t>();
        const auto acquisition = s["acquisitionEstimateBytes"].as<uint32_t>();
        dualAcquisition = acquisition;
        assert(startup == preflight && acquisition > taskBytes);
        assert(admission == (acquisition > taskBytes + 1536 ? acquisition : taskBytes + 1536));
        assert(s["selectionStorageBytes"].as<unsigned>() <= 320);
        assert(estimate == (startup > acquisition ? startup : acquisition));
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
        assert(s["taskControlBytes"] == sizeof(StaticTask_t) && s["mutexObjectBytes"] == 92);
        assert(s["reportLockBytes"] == 8 && estimate < admission && admission <= 6144);
#if !FASTBEE_USE_PSRAM && !FASTBEE_ENABLE_LIDAR_MS200
        // No more than the six SI offsets/flag plus struct alignment.
        assert(s["selectionStorageBytes"].as<unsigned>() <= 184 + sizeof(ImuBias) + 4);
        assert(fixed + startup <= 6144 && fixed + estimate <= 6144);
#endif
#else
        assert(s["taskControlBytes"].isNull() && s["mutexObjectBytes"].isNull());
        assert(admission >= 6656 && estimate + fixed > 6144 && estimate <= 8192);
#endif
        if (millis() - Wire.triggered <= 300) {
            assert(live["batteryV"].isNull() && s["battery"]["valid"] == false);
            if (millis() - Wire.triggered >= 120) {
                assert(s["imu"]["valid"] == true && s["imu"]["maxGapMs"] == 20);
                imuWhilePending = true;
            }
            return;
        }
        assert(s["imu"]["sequence"].as<unsigned>() >= 12 && s["imu"]["missed"] == 0);
        assert(live["batteryV"] == 7.75f && s["battery"]["sequence"] == 1);
        assert(s["battery"]["motionAllowed"] == false && Wire.statusReads >= 1);
        complete = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(imuWhilePending && complete && !Schedule::allocated);
    assert(cache.activeCount() == 0 && bus.clientCount() == 1);
    // Exercise the real admission boundary on this ABI. Host object sizes
    // and the mock RTOS allowance cannot prove the S3's actual peak.
    auto preview = d;
    preview["revision"] = 3;
    preview["dryRun"] = true;
    preview["battery"]["maxAgeMs"] = 400;
    freeInternal = 25600 + admission - 1;
    save(preview, "NO_MEMORY");
    freeInternal = 25600 + admission;
    largestInternal = (FASTBEE_USE_PSRAM ? 12000 : 10000) + admission - 1;
    save(preview, "NO_MEMORY");
    ++largestInternal;
    assert(save(preview)["dryRun"] == true && config()["revision"] == 3);
    freeInternal = 128 * 1024;
    largestInternal = 64 * 1024;

    // A revoked conversion never uses a replacement entry. Failure to take
    // the cache lock on shutdown keeps cleanup pending and blocks re-entry.
    bool retained = false;
    Schedule::delayed = [&](uint32_t interval) {
        if (interval < 1000) {
            assert(Wire.triggers == 2 && status()["batteryV"].isNull());
            adsTestDenyCacheLock = true;
            pollRobotSensors(false);
            return;
        }
        assert(status()["sensors"]["reason"] == "SENSOR_CLEANUP_PENDING");
        pollRobotSensors(true);
        assert(!Schedule::queued);
        adsTestDenyCacheLock = false;
        retained = true;
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(retained && cache.activeCount() == 0 && bus.clientCount() == 1);
    pollRobotSensors(false);

    // Simulate a cache invalidation during a conversion. Resuming the old
    // token may neither create another driver nor trigger a second conversion.
    bool invalidated = false;
    Schedule::delayed = [&](uint32_t interval) {
        if (interval > 10) return;
        if (!invalidated) {
            cache.release("pack");
            invalidated = true;
            return;
        }
        const auto live = status();
        assert(live["batteryV"].isNull() && live["sensors"]["battery"]["fault"] == "BUS");
        assert(Wire.triggers == 3 && cache.activeCount() == 0);
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(invalidated && !Schedule::allocated);

    // A low watermark on a later tick stops the current transaction. No
    // automatic restart loop while the same generation remains selected.
    bool competingTask = false;
    Schedule::delayed = [&](uint32_t interval) {
        if (interval > 10) return;
        Wire.regs[0x39] = 1;
        if (!competingTask) {
            competingTask = true;
            freeInternal -= 2048;
        }
        Schedule::watermark = 1023;
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(competingTask);
    freeInternal += 2048;
    assert(status()["sensors"]["reason"] == "SENSOR_STACK_LOW");
    assert(status()["sensors"]["stackMinFreeBytes"] == 1023 && !cache.activeCount());
    assert(status()["sensors"]["totalEstimateBytes"] == fixed + taskBytes + 2048);
    fakeMs += 1500;
    pollRobotSensors(true);
    assert(!Schedule::queued);
    Schedule::watermark = 1600;
    pollRobotSensors(false);

    // No second stack while a cancelled job is still running on another
    // core. Neither cancellation nor a warm start opens the config file.
    const auto previousTriggers = Wire.triggers;
    const auto previousWrites = Wire.writes;
    storage.unavailable = true;
    const auto warmReads = storage.reads;
    pollRobotSensors(true);
    assert(Schedule::queued && robotSensorsBusy() && storage.reads == warmReads);
    pollRobotSensors(false);
    pollRobotSensors(true);
    Schedule::holdRetirement = true;
    Schedule::run();
    assert(robotSensorsBusy() && Schedule::allocated == 4096);
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == warmReads);
    Schedule::holdRetirement = false;
    assert(robotSensorsBusy() && Schedule::allocated == 4096);
    pollRobotSensors(true);
    assert(!robotSensorsBusy() && !Schedule::allocated && !cache.activeCount() && bus.clientCount() == 1);
    assert(Schedule::deleted == Schedule::created);
    assert(Wire.triggers == previousTriggers && Wire.writes == previousWrites);
    pollRobotSensors(false);
    // A new service setup is distinct from a feature toggle. A failed
    // preload must not restart the old selection. Explicit readback can
    // recover without waiting for a worker or opening a bus.
    preloadRobotSensors();
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.reads == warmReads + 1);
    assert(status()["sensors"]["reason"] == "STORAGE_UNAVAILABLE");
    if (openAllowance) {
        // No decoder sample was taken, but the VFS open was attempted.
        assert(status()["sensors"]["totalEstimateBytes"] == fixed + openAllowance);
        assert(status()["sensors"]["configHeapDeltaBytes"].isNull());
    }
    storage.unavailable = false;
    assert(config()["revision"] == 3 && storage.reads == warmReads + 2);
    pollRobotSensors(true);
    assert(Schedule::queued && storage.reads == warmReads + 2);
    pollRobotSensors(false);
    Schedule::run();
    assert(!robotSensorsBusy() && Wire.triggers == previousTriggers && Wire.writes == previousWrites);
    // The cold file delta precedes worker allocation. Streamed setup
    // rejects an oversized delta before it can become a cached selection.
    for (uint32_t pressure : {4096u, 7168u}) {
        storage.readPressure = pressure;
        const auto reads = storage.reads;
        preloadRobotSensors();
        assert(storage.reads == reads + 1 && !Schedule::queued && !Schedule::allocated);
        storage.readPressure = 0;
#if !FASTBEE_USE_PSRAM
        if (pressure > 4096) {
            pollRobotSensors(true);
            const auto denied = status();
            assert(!Schedule::queued && denied["sensors"]["reason"] == "NO_MEMORY");
            assert(denied["sensors"]["totalEstimateBytes"] == pressure + openAllowance + fixed);
            assert(!storage.openHandles && !cache.activeCount());
            pollRobotSensors(false);
            continue;
        }
#endif
        bool coldObserved = false;
        Schedule::delayed = [&](uint32_t interval) {
            if (interval > 10) return;
            const auto live = status();
            const auto s = live["sensors"];
            const auto expected = pressure + openAllowance > preflight ? pressure + openAllowance : preflight;
            assert(s["configHeapDeltaBytes"] == pressure);
            assert(s["reason"].isNull() && s["startupEstimateBytes"] == expected);
            assert(s["internalEstimateBytes"] == (expected > estimate ? expected : estimate));
            assert(s["totalEstimateBytes"] == fixed + (expected > estimate ? expected : estimate));
            assert(storage.reads == reads + 1);
            coldObserved = true;
            pollRobotSensors(false);
        };
        pollRobotSensors(true);
        assert(storage.reads == reads + 1 && Schedule::queued);
        Schedule::run();
        assert(coldObserved && !cache.activeCount() && bus.clientCount() == 1);
    }
    preloadRobotSensors();
    bool driverObserved = false;
    Wire.onTrigger = +[] { freeInternal -= 2176; };
    Schedule::delayed = [&](uint32_t interval) {
        if (interval > 10) return;
        const auto live = status();
        const auto s = live["sensors"];
        assert(s["reason"].isNull() && s["startupEstimateBytes"] == preflight);
        assert(s["acquisitionEstimateBytes"] == taskBytes + 2176);
        assert(s["internalEstimateBytes"] == taskBytes + 2176);
        assert(s["totalEstimateBytes"] == fixed + taskBytes + 2176);
        driverObserved = true;
        Wire.onTrigger = nullptr;
        freeInternal += 2176;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(driverObserved && freeInternal == 128 * 1024 && !cache.activeCount() && bus.clientCount() == 1);

#if !FASTBEE_USE_PSRAM
    // A failed preload, an over-budget stream and then a successful
    // IMU + INA226 recovery. All three use the original persisted revision.
    storage.unavailable = true;
    preloadRobotSensors();
    storage.unavailable = false;
    const auto readsBeforeRecovery = storage.streamReads;
    const auto triggersBeforeRecovery = Wire.triggers;
    const uint32_t limit = status()["sensors"]["recoveryLimitBytes"].as<uint32_t>();
    const auto reserve = status()["sensors"]["concurrentReserveBytes"].as<unsigned>();
    assert(limit && limit <= 1536);
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
    assert(openAllowance == 128 && reserve == 192);
    assert(fixed + taskBytes + limit + openAllowance + reserve == 6144 && admission == taskBytes + 1536);
#else
    assert(!openAllowance && !reserve && limit == 1536);
#endif
    // Another task consumed the whole file allowance between admission
    // and dispatch. Do not open the file or start either driver.
    fakeMs += 1000;
    pollRobotSensors(true);
    assert(Schedule::queued);
    freeInternal -= taskBytes + limit;
    Schedule::run();
    freeInternal += taskBytes + limit;
    assert(status()["sensors"]["reason"] == "NO_MEMORY" && storage.streamReads == readsBeforeRecovery);
    assert(!storage.openHandles && !cache.activeCount() && Wire.triggers == triggersBeforeRecovery);
    storage.readPressure = limit + 1;
    fakeMs += 2000;
    pollRobotSensors(true);
    assert(Schedule::queued && storage.streamReads == readsBeforeRecovery);
    Schedule::run();
    assert(status()["sensors"]["reason"] == "NO_MEMORY");
    assert(status()["sensors"]["configHeapDeltaBytes"] == limit + 1);
    assert(status()["sensors"]["totalEstimateBytes"] == fixed + taskBytes + limit + 1 + openAllowance);
    assert(!storage.openHandles && !cache.activeCount() && Wire.triggers == triggersBeforeRecovery);
    // Leave a competing allocation resident into acquisition. Its bytes
    // reduce the available file delta instead of being charged twice.
    constexpr uint32_t competing = 64;
    assert(limit > competing);
    storage.readPressure = limit - competing;
    fakeMs += 3999;
    pollRobotSensors(true);
    assert(!Schedule::queued && storage.streamReads == readsBeforeRecovery + 1);
    assert(status()["sensors"]["startupEstimateBytes"] == taskBytes + limit + 1 + openAllowance);
    ++fakeMs;
    freeInternal = 25600 + admission + competing;
    largestInternal = 10000 + admission + competing;
    bool recoveredBoth = false;
    Schedule::delayed = [&](uint32_t ticks) {
        assert(ticks <= 10 && !storage.openHandles && Schedule::allocated == 4096);
        assert(storage.streamReads == readsBeforeRecovery + 2);
        Wire.regs[0x39] = 1;
        const auto live = status();
        const auto s = live["sensors"];
        assert(s["reason"].isNull() && s["revision"] == 3);
        // The file closes before the I2C lease snapshot. The competing
        // allocation remains resident through both phases. With the larger
        // bias cache the file allowance may be smaller than that snapshot.
        const auto load = taskBytes + limit + openAllowance;
        const auto startup = load > preflight + competing ? load : preflight + competing;
        assert(s["configHeapDeltaBytes"] == limit - competing);
        assert(s["startupEstimateBytes"] == startup);
        assert(s["acquisitionEstimateBytes"] == dualAcquisition + competing);
        const auto peak = dualAcquisition + competing > startup ? dualAcquisition + competing : startup;
        assert(s["admissionBytes"] == admission && s["internalEstimateBytes"] == peak);
        assert(s["totalEstimateBytes"] == fixed + peak);
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
        assert(admission <= 6144 && fixed + peak <= 6144);
#endif
        if (millis() - Wire.triggered <= 300) return;
        assert(live["batteryV"] == 7.75f && s["imu"]["valid"] == true);
        assert(s["battery"]["motionAllowed"] == false);
        recoveredBoth = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    assert(Schedule::queued && storage.streamReads == readsBeforeRecovery + 1);
    // The host scheduler does not allocate an RTOS stack. Charge its entire
    // budget before entering the job, including control block and padding.
    freeInternal -= taskBytes + competing;
    largestInternal -= taskBytes + competing;
    Schedule::run();
    freeInternal += taskBytes + competing;
    largestInternal += taskBytes + competing;
    assert(recoveredBoth && Wire.triggers == triggersBeforeRecovery + 1);
    assert(!cache.activeCount() && bus.clientCount() == 1 && !Schedule::allocated);
    storage.readPressure = 0;
    freeInternal = 128 * 1024;
    largestInternal = 64 * 1024;
#endif

    // Single-source operation uses the same asynchronous conversion path.
    d["revision"] = 3;
    d.remove("imu");
    assert(save(d)["revision"] == 4);
    // Exercise the full PM ID width, including a parent longer than the
    // robot's source ID. The driver's resident memory is independent of it.
    auto& parent = pack.params.sensor.busPeripheralId;
    std::memset(parent, 'x', sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = 0;
    pm.devices[1].id = parent;
    SensorConfigEpoch::advance();
    uint32_t withParent = 0;
    Schedule::delayed = [&](uint32_t) {
        const auto live = status();
        assert(live["sensors"]["reason"].isNull());
        if (!withParent) {
            withParent = live["sensors"]["acquisitionEstimateBytes"].as<uint32_t>();
            assert(withParent > taskBytes && cache.activeCount() == 1);
            pm.parentState.memoryCleanupPending = true;
            return;
        }
        assert(live["batteryV"].isNull() && live["sensors"]["battery"]["fault"] == "BUSY");
        assert(!cache.activeCount());
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(withParent && bus.clientCount() == 1);
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P
    // The IMU shares the startup slot inside the existing stack. Only
    // address/ID scratch is charged on top of the INA226-only heap.
    assert(dualAcquisition == withParent + 64);
#endif
    pm.devices[1].id = "bus";
    parent[0] = 0;
    pack.pinCount = 2;
    pack.pins[0] = 1;
    pack.pins[1] = 2;
    SensorConfigEpoch::advance();
    bool direct = false;
    Schedule::delayed = [&](uint32_t) {
        const auto live = status();
        assert(live["sensors"]["reason"].isNull() && cache.activeCount() == 1);
        assert(live["sensors"]["acquisitionEstimateBytes"] == withParent);
        direct = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(direct && !cache.activeCount() && bus.clientCount() == 1);
    pm.parentState.memoryCleanupPending = false;
    pack.pinCount = 0;
    std::strcpy(parent, "bus");
    SensorConfigEpoch::advance();
    bool suspended = false;
    Schedule::delayed = [&](uint32_t) {
        if (!pm.suspended) {
            assert(cache.activeCount() == 1);
            pm.suspended = true;
            return;
        }
        const auto live = status();
        assert(live["batteryV"].isNull() && live["sensors"]["battery"]["fault"] == "BUSY");
        assert(!cache.activeCount());
        suspended = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(suspended);
    pm.suspended = false;
    for (int fault = 0; fault < 3; ++fault) {
        Wire.failStatus = fault == 0;
        Wire.overflow = fault == 1;
        Wire.readyAfterMs = fault == 2 ? 600 : 300;
        bool rejected = false;
        Schedule::delayed = [&](uint32_t) {
            const auto live = status();
            assert(live["batteryV"].isNull() && live["sensors"]["battery"]["valid"] == false);
            if (live["sensors"]["battery"]["fault"] != "BUS") return;
            rejected = true;
            pollRobotSensors(false);
        };
        pollRobotSensors(true);
        Schedule::run();
        assert(rejected && blockingDelays == delays && cache.activeCount() == 0);
    }
    Wire.readyAfterMs = 300;
    bool recovered = false;
    Schedule::delayed = [&](uint32_t) {
        if (millis() - Wire.triggered <= 300) return;
        assert(status()["batteryV"] == 7.75f);
        // A regular rule reading this exact cached sample must retain the
        // shared driver after the robot is disabled.
        JsonDocument params;
        buildSensorDriverParams(params, pack, 1, 2, 400000);
        char encoded[513];
        assert(serializeJson(params, encoded, sizeof(encoded)) < sizeof(encoded));
        const auto transactions = Wire.triggers;
        float value = NAN;
        String unit, error;
        assert(cache.readChannel("pack", "INA226", 1, encoded, "voltage",
                                 value, unit, error, 100));
        assert(value == 7.75f && unit == "V" && transactions == Wire.triggers);
        recovered = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(recovered && !Schedule::allocated && blockingDelays == delays);
    assert(cache.activeCount() == 1);
    cache.releaseAll();

    // A finished scan has no in-flight token but can still hold the driver's
    // address. Suspend before the next sample deadline, then re-admit without
    // restarting the task. No cached voltage or motion grant may survive.
    const auto clients = bus.clientCount();
    enum class Loss { Peripheral, Feature, Parent };
    for (auto loss : {Loss::Peripheral, Loss::Feature, Loss::Parent}) {
        const unsigned triggers = Wire.triggers;
        unsigned stage = 0;
        Schedule::delayed = [&](uint32_t interval) {
            assert(interval <= 10);
            const auto live = status();
            const auto b = live["sensors"]["battery"];
            if (stage == 1) {
                assert(live["batteryV"].isNull() && b["valid"] == false && b["fault"] == "BUSY");
                assert(Wire.triggers == triggers + 1 && !cache.activeCount() && bus.clientCount() == clients);
                pm.suspended = false;
                pm.parentSuspended = false;
                RuntimeFeatureManager::instance().enabled = true;
                stage = 2;
                return;
            }
            if (live["batteryV"].isNull()) return;
            assert(live["batteryV"] == 7.75f && b["motionAllowed"] == false);
            assert(cache.activeCount() == 1 && bus.clientCount() == clients + 1);
            if (!stage) {
                assert(b["sequence"] == 1);
                if (loss == Loss::Peripheral) pm.suspended = true;
                else if (loss == Loss::Parent) pm.parentSuspended = true;
                else RuntimeFeatureManager::instance().enabled = false;
                stage = 1;
                return;
            }
            assert(stage == 2 && Wire.triggers == triggers + 2 && b["sequence"] == 2);
            stage = 3;
            pollRobotSensors(false);
        };
        pollRobotSensors(true);
        Schedule::run();
        assert(stage == 3 && !cache.activeCount() && bus.clientCount() == clients);
    }

    // Deny the bus at cold start, then again while cancelling a pending
    // conversion. Keep the owner and address until cleanup is confirmed.
    const auto triggers = Wire.triggers;
    bool refused = false, cleaning = false;
    denySensorBus = true;
    Schedule::delayed = [&](uint32_t interval) {
        assert(status()["batteryV"].isNull() && !sensorBusWaits);
        if (interval >= 1000) {
            assert(status()["sensors"]["reason"] == "SENSOR_CLEANUP_PENDING");
            assert(cache.activeCount() == 1 && Wire.triggers == triggers + 1);
            pollRobotSensors(true);
            assert(!Schedule::queued);
            denySensorBus = false;
            cleaning = true;
            return;
        }
        if (!refused) {
            assert(!cache.activeCount() && Wire.triggers == triggers);
            denySensorBus = false;
            refused = true;
            return;
        }
        if (Wire.triggers == triggers) return;
        assert(cache.activeCount() == 1 && bus.clientCount() == clients + 1);
        denySensorBus = true;
        SensorConfigEpoch::advance();
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(refused && cleaning && !cache.activeCount() && bus.clientCount() == clients);
    assert(!robotSensorsBusy());
    assert(!Schedule::allocated && !sensorBusWaits && blockingDelays == delays);
    pollRobotSensors(false);
    cacheCompatibilityCases(pack);
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
struct PackSafety final : RobotBatteryInterlock {
    uint64_t edge = 0;
    bool authorized = true;
    bool approved(uint32_t revision, const SenseBatteryConfig& b) const override {
        return authorized && revision && !std::strcmp(b.peripheralId, "pack") &&
               b.tripV == 6 && b.recoverV == 7 && b.divider == 4;
    }
    uint64_t localResetUs() const override { return edge; }
};

void batteryAlarm() {
    static PackSafety safety;
    assert(installRobotBatteryInterlock(safety) && !installRobotBatteryInterlock(safety));
    JsonDocument requested = draft(config()["revision"].as<uint32_t>());
    requested.remove("imu");
    requested.remove("lidar");
    requested["battery"]["alpha"] = 1;
    assert(save(requested)["readback"] == true);
    assert(!robotBatteryMotionAllowed());
    auto& rules = PeriphExecManager::getInstance();
    const auto sent = rules.dispatched;
    UartEventOrigin incident;
    int stage = 0;
    Schedule::delayed = [&](uint32_t) {
        BatterySample sample;
        assert(readRobotBattery(sample));
        pollRobotSensorEvents();
        pollRobotSensorEvents();
        if (stage == 0) {
            assert(!sample.low && !sample.motionAllowed);
            safety.edge = esp_timer_get_time();
            ++stage;
        } else if (stage == 1) {
            assert(robotBatteryMotionAllowed() && sample.motionAllowed);
            pm.adc.pinVoltage = 1.5f;
            ++stage;
        } else if (stage == 2) {
            if (!sample.low) return;
            assert(sample.instantV == 6 && !robotBatteryMotionAllowed());
            assert(rules.dispatched == sent + 1 && rules.event == "robot:batteryLow");
            incident = rules.origin;
            assert(robotSensorEventCurrent(incident));
            assert(!incident.unbound() && !incident.matches(incident.configEpoch, incident.receiveGeneration));
            auto forged = incident;
            forged.sensorSource = 0;
            assert(!robotSensorEventCurrent(forged));
            pm.adc.pinVoltage = 2;
            ++stage;
        } else if (stage == 3) {
            if (sample.low) return;
            assert(!robotSensorEventCurrent(incident) && rules.dispatched == sent + 1);
            assert(!robotBatteryMotionAllowed()); // the old edge must not restart motion
            safety.edge = esp_timer_get_time();
            ++stage;
        } else if (stage == 4) {
            assert(robotBatteryMotionAllowed());
            safety.authorized = false;
            ++stage;
        } else if (stage == 5) {
            assert(!robotBatteryMotionAllowed());
            safety.authorized = true;
            ++stage;
        } else if (stage == 6) {
            assert(!robotBatteryMotionAllowed());
            safety.edge = esp_timer_get_time();
            ++stage;
        } else {
            assert(robotBatteryMotionAllowed());
            fakeMs += 200;
            assert(!readRobotBattery(sample) && !robotBatteryMotionAllowed() && std::isnan(sample.volts));
            pollRobotSensors(false);
            ++stage;
        }
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(stage == 8 && !robotSensorsGeneration());
    pollRobotSensors(false);
    JsonDocument clear;
    clear["revision"] = config()["revision"];
    assert(save(clear)["readback"] == true && !robotBatteryMotionAllowed());
}
#endif

void sensorExtensions() {
    assert(!robotSensorsGeneration());
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    auto request = draft();
    request.remove("battery");
    assert(installRobotSensorVerifier(+[](const char*, const PeripheralConfig&, uint8_t, const PeripheralConfig*) {
        return true;
    }));
#if FASTBEE_ENABLE_IMU_ICM42670P
    bias(request);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    request["lidar"]["sectorIndex"] = 7;
    request["lidar"]["tripMm"] = 800;
    pm.receive = replay;
#endif
    request["dryRun"] = true;
    assert(save(request)["revision"] == 0 && !storage.writes);
    request.remove("dryRun");
    assert(save(request)["readback"] == true && storage.writes == 1);
    request["revision"] = 1;
    assert(save(request)["revision"] == 1 && storage.writes == 1);
    auto restored = config();
    // Compare the exact persisted JSON and the complete response to the
    // wire document. A C++ double literal and ArduinoJson's decimal reader
    // need not produce identical doubles even for the same JSON token.
    std::string wire;
    serializeJson(request, wire);
    assert(storage.primary == wire);
    JsonDocument expected;
    assert(!deserializeJson(expected, wire));
    assert(restored.as<JsonVariantConst>() == expected.as<JsonVariantConst>());
#if FASTBEE_ENABLE_IMU_ICM42670P
    // No tolerance at the actual calibration precision. A single float
    // step must invalidate the selection even when all other fields match.
    for (const auto* key : {"ax", "ay", "az", "gx", "gy", "gz"}) {
        const JsonVariantConst value = restored["imu"]["bias"][key];
        assert(value.is<float>() && value.as<float>() == request["imu"]["bias"][key].as<float>());
    }
    Sensors::Selection actual;
    uint32_t scratch = 0;
    assert(!Sensors::load(actual, scratch) && actual.imu.bias.calibrated);
    auto changed = actual;
    changed.imu.bias.gyroRadps[0] = std::nextafter(actual.imu.bias.gyroRadps[0], 0.0f);
    assert(!Sensors::sameSelection(actual, changed));
#endif
    // Use the boot recovery path for acquisition, including the streaming
    // reader on boards without PSRAM, after the independent DOM check.
    preloadRobotSensors();
    const auto started = millis();
    bool sampled = false;
    Schedule::delayed = [&](uint32_t) {
        Wire.regs[0x39] = 1;
        if (millis() - started < 115) return;
        assert(robotSensorsGeneration());
#if FASTBEE_ENABLE_IMU_ICM42670P
        ImuSample sample;
        assert(readRobotImu(sample) && sample.calibrated);
        assert(std::fabs(sample.accelMps2[0] - (9.80665f - 0.25f)) < 0.001f);
        assert(sample.accelMps2[1] == 0.75f && sample.gyroRadps[0] == 0.01f);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        LidarSample sectors;
        assert(readRobotLidar(sectors) && !sectors.minMm[0] && sectors.minMm[7] == 800);
        auto live = status();
        assert(live["sensors"]["lidar"]["alarm"] == true);
        auto& rules = PeriphExecManager::getInstance();
        pollRobotSensorEvents();
        pollRobotSensorEvents();
        assert(rules.dispatched == 1 && rules.event == "robot:lidarNear" && robotSensorEventCurrent(rules.origin));
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
        static LidarScan scan;
        assert(readRobotScan(scan) && scan.sequence == sectors.sequence && scan.sampledMs == sectors.sampledMs);
        assert(std::isnan(scan.rangesM[0]) && std::fabs(scan.rangesM[340] - 0.8f) < 0.001f);
#endif
        UartReceiveFault::disarm(1, pm.generation);
        assert(!readRobotLidar(sectors) && !robotSensorEventCurrent(rules.origin));
        assert(status()["sensors"]["lidar"]["alarm"].isNull());
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
        assert(!readRobotScan(scan) && !scan.valid && std::isnan(scan.rangesM[340]));
#endif
#endif
        SensorConfigEpoch::advance();
        assert(!robotSensorsGeneration());
#if FASTBEE_ENABLE_IMU_ICM42670P
        assert(!readRobotImu(sample) && !sample.valid && !sample.calibrated);
#endif
        sampled = true;
        pollRobotSensors(false);
    };
    pollRobotSensors(true);
    Schedule::run();
    assert(sampled && !scanAllocations && !robotSensorsBusy());
    pollRobotSensors(false);
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    batteryAlarm();
#endif
}
}  // namespace

int main(int argc, char**) {
    pollRobotSensors(true);
    assert(!Schedule::queued);  // budget not checked yet
    FeatureBudgetRegistryAccess::markChecked();
    fixtures();
    if (argc > 1) {
        sensorExtensions();
        return 0;
    }
#if !FASTBEE_USE_PSRAM
    streamCases();
#endif
    setupRecoveryCases();
    preflightCases();
    persistenceCases();
    lifecycleCases();
#if FASTBEE_ENABLE_I2C_SENSORS && FASTBEE_ENABLE_ROBOT_BATTERY
    inaCases();
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    assert(bus.clientCount() == 1 && bus.release(&pm));
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    assert(physical.owned() && physical.releaseAfterStop());
    UartReceiveFault::disarm(1, pm.generation);
#endif
    assert(!scanAllocations && !Schedule::queued);
    return 0;
}
#else
int main() { return 0; }
#endif
