#ifndef SENSOR_DRIVER_CACHE_H
#define SENSOR_DRIVER_CACHE_H

#include <Arduino.h>
#include <atomic>
#include <memory>
#include "core/FeatureFlags.h"
#include "core/interfaces/ISensorDriver.h"
#include "core/SensorConfigEpoch.h"
#include "core/SensorSampleMetadata.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include <variant>
#endif

namespace FastBee {

class SensorDriverCache {
public:
    static constexpr size_t MAX_ENTRIES = 6;

    static SensorDriverCache& instance();

#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    // A non-blocking conversion resumes only with its original request and
    // unique scan token. No driver, bus or cache pointer crosses calls.
    class Conversion {
    public:
        Conversion() = default;
        Conversion(const Conversion&) = delete;
        Conversion& operator=(const Conversion&) = delete;
        ManagedIna226Params params;
        bool pending() const { return _pending; }
        bool inFlight() const { return _token != 0; }

    private:
        friend class SensorDriverCache;
        uint64_t _token = 0;
        uint64_t _owner = 0;
        bool _pending = false;
    };
    // Call after an interrupted scan or on shutdown, including after success.
    // A busy cache returns false. Retain the token and retry cleanup later.
    bool cancel(Conversion& conversion);
    static constexpr size_t managedEntryBytes() { return sizeof(Entry); }
#endif
    bool readChannel(const String& peripheralId, const char* driverName,
                     uint8_t pin, const char* params, const char* channelName,
                     float& value, String& unit, String& errorMsg,
                     uint32_t sampleIntervalMs = 0,
                     uint32_t* sampleTimestamp = nullptr,
                     uint32_t configVersion = 0,
                     const uint32_t* collectionStartedAt = nullptr,
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
                     SensorSampleMetadata* sampleMetadata = nullptr,
                     Conversion* conversion = nullptr);
#else
                     SensorSampleMetadata* sampleMetadata = nullptr);
#endif
    // A collection requests a sample from this execution, sharing it between
    // channels. The driver's minimum conversion interval is always respected;
    // nullptr retains ordinary cache-only-within-interval read behavior.
    // Diagnostic snapshot only: never initiates an I2C transaction. A stale or
    // failed legacy sample keeps its values but has success=false. Cooperative
    // scans clear prior diagnostics at admission; only driver terminal results
    // can supply this scan's channel details after a failure.
    bool getSnapshot(const String& peripheralId, SensorReading& reading,
                     bool& stale, String& errorMsg) const;
    void release(const String& peripheralId);
    void releaseAll();
    size_t activeCount() const;

private:
    SensorDriverCache() = default;
    ~SensorDriverCache();
    SensorDriverCache(const SensorDriverCache&) = delete;
    SensorDriverCache& operator=(const SensorDriverCache&) = delete;

    struct Entry {
        bool used = false;
        bool initialized = false;
        bool i2cSensorInstance = false; // Group identity captured when the driver is created.
        String peripheralId;
        String driverName;
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
        std::variant<String, ManagedIna226Params> params;
#else
        String params;
#endif
        uint8_t pin = 255;
        unsigned long lastUse = 0;
        uint32_t configVersion = 0;
        uint32_t sampleIntervalMs = 0;
        uint32_t lastAttempt = 0;
        bool attempted = false;
        uint64_t readToken = 0; // Cooperative operation identity, never a pointer lease.
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
        uint64_t exclusiveOwner = 0; // Clear on first use by another client.
#endif
        SensorReading sample;
        uint64_t sampledAtMs = 0;
        uint64_t sampleGroup = 0;
        char lastError[96] = {};
        ISensorDriver* driver = nullptr;
        ~Entry() {
            if (driver) {
                driver->deinit();
                delete driver;
            }
        }
    };

    bool ensureMutex() const;
    Entry* findExact(const String& peripheralId, const char* driverName,
                     uint8_t pin, const char* params, uint32_t configVersion
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
                     , const Conversion* conversion = nullptr
#endif
                     );
    Entry* allocateEntry(String& errorMsg);
    void clearEntry(Entry& entry);

    // Stable slot owners; a disabled/unused sensor retains no sample or strings.
    std::unique_ptr<Entry> _entries[MAX_ENTRIES];
    uint64_t _nextReadToken = 0; // Monotonic; exhaustion fails closed rather than ABA reuse.
    mutable std::atomic<void*> _mutex{nullptr};
};

} // namespace FastBee

#endif // SENSOR_DRIVER_CACHE_H
