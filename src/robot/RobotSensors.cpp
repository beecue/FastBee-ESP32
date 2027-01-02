#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200

#include "RobotSensorsConfig.h"
#include "RobotSensorsBattery.h"
#include "robot/RobotSensorEvents.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include <esp_timer.h>
#endif
#include "robot/SenseServices.h"
#include "core/FeatureBudget.h"
#include "core/MemoryBudget.h"
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "core/RuntimeResourceSnapshot.h"
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include "peripherals/drivers/INA226Driver.h"
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
#include "core/UartReceiveFault.h"
#endif
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#if FASTBEE_USE_PSRAM
#include <esp_heap_caps.h>
#endif
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include <variant>
#endif

namespace FastBee::Robot {
namespace {
using Sensors::Selection;
using Sensors::FreeFloor;
using Sensors::BlockFloor;
using Sensors::RecoveryScratch;
// ESP-IDF stack sizes and watermarks are bytes. Reserve one stack for the
// entire selection, including slow INA conversions. The 6 KiB trial target
// also has to cover heap allocations and cold driver initialization.
constexpr uint32_t StackBytes = 4096;
// Use the selected SDK's actual control structure sizes. Keep a separate
// allowance for allocation rounding, task storage and transient small blocks.
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
constexpr uint32_t TaskBytes = StackBytes + sizeof(StaticTask_t) + 128;
[[maybe_unused]] constexpr uint32_t MutexBytes = sizeof(StaticSemaphore_t);
#else
constexpr uint32_t TaskBytes = StackBytes + 1024;
[[maybe_unused]] constexpr uint32_t MutexBytes = 128;
#endif
// The setup read, PM snapshot and live drivers have disjoint lifetimes.
// Preserve admission headroom independently of the estimated live bytes.
constexpr uint32_t AdmissionScratch = 1536;
constexpr uint32_t SetupScratch = 4096;
#if FASTBEE_ENABLE_IMU_ICM42670P
constexpr uint32_t PreflightReserve = sizeof(I2CResourceSnapshot) + 128;
#else
constexpr uint32_t PreflightReserve = 0;
#endif
constexpr uint32_t StartupScratch = PreflightReserve > 256 ? PreflightReserve : 256;
constexpr uint32_t StackReserve = 1024;
constexpr uint32_t RetryMs = 1000;
constexpr uint32_t TargetBytes = 6 * 1024;
#if FASTBEE_USE_PSRAM
constexpr uint32_t ExternalFloor = 262144;
#endif

template <typename T>
struct Reading {
    uint32_t maxAgeMs = 0;  // Zero means unselected.
    T sample{};
};

struct Report {
    uint32_t generation = 0, epoch = 0, revision = 0;
    uint32_t loadPeak = 0, startupEstimate = 0, acquisitionEstimate = 0, admission = 0;
    const char* reason = nullptr;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    Reading<BatterySample> battery;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    Reading<ImuSample> imu;
    uint32_t missed = 0, maxGapMs = 0;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    Reading<LidarSample> lidar;
    uint32_t receiveGeneration = 0;
    uint8_t port = 0;
    uint8_t sectorIndex = 0;
    uint16_t tripMm = 0;
    uint32_t overruns = 0, badCrc = 0;
#endif
};

// Only setup and a successful transactional readback publish a selection.
// Revalidate all PM bindings in the worker, even on a warm restart.
struct Confirmed {
    const char* error = nullptr;
    Selection selection;
    uint32_t loadPeak = 0, failedAt = 0, admission = 0, failedEstimate = 0;
    uint16_t delayMs = 0;
    bool ready = false;
};
static_assert(std::is_trivially_copyable<Confirmed>::value && sizeof(Confirmed) <= 320);
// Copy fixed-size data only. No heap-backed pthread mutex, I/O,
// logging, conversion, callbacks or hardware access in this critical section.
static_assert(std::is_trivially_copyable<Report>::value && sizeof(Report) <= 320);
portMUX_TYPE reportLock = portMUX_INITIALIZER_UNLOCKED;
Report latest;
uint32_t sourceRun = 0;
Confirmed confirmed;
#if FASTBEE_ENABLE_ROBOT_BATTERY
std::atomic<RobotBatteryInterlock*> batterySafety{nullptr};
bool packRequired = false; // Once selected, deleting it never clears a lockout.
uint32_t lowIncident = 0;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
uint32_t nearIncident = 0;
#endif
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
// One extra PSRAM frame within the reserved 16 KiB. Consumers never touch
// the parser's two buffers, block the UART worker or hold a spinlock for 3 KiB.
std::atomic_flag scanBusy = ATOMIC_FLAG_INIT;
LidarScan* scanCache = nullptr;
#endif
std::atomic<TaskHandle_t> retiring{nullptr};
std::atomic<bool> enabled{false}, workerLive{false}, cleaning{false}, unconfirmed{false};
std::atomic<uint32_t> requested{1}, idle{0}, idleEpoch{0};
std::atomic<bool> preparing{false};
std::atomic<uint32_t> stackMinFree{UINT32_MAX};
struct RetrySchedule {
    uint32_t previous = 0, lastAttempt = 0, retryAfter = RetryMs;
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    std::atomic<uint32_t> freeAtLaunch{0};
#endif
};
RetrySchedule schedule;

// Include the entire sensor service, not just the last change to its cache.
// Round separately linked small globals to a word. Hardware managers and
// their existing shared tables are part of the base firmware.
constexpr uint32_t wordBytes(size_t bytes) { return (bytes + 3u) & ~3u; }
constexpr uint32_t FixedBytes = sizeof(confirmed) + sizeof(latest) + sizeof(reportLock) + sizeof(sourceRun) +
    sizeof(retiring) + sizeof(schedule) + sizeof(requested) + sizeof(idle) + sizeof(idleEpoch) +
    sizeof(stackMinFree) + wordBytes(sizeof(enabled)) + wordBytes(sizeof(workerLive)) +
    wordBytes(sizeof(cleaning)) + wordBytes(sizeof(unconfirmed)) + wordBytes(sizeof(preparing))
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    + sizeof(std::atomic<RobotSensorVerifier>)
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    + sizeof(std::atomic<uint32_t>) + sizeof(const uint8_t*) + sizeof(nearIncident) + sizeof(uint32_t)
#endif
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    + sizeof(scanCache) + wordBytes(sizeof(scanBusy))
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    + sizeof(batterySafety) + wordBytes(sizeof(packRequired)) + sizeof(lowIncident) + sizeof(uint32_t)
#endif
    ;

// Keep the full free/contiguous-block admission guard. Within it limit the
// actual open-file delta separately, since the fixed data is already resident.
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS && \
    defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
// Open can allocate and release temporary path/descriptor storage before
// the decoder sees the handle. Allow for that separately from concurrent
// pressure. These are estimates, not an upper bound on VFS internals.
// A build with lidar has its own additional static buffers and budget.
// Keep its previous read limit rather than starving its file descriptor.
constexpr uint32_t OpenAllowance = FASTBEE_ENABLE_LIDAR_MS200 ? 0 : 128;
constexpr uint32_t ConcurrentReserve = FASTBEE_ENABLE_LIDAR_MS200 ? 0 : 192;
constexpr uint32_t ReservedBytes = TaskBytes + FixedBytes + OpenAllowance + ConcurrentReserve;
constexpr uint32_t RemainingBytes = ReservedBytes < TargetBytes ? TargetBytes - ReservedBytes : 0;
constexpr uint32_t StreamLimit = RemainingBytes < RecoveryScratch ? RemainingBytes : RecoveryScratch;
#else
constexpr uint32_t OpenAllowance = 0;
constexpr uint32_t ConcurrentReserve = 0;
constexpr uint32_t StreamLimit = RecoveryScratch;
#endif

bool stackHealthy() {
#if defined(ESP_PLATFORM) && INCLUDE_uxTaskGetStackHighWaterMark == 1
    const auto bytes = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    stackMinFree.store(bytes);
    return bytes >= StackReserve;
#else
    return true;  // No observation. Never synthesize a watermark.
#endif
}

bool checkStack(Report& report) {
    if (stackHealthy()) return true;
    report.reason = "SENSOR_STACK_LOW";
    // Retry only after a selection change or a deliberate disable/re-enable.
    idleEpoch.store(0);
    idle.store(report.generation);
    return false;
}

bool current(uint32_t generation) {
    return enabled.load() && !unconfirmed.load() && generation != UINT32_MAX &&
           requested.load() == generation;
}

bool current(uint32_t generation, uint32_t epoch) {
    return current(generation) && SensorConfigEpoch::matches(epoch);
}

#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
// Odd values designate continuous alarms. A missed acquisition interval
// retires an alarm even if the first fresh sample is also low/near.
template <typename T>
void updateIncident(uint32_t& id, bool asserted, const Reading<T>& next,
                    const Reading<T>& previous, bool changed) {
    if (id == UINT32_MAX) return;
    if ((id & 1) && (!asserted || changed ||
        next.sample.sampledMs - previous.sample.sampledMs >= previous.maxAgeMs)) ++id;
    if (asserted && !(id & 1)) ++id;
}
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
bool sectorKnown(const Report& report) {
    const auto& sample = report.lidar.sample;
    return report.tripMm && sample.valid && report.sectorIndex < sample.sectors &&
           sample.minMm[report.sectorIndex];
}
bool near(const Report& report) {
    return sectorKnown(report) && report.lidar.sample.minMm[report.sectorIndex] <= report.tripMm;
}
bool uartCurrent(const Report& report) {
    return senseUartBound(report.receiveGeneration) &&
           UartReceiveFault::healthy(report.port, report.receiveGeneration);
}
#endif

void publish(const Report& report) {
    portENTER_CRITICAL(&reportLock);
    const bool changed = latest.reason || report.generation != latest.generation || report.epoch != latest.epoch;
    // A driver retry can reset its sequence without changing the config.
    // Never splice that new sequence into an existing telemetry session.
    if (changed && !report.reason && sourceRun != UINT32_MAX) ++sourceRun;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    updateIncident(lowIncident, !report.reason && report.battery.sample.valid && report.battery.sample.low,
                   report.battery, latest.battery, changed);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    updateIncident(nearIncident, !report.reason && near(report), report.lidar, latest.lidar, changed);
#endif
    latest = report;
    portEXIT_CRITICAL(&reportLock);
}

bool snapshot(Selection& selection, uint32_t& peak) {
    portENTER_CRITICAL(&reportLock);
    const bool ready = confirmed.ready;
    if (ready) selection = confirmed.selection;
    peak = confirmed.loadPeak;
    portEXIT_CRITICAL(&reportLock);
    return ready;
}

enum class RetrySource { Setup, Worker, Admission };

void deferRetry(const char* reason, uint32_t peak, RetrySource source, uint32_t estimate = 0) {
    const uint32_t now = millis();
    const bool admission = source == RetrySource::Admission;
    portENTER_CRITICAL(&reportLock);
    if (!confirmed.ready || admission) {
        confirmed.error = reason;
        if (!admission) {
            confirmed.loadPeak = peak;
            confirmed.failedEstimate = estimate;
        }
        confirmed.failedAt = now;
        const uint32_t next = admission || !confirmed.delayMs ? RetryMs : 2 * confirmed.delayMs;
        confirmed.delayMs = static_cast<uint16_t>(next > 30000 ? 30000 : next);
    }
    portEXIT_CRITICAL(&reportLock);
}

uint32_t externalBytes([[maybe_unused]] const Selection& selection) {
#if FASTBEE_ENABLE_LIDAR_MS200
    if (selection.lidar.fullScan) return 16384;
#endif
    return 0;
}

// Do not put another full selection on the framework loop stack. The
// worker makes the only full copy, after it owns the activation.
uint32_t startupRequirements(Report& report, uint32_t& external) {
    const uint32_t now = millis();
    portENTER_CRITICAL(&reportLock);
    const uint32_t elapsed = now - confirmed.failedAt;
    const uint32_t wait = elapsed < confirmed.delayMs ? confirmed.delayMs - elapsed : 0;
    report.revision = confirmed.ready ? confirmed.selection.revision : 0;
    report.admission = confirmed.ready ? confirmed.admission : TaskBytes + RecoveryScratch;
    report.loadPeak = confirmed.loadPeak;
    report.startupEstimate = confirmed.ready
        ? confirmed.loadPeak + (confirmed.loadPeak ? OpenAllowance : 0) : confirmed.failedEstimate;
    external = confirmed.ready ? externalBytes(confirmed.selection) : 0;
    if (wait) report.reason = confirmed.error;
    portEXIT_CRITICAL(&reportLock);
    return wait;
}

void pauseMs(uint32_t interval) {
    const TickType_t ticks = pdMS_TO_TICKS(interval);
    vTaskDelay(ticks ? ticks : 1);
}

bool headroom(uint32_t internal, uint32_t external = 0, uint32_t* available = nullptr) {
    const uint32_t free = MemoryBudget::dram8Free();
    if (available) *available = free;
    if (free < FreeFloor + internal ||
        MemoryBudget::dram8Largest() < BlockFloor + internal) return false;
#if FASTBEE_USE_PSRAM
    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < ExternalFloor + external ||
        heap_caps_get_largest_free_block(caps) < external) return false;
#else
    (void)external;
#endif
    return true;
}

#if FASTBEE_ENABLE_ROBOT_BATTERY
uint32_t batteryPeriod(const SenseBatteryConfig& b) {
    const uint32_t interval = b.maxAgeMs / 2;
    return interval < 10 ? 10 : interval > 100 ? 100 : interval;
}

struct BatteryDevice {
    SenseBattery battery;
    uint32_t due = 0;
    uint64_t recoveredUs = 0;
#if FASTBEE_ENABLE_I2C_SENSORS
    Sensors::InaInput ina;
#endif

    const char* begin(const SenseBatteryConfig& config) {
        if (!battery.begin(config)) return "BATTERY_INVALID";
        due = millis();
#if FASTBEE_ENABLE_I2C_SENSORS
        if (config.source == BatterySource::Ina226) return ina.begin(config);
#endif
        return nullptr;
    }

    void poll() {
        const bool sampleDue = static_cast<int32_t>(millis() - due) >= 0;
#if FASTBEE_ENABLE_I2C_SENSORS
        if (battery.config().source == BatterySource::Ina226) {
            if (ina.step(battery, sampleDue)) return;
        } else
#endif
        {
            if (!sampleDue) return;
            sampleBattery(battery);
        }
        // No catch-up bursts after a long conversion or a lost bus.
        due = millis() + batteryPeriod(battery.config());
    }

    BatterySample reviewed(uint32_t revision) {
        const uint32_t now = millis();
        auto sample = battery.snapshot(now);
        const auto* safety = batterySafety.load();
        const auto& pack = battery.config();
        if (!sample.valid || sample.low || !safety || !safety->approved(revision, pack)) {
            battery.inhibit();
            recoveredUs = 0;
            sample.motionAllowed = false;
        } else if (!sample.motionAllowed) {
            // Authorization loss, undervoltage or a sampling gap requires a
            // new physical edge AFTER a healthy pair of voltage readings.
            const uint64_t stamp = esp_timer_get_time();
            if (sample.instantV < pack.recoverV || sample.volts < pack.recoverV) recoveredUs = 0;
            else if (!recoveredUs) recoveredUs = stamp;
            const auto edge = safety->localResetUs();
            sample.motionAllowed = recoveredUs && edge > recoveredUs && edge <= stamp &&
                stamp - edge < uint64_t(pack.maxAgeMs) * 1000 && battery.acknowledge(millis());
            if (sample.motionAllowed) recoveredUs = 0;
        }
        return sample;
    }

    bool close() {
#if FASTBEE_ENABLE_I2C_SENSORS
        if (battery.config().source == BatterySource::Ina226 && !ina.close()) return false;
#endif
        battery.end();
        return true;
    }
};
#endif

#if FASTBEE_ENABLE_IMU_ICM42670P
struct ImuDevice {
    SenseI2c bus;
    SenseImu imu;
};
#if FASTBEE_ENABLE_ROBOT_BATTERY
// Fixed service objects only. Cache and startup scratch are accounted for
// separately, using the larger phase instead of adding disjoint lifetimes.
static_assert(TaskBytes + sizeof(ImuDevice) + sizeof(BatteryDevice) <= 6 * 1024,
              "The fixed IMU and battery service footprint exceeds the trial budget");
#endif
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
struct LidarDevice {
    SenseLidar lidar;
    SenseUart uart;
};
#endif

struct Acquisition {
#if FASTBEE_ENABLE_ROBOT_BATTERY
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_I2C_SENSORS
    BatteryDevice* battery = nullptr;  // Borrowed until close() succeeds.
#else
    std::unique_ptr<BatteryDevice> battery;
#endif
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    // The worker needs either an admission snapshot or a live IMU. They
    // never coexist. Keep a stable address until the bus releases its lease.
    std::variant<Selection, ImuDevice> slot;
    static_assert(sizeof(slot) <= (sizeof(Selection) > sizeof(ImuDevice) ? sizeof(Selection) : sizeof(ImuDevice)) +
                                  alignof(decltype(slot)), "Keep a single worker slot");
    ImuDevice* imu = nullptr;
    static constexpr bool ImuConsumesSelection = true;
#else
    std::unique_ptr<ImuDevice> imu;
    static constexpr bool ImuConsumesSelection = false;
#endif
    uint32_t imuDue = 0;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    std::unique_ptr<LidarDevice> lidar;
#endif

#if FASTBEE_ENABLE_IMU_ICM42670P
    const char* startImu(const Selection& s, Report& report) {
        if (s.imu.busId[0]) {
            if (!current(report.generation, s.epoch)) return "PERIPHERAL_CHANGED";
            report.imu.maxAgeMs = s.imu.maxAgeMs;
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
            // Last consumer of s. After emplace its lifetime has ended.
            SenseImuConfig config{};
            static_assert(sizeof(config.busId) == sizeof(s.imu.busId) &&
                          sizeof(config.int1Id) == sizeof(s.imu.int1Id));
            std::memcpy(config.busId, s.imu.busId, sizeof(config.busId));
            std::memcpy(config.int1Id, s.imu.int1Id, sizeof(config.int1Id));
            config.epoch = s.epoch;
            config.maxAgeMs = s.imu.maxAgeMs;
            config.gyroDps = s.imu.gyroDps;
            config.address = s.imu.address;
            config.accelG = s.imu.accelG;
            config.bias = s.imu.bias;
            imu = &slot.emplace<ImuDevice>();
            if (!checkStack(report)) return report.reason;
            if (!current(report.generation, config.epoch)) return "PERIPHERAL_CHANGED";
#else
            const SenseImuConfig& config = s.imu;
            imu.reset(new (std::nothrow) ImuDevice);
            if (!imu) return "NO_MEMORY";
#endif
            if (!imu->imu.begin(config, imu->bus, millis())) {
                report.imu.sample = imu->imu.snapshot(millis());
                if (report.imu.sample.fault == SenseFault::Identity) return "IMU_IDENTITY_MISMATCH";
                return "IMU_START_FAILED";
            }
            imuDue = millis();
        }
        return nullptr;
    }
#endif

    const char* start(const Selection& s, Report& report) {
        if (!current(report.generation, s.epoch)) return "PERIPHERAL_CHANGED";
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (s.battery.peripheralId[0]) {
            report.battery.maxAgeMs = s.battery.maxAgeMs;
#if FASTBEE_USE_PSRAM || !FASTBEE_ENABLE_IMU_ICM42670P || !FASTBEE_ENABLE_I2C_SENSORS
            battery.reset(new (std::nothrow) BatteryDevice);
#endif
            if (!battery) return "NO_MEMORY";
            if (const char* error = battery->begin(s.battery)) return error;
        }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if constexpr (!ImuConsumesSelection) {
            if (const auto error = startImu(s, report)) return error;
        }
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        if (s.uartId[0]) {
            if (!current(report.generation, s.epoch)) return "PERIPHERAL_CHANGED";
            report.lidar.maxAgeMs = s.lidar.maxAgeMs;
            report.receiveGeneration = s.receiveGeneration;
            report.port = s.port;
            report.sectorIndex = s.sectorIndex;
            report.tripMm = s.tripMm;
            lidar.reset(new (std::nothrow) LidarDevice);
            if (!lidar) return "NO_MEMORY";
            if (!lidar->lidar.begin(s.lidar)) return "LIDAR_START_FAILED";
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
            if (s.lidar.fullScan) {
                static_assert(3 * sizeof(LidarScan) <= 16384);
                void* frame = heap_caps_malloc(sizeof(LidarScan), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!frame) return "NO_MEMORY";
                if (scanBusy.test_and_set(std::memory_order_acquire)) {
                    heap_caps_free(frame);
                    return "LIDAR_SCAN_BUSY";
                }
                scanCache = new (frame) LidarScan{};
                scanBusy.clear(std::memory_order_release);
            }
#endif
            if (!lidar->uart.begin(lidar->lidar, s.uartId, s.epoch, s.port, s.receiveGeneration))
                return "LIDAR_UART_BUSY";
        }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if constexpr (ImuConsumesSelection) {
            if (const auto error = startImu(s, report)) return error;
        }
#endif
        return headroom(0) ? nullptr : "NO_MEMORY";
    }

    void sample(Report& report) {
#if FASTBEE_ENABLE_LIDAR_MS200
        if (lidar) {
            lidar->uart.poll(millis());
            report.lidar.sample = lidar->lidar.snapshot(millis());
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
            if (report.lidar.sample.valid && !scanBusy.test_and_set(std::memory_order_acquire)) {
                if (scanCache && scanCache->sequence != report.lidar.sample.sequence &&
                    !lidar->lidar.copyScan(millis(), *scanCache))
                    report.lidar.sample = lidar->lidar.snapshot(millis());
                scanBusy.clear(std::memory_order_release);
            }
#endif
            report.overruns = lidar->lidar.stats().overruns;
            report.badCrc = lidar->lidar.stats().badCrc;
            // A revoked stream cannot heal in place. Release the consumer,
            // then re-run admission. Only PM can restart the physical UART.
            if (!lidar->uart.current()) {
                report.reason = "LIDAR_UART_REVOKED";
                return;
            }
        }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if (imu && current(report.generation, report.epoch)) {
            const uint32_t now = millis();
            if (static_cast<int32_t>(now - imuDue) >= 0) {
                imuDue = now + 20;
                imu->imu.poll(now);
            }
            report.imu.sample = imu->imu.snapshot(millis());
            report.missed = imu->imu.missed();
            report.maxGapMs = imu->imu.maxGapMs();
            if (imu->imu.needsRestart()) {
                report.reason = "IMU_MODE_CHANGED";
                return;
            }
        }
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (battery && current(report.generation, report.epoch)) {
            battery->poll();
            report.battery.sample = battery->reviewed(report.revision);
        }
#endif
    }

    // Failed teardown retains both the driver and its owner. No new activation
    // may borrow the bus or launch a second decoder until it really stops.
    bool close([[maybe_unused]] uint32_t* warmup = nullptr) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (battery && battery->close()) battery = nullptr;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        if (lidar && lidar->uart.end()) {
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
            if (scanBusy.test_and_set(std::memory_order_acquire)) return false;
            auto* release = scanCache;
            scanCache = nullptr;
            scanBusy.clear(std::memory_order_release);
            if (release) {
                release->~LidarScan();
                heap_caps_free(release);
            }
#endif
            lidar->lidar.end();
            lidar.reset();
        }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if (imu && imu->imu.end(millis())) imu = nullptr;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (battery) return false;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        if (lidar) return false;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
        if (imu) {
            if (warmup) *warmup = imu->imu.warmupRemainingMs(millis());
            return false;
        }
#endif
        return true;
    }
};

uint32_t acquisitionBytes(const Selection& s, [[maybe_unused]] bool admission = false) {
    uint32_t live = 0;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (s.battery.peripheralId[0]) {
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_I2C_SENSORS
        // The object occupies the existing task stack after file close.
        // Preserve the previous admission requirement for every selection.
        if (admission) live += sizeof(BatteryDevice);
#else
        live += sizeof(BatteryDevice);
#endif
#if FASTBEE_ENABLE_I2C_SENSORS
        if (s.battery.source == BatterySource::Ina226) {
            // Charge both cache and bus locks even if PM already owns the
            // shared bus. The 192-byte allowance includes heap block overhead.
            // PM owns the parent ID. Resolution scratch is gone by cache init.
            live += SensorDriverCache::managedEntryBytes() + sizeof(INA226Driver) +
                    2 * MutexBytes + 2 * sizeof(s.battery.peripheralId) + 192;
        } else
#endif
        {
            live += 1024;
        }
    }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    if (s.imu.busId[0]) {
        live += 64;  // Keep address/ID scratch even when the IMU uses the stack.
#if FASTBEE_USE_PSRAM || !FASTBEE_ENABLE_ROBOT_BATTERY || !FASTBEE_ENABLE_I2C_SENSORS
        live += sizeof(ImuDevice);
#endif
    }
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    if (s.uartId[0]) live += sizeof(LidarDevice) + 512;
#endif
    return live;
}

constexpr uint32_t peakBytes(uint32_t startup, uint32_t acquisition) {
    return startup > acquisition ? startup : acquisition;
}

uint32_t admissionBytes(const Selection& selection) {
    return peakBytes(peakBytes(AdmissionScratch, StartupScratch), acquisitionBytes(selection, true));
}

// The worker calls this once. In the compact layout the selection occupies
// the same slot that will hold the IMU through the last cleanup attempt.
void start(Acquisition& active, Report& report, uint32_t& before) {
    const auto generation = report.generation;
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    auto& selection = *std::get_if<Selection>(&active.slot);
#else
    Selection selection;
#endif
    const bool cached = snapshot(selection, report.loadPeak);
    // Include allocations made while this job was queued. Stack, TCB and
    // padding are already charged, so count only the excess once.
    const uint32_t workerFree = MemoryBudget::dram8Free();
    before = workerFree;
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    const auto launch = schedule.freeAtLaunch.load();
    if (launch > TaskBytes) before = peakBytes(workerFree, launch - TaskBytes);
#endif
    const uint32_t queued = before - workerFree;
    bool attemptedRead = false;
    if (!cached) {
        // Setup failed or the user first enabled sensors after setup. The
        // exceptional read runs here, never in the framework's poll loop.
        report.loadPeak = 0;
        attemptedRead = queued < StreamLimit && headroom(RecoveryScratch);
        report.reason = attemptedRead
            ? Sensors::load(selection, report.loadPeak, true, StreamLimit - queued) : "NO_MEMORY";
    }
    const uint32_t load = (cached ? 0 : TaskBytes + queued) + report.loadPeak +
                          ((attemptedRead || report.loadPeak) ? OpenAllowance : 0);
    // Only residual pressure overlaps the following phases. The VFS
    // handle and any decoder working storage have already been released.
    const auto afterLoad = cached ? workerFree : MemoryBudget::dram8Free();
    const uint32_t residual = before > afterLoad ? before - afterLoad : 0;
    report.startupEstimate = peakBytes(load, TaskBytes + residual + (report.reason ? 0 : StartupScratch));
    if (report.reason) deferRetry(report.reason, report.loadPeak, RetrySource::Worker, report.startupEstimate);
    report.admission = TaskBytes + (cached ? admissionBytes(selection) : RecoveryScratch);
    if (!checkStack(report) || report.reason || !current(generation)) return;
    report.revision = selection.revision;
    if (selection.empty()) {
        report.reason = "SENSORS_NOT_CONFIGURED";
        idleEpoch.store(0);
        idle.store(generation);
        return;
    }
    report.acquisitionEstimate = TaskBytes + residual + acquisitionBytes(selection);
    report.admission = peakBytes(report.admission, TaskBytes + admissionBytes(selection));
    // A new low after file close or a slow task launch must veto the PM
    // snapshot itself. Recheck again after that snapshot has been released.
    if (!headroom(StartupScratch + ConcurrentReserve)) {
        report.reason = "NO_MEMORY";
        return;
    }
    report.reason = Sensors::preflight(selection);
    checkStack(report);
    report.epoch = selection.epoch;
    if (!report.reason && !Sensors::fits(selection, false)) report.reason = "NO_MEMORY";
    if (report.reason) {
        // A board verifier is immutable for this boot. Retrying an
        // unverified binding each second cannot turn it into a verified one.
        if (!std::strcmp(report.reason, "IMU_MODEL_UNVERIFIED") ||
            !std::strcmp(report.reason, "LIDAR_MODEL_UNVERIFIED")) {
            idleEpoch.store(selection.epoch);
            idle.store(generation);
        }
        return;
    }
#if FASTBEE_USE_PSRAM || !FASTBEE_ENABLE_IMU_ICM42670P || !FASTBEE_ENABLE_ROBOT_BATTERY || !FASTBEE_ENABLE_I2C_SENSORS
    report.reason = active.start(selection, report);
    checkStack(report);
#endif
}

// Keep the largest observed delta, including partial startup or an immediate
// cancellation before the first sample. A concurrent allocation may raise it.
void observeDrivers(Report& report, uint32_t before, uint32_t now = MemoryBudget::dram8Free()) {
    if (!report.acquisitionEstimate) return;
    if (before > now)
        report.acquisitionEstimate = peakBytes(report.acquisitionEstimate, TaskBytes + (before - now));
}

// Keep the battery out of the VFS/decoder and PM preflight call chains.
// The worker retains this frame through the last deferred lease release.
[[gnu::noinline]] void collect(Acquisition& active, Report& report, uint32_t before) {
    const auto generation = report.generation;
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    BatteryDevice battery;
    if (checkStack(report) && current(generation, report.epoch)) {
        auto& selection = *std::get_if<Selection>(&active.slot);
        if (selection.battery.peripheralId[0]) active.battery = &battery;
        report.reason = active.start(selection, report);
        checkStack(report);
    }
#endif
    observeDrivers(report, before);
    uint32_t checked = millis();
    bool first = true;
    while (!report.reason && current(generation, report.epoch)) {
        const uint32_t tick = millis();
        active.sample(report);
        if (report.reason || !current(generation, report.epoch)) {
            if (first) observeDrivers(report, before);
            break;
        }
        if (first || millis() - checked >= 250) {
            first = false;
            checked = millis();
            // Reuse the existing safety sample. The cache and driver may
            // be allocated on a later tick after contention. Preserve any
            // larger system-wide pressure even when a safety check trips.
            uint32_t available = 0;
            const bool healthy = headroom(0, 0, &available);
            observeDrivers(report, before, available);
            checkStack(report);
            if (report.reason) break;
            if (!healthy) {
                report.reason = "NO_MEMORY";
                break;
            }
        }
        publish(report);
        constexpr uint32_t tickMs = FASTBEE_ENABLE_LIDAR_MS200 ? 5 : 10;
        const uint32_t elapsed = millis() - tick;
        pauseMs(elapsed < tickMs ? tickMs - elapsed : 1);
    }
    if (!report.reason) report.reason = "PERIPHERAL_CHANGED";
    publish(report);
    uint32_t warmup = 0;
    if (!active.close(&warmup)) {
        cleaning.store(true);
        do {
            // Only IMU minimum on-time is predictable. Round past a tick
            // boundary once, then end() rechecks both clocks before writes.
            if (warmup) {
                vTaskDelay(pdMS_TO_TICKS(warmup) + 2);
                warmup = 0;
            } else {
                pauseMs(RetryMs);
            }
        } while (!active.close());
        cleaning.store(false);
    }
    if (!checkStack(report)) publish(report);
}

void acquire(uint32_t generation) {
    if (!current(generation)) return;
    Report report;
    report.generation = generation;
    Acquisition active;
    uint32_t before = 0;
    start(active, report, before);
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    // No live device exists yet, including when the stack check failed.
    if (report.reason || !current(generation, report.epoch)) {
        observeDrivers(report, before);
        if (!report.reason) report.reason = "PERIPHERAL_CHANGED";
        publish(report);
        return;
    }
#endif
    collect(active, report, before);
}

void worker(void* context) {
    acquire(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context)));
    // Self-deletion defers freeing the stack to idle. Finish all local
    // destructors first, then let the framework delete a stopped task.
    retiring.store(xTaskGetCurrentTaskHandle());
    vTaskSuspend(nullptr);
}

bool reap() {
    if (!retiring.load()) return false;
    auto handle = retiring.exchange(nullptr);
    if (!handle) return false;
    if (eTaskGetState(handle) != eSuspended) {
        retiring.store(handle);
        return false;
    }
    vTaskDelete(handle);
    workerLive.store(false);
    return true;
}

// The framework loop never enters ConfigStorage, a PM lock or a sensor bus.
uint32_t prepare(uint32_t generation) {
    if (!current(generation)) return RetryMs;
    Report report;
    report.generation = generation;
    uint32_t external = 0;
    if (const auto wait = startupRequirements(report, external)) {
        publish(report);
        return wait;
    }
    stackMinFree.store(UINT32_MAX);
    uint32_t available = 0;
    if (!report.admission) {
        report.reason = "SENSORS_NOT_CONFIGURED";
        idleEpoch.store(0);
        idle.store(generation);
    } else if (!headroom(report.admission, external, &available)) {
        report.reason = "NO_MEMORY";
    } else if (current(generation)) {
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_IMU_ICM42670P && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
        schedule.freeAtLaunch.store(available);
#endif
        workerLive.store(true);
        auto* context = reinterpret_cast<void*>(static_cast<uintptr_t>(generation));
        if (xTaskCreate(worker, "robot-sense", StackBytes, context, 1, nullptr) == pdPASS) return RetryMs;
        workerLive.store(false);
        report.reason = "SENSOR_WORKER_FAILED";
    }
    if (report.reason && report.admission && current(generation))
        deferRetry(report.reason, report.loadPeak, RetrySource::Admission);
    publish(report);
    return RetryMs;
}

const char* faultName(SenseFault fault) {
    switch (fault) {
        case SenseFault::Off: return "OFF";
        case SenseFault::Waiting: return "WAITING";
        case SenseFault::None: return "";
        case SenseFault::Config: return "CONFIG";
        case SenseFault::Busy: return "BUSY";
        case SenseFault::Identity: return "IDENTITY";
        case SenseFault::Bus: return "BUS";
        case SenseFault::Stale: return "STALE";
        case SenseFault::Range: return "RANGE";
        case SenseFault::Order: return "ORDER";
        case SenseFault::Calibration: return "CALIBRATION";
        case SenseFault::Frame: return "FRAME";
        case SenseFault::Crc: return "CRC";
        case SenseFault::NoPoints: return "NO_POINTS";
        case SenseFault::Overrun: return "OVERRUN";
        case SenseFault::Cleanup: return "CLEANUP";
        case SenseFault::Memory: return "MEMORY";
    }
    return "UNKNOWN";
}

template <typename T>
bool describe(JsonObject obj, Reading<T>& reading, const Report& report, uint32_t now) {
    auto& sample = reading.sample;
    const bool valid = !report.reason && reading.maxAgeMs && sample.current(now, reading.maxAgeMs, report.epoch);
    obj["valid"] = valid;
    if (sample.sequence) {
        obj["sequence"] = sample.sequence;
        obj["ageMs"] = now - sample.sampledMs;
    }
    if (reading.maxAgeMs) obj["maxAgeMs"] = reading.maxAgeMs;
    if (!valid) obj["fault"] = report.reason ? report.reason : faultName(sample.fault);
    return valid;
}

}  // namespace

bool Sensors::fits(const Selection& s, bool includeTask) {
    if (s.empty()) return true;
    return headroom((includeTask ? TaskBytes : 0) + admissionBytes(s), externalBytes(s));
}

bool Sensors::needsReadback() {
    return unconfirmed.load();
}

void Sensors::invalidateSelection(bool needsReadback) {
    if (needsReadback) unconfirmed.store(true);
    uint32_t old = requested.load();
    while (old != UINT32_MAX && !requested.compare_exchange_weak(old, old + 1)) {}
}

void Sensors::confirmReadback(const Selection& saved, const uint32_t* loadPeak) {
    // All selection writes hold ConfigStorage's transaction lock. Setup is
    // serialized before polling. Compare strings outside the spinlock.
    const bool changed = !confirmed.ready || !sameSelection(confirmed.selection, saved);
    const uint32_t admission = saved.empty() ? 0 : TaskBytes + admissionBytes(saved);
    if (changed && (confirmed.ready || !loadPeak) && !unconfirmed.load()) invalidateSelection(true);
    portENTER_CRITICAL(&reportLock);
    confirmed.selection = saved;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    packRequired = packRequired || saved.battery.peripheralId[0];
#endif
    confirmed.admission = admission;
    if (loadPeak) confirmed.loadPeak = *loadPeak;
    else if (changed) confirmed.loadPeak = 0;
    confirmed.ready = true;
    confirmed.failedEstimate = 0;
    confirmed.error = nullptr;
    confirmed.delayMs = 0;
    portEXIT_CRITICAL(&reportLock);
    unconfirmed.store(false);
}

void preloadRobotSensors() {
    if (robotSensorsBusy() || enabled.load()) return;
    // Setup runs under the service request mutex, before framework polling.
    // A new setup after a full service shutdown must not fall back to the
    // previous boot selection if storage is no longer readable.
    portENTER_CRITICAL(&reportLock);
    confirmed.ready = false;
    portEXIT_CRITICAL(&reportLock);
    Selection saved;
    uint32_t peak = 0;
    const bool admitted = headroom(SetupScratch + OpenAllowance + ConcurrentReserve);
    const auto reason = admitted ? Sensors::load(saved, peak, true, SetupScratch) : "NO_MEMORY";
    if (reason) deferRetry(reason, peak, RetrySource::Setup, peak + (admitted ? OpenAllowance : 0));
}

bool robotSensorsBusy() {
    return preparing.load() || workerLive.load() || cleaning.load() || unconfirmed.load();
}

namespace {
bool liveReport(const Report& report) {
    return !cleaning.load() && !report.reason && report.revision && current(report.generation, report.epoch);
}

template <typename Sample>
bool readSample(Reading<Sample> Report::* field, Sample& out) {
    portENTER_CRITICAL(&reportLock);
    const auto reading = latest.*field;
    const bool ready = liveReport(latest);
    const uint32_t epoch = latest.epoch;
    portEXIT_CRITICAL(&reportLock);
    out = reading.sample;
    if (ready && reading.maxAgeMs && out.current(millis(), reading.maxAgeMs, epoch)) return true;
    const auto fault = ready ? out.fault : SenseFault::Config;
    out = Sample{};
    out.fault = fault;
    return false;
}
} // namespace

uint32_t robotSensorsGeneration() {
    portENTER_CRITICAL(&reportLock);
    const auto generation = liveReport(latest) && sourceRun != UINT32_MAX ? sourceRun : 0;
    portEXIT_CRITICAL(&reportLock);
    return generation;
}

#if FASTBEE_ENABLE_ROBOT_BATTERY
bool installRobotBatteryInterlock(RobotBatteryInterlock& interlock) {
    RobotBatteryInterlock* none = nullptr;
    return !enabled.load() && !robotSensorsBusy() &&
           batterySafety.compare_exchange_strong(none, &interlock);
}

bool readRobotBattery(BatterySample& out) { return readSample(&Report::battery, out); }

bool robotBatteryMotionAllowed() {
    portENTER_CRITICAL(&reportLock);
    const bool independent = confirmed.ready && !packRequired && !batterySafety.load() && !unconfirmed.load();
    portEXIT_CRITICAL(&reportLock);
    BatterySample sample;
    return independent || (readRobotBattery(sample) && !sample.low && sample.motionAllowed);
}
#endif

#if FASTBEE_ENABLE_IMU_ICM42670P
bool readRobotImu(ImuSample& out) { return readSample(&Report::imu, out); }
#endif

#if FASTBEE_ENABLE_LIDAR_MS200
bool readRobotLidar(LidarSample& out) {
    portENTER_CRITICAL(&reportLock);
    const bool ready = liveReport(latest) && uartCurrent(latest);
    const auto epoch = latest.epoch, age = latest.lidar.maxAgeMs;
    out = latest.lidar.sample;
    portEXIT_CRITICAL(&reportLock);
    if (ready && age && out.current(millis(), age, epoch)) return true;
    const auto fault = ready ? out.fault : SenseFault::Bus;
    out = LidarSample{};
    out.fault = fault;
    return false;
}
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
bool readRobotScan(LidarScan& out) {
    const auto before = robotSensorsGeneration();
    if (before && !scanBusy.test_and_set(std::memory_order_acquire)) {
        const bool copied = scanCache && scanCache->valid;
        if (copied) out = *scanCache;
        scanBusy.clear(std::memory_order_release);
        LidarSample live;
        if (copied && readRobotLidar(live) && live.sequence == out.sequence &&
            live.sampledMs == out.sampledMs && live.durationMs == out.durationMs &&
            before == robotSensorsGeneration()) return true;
    }
    static_cast<SenseSample&>(out) = SenseSample{};
    out.durationMs = 0;
    for (size_t i = 0; i < 360; ++i) out.rangesM[i] = out.intensities[i] = NAN;
    return false;
}
#endif
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
bool captureRobotSensorEvent(uint8_t source, UartEventOrigin& out) {
    out = {};
    const auto now = millis();
    portENTER_CRITICAL(&reportLock);
    uint32_t id = 0;
    if (liveReport(latest)) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (source == BatteryLowSource && latest.battery.sample.valid && latest.battery.sample.low &&
            now - latest.battery.sample.sampledMs < latest.battery.maxAgeMs) id = lowIncident;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
        if (source == LidarNearSource && uartCurrent(latest) && near(latest) &&
            now - latest.lidar.sample.sampledMs < latest.lidar.maxAgeMs) id = nearIncident;
#endif
        if ((id & 1) && id != UINT32_MAX) {
            out = UartEventOrigin::captured(latest.epoch, id);
            out.sensorSource = source;
        }
    }
    portEXIT_CRITICAL(&reportLock);
    return out.required;
}

bool robotSensorEventCurrent(const UartEventOrigin& origin) {
    UartEventOrigin live;
    return origin.required && captureRobotSensorEvent(origin.sensorSource, live) &&
           origin.configEpoch == live.configEpoch && origin.receiveGeneration == live.receiveGeneration;
}
#endif

void pollRobotSensors(bool allowed) {
    const bool released = reap();
    auto& budget = FeatureBudgetRegistry::instance();
    allowed = allowed && budget.checked() && !budget.isDenied("robot");
    if (!allowed) {
        if (enabled.exchange(false)) Sensors::invalidateSelection(false);
        return;
    }
    // Do not allocate a replacement on the same framework tick as deletion.
    if (released) return;
    enabled.store(true);
    const uint32_t generation = requested.load();
    if (!current(generation) || preparing.load() || workerLive.load()) return;
    if (idle.load() == generation) {
        const auto epoch = idleEpoch.load();
        if (!epoch || SensorConfigEpoch::matches(epoch)) return;
    }
    // Only the framework loop calls poll. Do not keep retrying failed task
    // creation or PM admission on every iteration.
    const uint32_t now = millis();
    if (schedule.previous == generation && now - schedule.lastAttempt < schedule.retryAfter) return;
    schedule.previous = generation;
    schedule.lastAttempt = now;
    preparing.store(true);
    schedule.retryAfter = prepare(generation);
    preparing.store(false);
}

void robotSensorsStatus(JsonObject out) {
    Report report;
    portENTER_CRITICAL(&reportLock);
    report = latest;
    portEXIT_CRITICAL(&reportLock);
    auto sensors = out["sensors"].to<JsonObject>();
    const uint32_t now = millis();
    if (cleaning.load()) report.reason = "SENSOR_CLEANUP_PENDING";
    else if (!enabled.load()) report.reason = "ROBOT_NOT_ADMITTED";
    else if (unconfirmed.load()) report.reason = "SENSORS_READBACK_FAILED";
    else if (requested.load() == UINT32_MAX) report.reason = "REVISION_EXHAUSTED";
    else if (!current(report.generation)) report.reason = "SENSORS_PENDING";
    else if (!report.reason && !SensorConfigEpoch::matches(report.epoch)) report.reason = "PERIPHERAL_CHANGED";
    sensors["revision"] = report.revision;
    sensors["stackBytes"] = workerLive.load() ? StackBytes : 0;
#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
    // SDK object sizes, not heap deltas or a count of currently held locks.
    sensors["taskControlBytes"] = sizeof(StaticTask_t);
    sensors["mutexObjectBytes"] = sizeof(StaticSemaphore_t);
#endif
    sensors["reportLockBytes"] = sizeof(reportLock);
    sensors["selectionStorageBytes"] = sizeof(Confirmed);
    sensors["fixedBytes"] = FixedBytes;
#if !FASTBEE_USE_PSRAM
    sensors["recoveryLimitBytes"] = StreamLimit;
    sensors["openAllowanceBytes"] = OpenAllowance;
    sensors["concurrentReserveBytes"] = ConcurrentReserve;
#endif
    if (report.admission && current(report.generation)) sensors["admissionBytes"] = report.admission;
    if (report.startupEstimate && current(report.generation)) {
        if (report.loadPeak) sensors["configHeapDeltaBytes"] = report.loadPeak;
        sensors["startupEstimateBytes"] = report.startupEstimate;
        if (report.acquisitionEstimate) sensors["acquisitionEstimateBytes"] = report.acquisitionEstimate;
        const uint32_t incremental = peakBytes(report.startupEstimate, report.acquisitionEstimate);
        sensors["internalEstimateBytes"] = incremental;
        sensors["totalEstimateBytes"] = FixedBytes + incremental;
    }
    const auto watermark = stackMinFree.load();
    if (watermark != UINT32_MAX) sensors["stackMinFreeBytes"] = watermark;
    if (report.reason) sensors["reason"] = report.reason;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    out.remove("batteryV");
    sensors["batteryInhibit"] = !robotBatteryMotionAllowed();
    auto battery = sensors["battery"].to<JsonObject>();
    if (describe(battery, report.battery, report, now)) {
        const auto& sample = report.battery.sample;
        out["batteryV"] = sample.volts;
        battery["instantV"] = sample.instantV;
        battery["low"] = sample.low;
        battery["motionAllowed"] = sample.motionAllowed;
    }
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    auto imu = sensors["imu"].to<JsonObject>();
    if (describe(imu, report.imu, report, now)) {
        const auto& sample = report.imu.sample;
        imu["calibrated"] = sample.calibrated;
        auto accel = imu["accelMps2"].to<JsonArray>();
        auto gyro = imu["gyroRadps"].to<JsonArray>();
        for (int i = 0; i < 3; ++i) {
            accel.add(sample.accelMps2[i]);
            gyro.add(sample.gyroRadps[i]);
        }
    }
    imu["missed"] = report.missed;
    imu["maxGapMs"] = report.maxGapMs;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    auto lidar = sensors["lidar"].to<JsonObject>();
    // A callback can revoke the stream after publish and before the next
    // worker tick. Do not report a previously valid sector in that window.
    if (report.lidar.sample.valid && !uartCurrent(report)) {
        report.lidar.sample.valid = false;
        report.lidar.sample.fault = SenseFault::Bus;
    }
    if (report.tripMm) {
        lidar["sectorIndex"] = report.sectorIndex;
        lidar["tripMm"] = report.tripMm;
    }
    if (describe(lidar, report.lidar, report, now)) {
        if (sectorKnown(report)) lidar["alarm"] = near(report);
        const auto& sample = report.lidar.sample;
        lidar["validPoints"] = sample.validPoints;
        lidar["durationMs"] = sample.durationMs;
        auto sectors = lidar["minMm"].to<JsonArray>();
        for (uint8_t i = 0; i < sample.sectors; ++i) {
            if (sample.minMm[i]) sectors.add(sample.minMm[i]);
            else sectors.add(nullptr);
        }
    }
    lidar["overruns"] = report.overruns;
    lidar["badCrc"] = report.badCrc;
#endif
}

}  // namespace FastBee::Robot
#endif
