#include "screen/ScreenBackend.h"

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
#include "core/I2CBusManager.h"
#include "systems/LoggerSystem.h"
#include <Wire.h>
#if FASTBEE_JC_V3_APP
#include <esp32-hal-i2c.h>
#include <mbedtls/sha256.h>
#endif
#endif

#include <cstring>
#include <new>

namespace FastBee {
namespace Screen {

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)

namespace {

constexpr uint8_t GT911_ADDRESS_PRIMARY = 0x5D;
constexpr uint8_t GT911_ADDRESS_SECONDARY = 0x14;
constexpr uint16_t GT911_REG_COMMAND = 0x8040;
constexpr uint16_t GT911_REG_CONFIG_SIZE = 0x8048;
constexpr uint16_t GT911_REG_CONFIG_START = 0x8047;
constexpr uint16_t GT911_REG_TOUCH_NUMBER = 0x804C;
constexpr uint16_t GT911_REG_CONFIG_CHECKSUM = 0x80FF;
constexpr uint16_t GT911_REG_CONFIG_FRESH = 0x8100;
constexpr size_t GT911_CONFIG_DATA_LENGTH = GT911_REG_CONFIG_CHECKSUM - GT911_REG_CONFIG_START;
constexpr size_t GT911_CONFIG_LENGTH = GT911_CONFIG_DATA_LENGTH + 2;
static_assert(GT911_CONFIG_DATA_LENGTH == 184 && GT911_REG_CONFIG_FRESH == GT911_REG_CONFIG_CHECKSUM + 1);
constexpr uint16_t GT911_REG_PRODUCT_ID = 0x8140;
#if FASTBEE_JC_V3_APP
constexpr uint16_t GT911_REG_MODULE_ID = 0x814A;
// Read-only product, firmware and live 1085 x 600 extent at 0x8140..0x8149.
// This controller must never take the generic 1024 x 600 mode-write path.
constexpr uint8_t kObservedV3Controller[] = {'9','1','1',0, 0x60,0x10, 0x3d,0x04, 0x58,0x02};
// The same 184 bytes were read on F18 and F19. This identifies a measured
// report-only exception, not a manufacturer-approved configuration.
constexpr char kObservedV3Parameters[] =
    "077654285c48afaeaa0bed4f0a450e08074f425d865ed32250033f28c6c1c4a5";
#endif
constexpr uint16_t GT911_REG_STATUS = 0x814E;
constexpr uint16_t GT911_REG_FIRST_POINT = 0x814F;
constexpr uint8_t GT911_STATUS_READY = 0x80;
constexpr uint8_t GT911_STATUS_POINT_MASK = 0x0F;
constexpr uint8_t GT911_MAX_POINTS = 5;

class Gt911TouchBackend final : public ITouchBackend {
public:
    ~Gt911TouchBackend() override { end(); }

    bool begin(const DisplayConfigParams& config, String& error) override {
        end();
#if FASTBEE_JC_P4_DISPLAY
#if FASTBEE_JC_V3_APP
        if (!config.matchesJcV3()) {
#else
        if (!config.matchesJcBoard()) {
#endif
            error = "SCREEN_TOUCH_JC_WIRING";
            return false;
        }
#endif
        if (strcasecmp(config.touchBackend, "gt911") != 0) {
            error = "SCREEN_TOUCH_BACKEND_UNSUPPORTED";
            return false;
        }
        if (config.touchSda < 0 || config.touchScl < 0 ||
            config.touchSda == config.touchScl || config.width == 0 ||
            config.height == 0 || config.rotation > 3) {
            error = "SCREEN_TOUCH_CONFIG_INVALID";
            return false;
        }

        _config = config;
        {
            // Reset can select either address. Reserve both before touching
            // RESET/INT or probing, with no admission gap between the claims.
            I2CBusLock lock(100);
            if (!lock.locked()) {
                error = "SCREEN_TOUCH_I2C_LOCK_FAILED";
                return false;
            }
            auto& bus = I2CBusManager::instance();
            _leased = bus.acquire(this, config.touchSda, config.touchScl,
                                  config.i2cFrequency, error, ResourceConsumerRole::Touch);
            if (_leased && bus.claimAddress(this, GT911_ADDRESS_PRIMARY, error)) {
                _alternateLeased = bus.acquire(&_alternateOwner, config.touchSda,
                    config.touchScl, config.i2cFrequency, error, ResourceConsumerRole::Touch);
                if (!_alternateLeased ||
                    !bus.claimAddress(&_alternateOwner, GT911_ADDRESS_SECONDARY, error)) {
                    end();
                    return false;
                }
            } else {
                if (error.isEmpty()) error = "SCREEN_TOUCH_I2C_ACQUIRE_FAILED";
                end();
                return false;
            }
        }

#if FASTBEE_JC_P4_DISPLAY
        // The V3 New Panel BSP explicitly selects 0x5D. Both addresses
        // can return "911" here. Keep both leases, but do not probe or write
        // 0x14 on this profile. All product/config checks still precede writes.
        const auto first = identifyJcTouch(GT911_ADDRESS_PRIMARY);
#if FASTBEE_JC_V3_APP
        if (first != JcProbe::Found) {
            error = first == JcProbe::Uncertain ? "SCREEN_TOUCH_GT911_PROBE_FAILED" :
                                                 "SCREEN_TOUCH_GT911_NOT_FOUND";
            end();
            return false;
        }
        _address = GT911_ADDRESS_PRIMARY;
#else
        const auto second = identifyJcTouch(GT911_ADDRESS_SECONDARY);
        if (first == JcProbe::Uncertain || second == JcProbe::Uncertain) {
            error = "SCREEN_TOUCH_GT911_PROBE_FAILED";
            end();
            return false;
        }
        const bool primary = first == JcProbe::Found;
        const bool secondary = second == JcProbe::Found;
        if (primary == secondary) {
            error = primary ? "SCREEN_TOUCH_GT911_AMBIGUOUS" : "SCREEN_TOUCH_GT911_NOT_FOUND";
            end();
            return false;
        }
        _address = primary ? GT911_ADDRESS_PRIMARY : GT911_ADDRESS_SECONDARY;
#endif
#else
        resetController(false);
        if (!probeAddress(GT911_ADDRESS_PRIMARY) &&
            !probeAddress(GT911_ADDRESS_SECONDARY)) {
            // Some boards strap INT high and require a reset sequence before
            // responding at the alternate address.
            resetController(true);
            if (!probeAddress(GT911_ADDRESS_SECONDARY) &&
                !probeAddress(GT911_ADDRESS_PRIMARY)) {
                error = "SCREEN_TOUCH_GT911_NOT_FOUND";
                end();
                return false;
            }
        }

#endif
        // Product ID, firmware version and the controller's reported X/Y
        // extent are consecutive read-only fields at 0x8140..0x8149.
        uint8_t productId[10] = {};
        uint8_t resolution[4] = {};
        if (!readRegister(GT911_REG_PRODUCT_ID, productId, sizeof(productId)) ||
            !readRegister(GT911_REG_CONFIG_SIZE, resolution, sizeof(resolution))) {
            error = "SCREEN_TOUCH_GT911_ID_READ_FAILED";
            end();
            return false;
        }

        // An address ACK alone cannot authorize writes to an unrelated controller.
        if (std::memcmp(productId, "911", 4) != 0) {
            error = "SCREEN_TOUCH_GT911_ID_INVALID";
            end();
            return false;
        }
        _controllerWidth = static_cast<uint16_t>(resolution[0]) |
            (static_cast<uint16_t>(resolution[1]) << 8U);
        _controllerHeight = static_cast<uint16_t>(resolution[2]) |
            (static_cast<uint16_t>(resolution[3]) << 8U);
        LOGGER.infof("GT911: device product=%02X%02X%02X%02X fw=0x%02X%02X reported=%ux%u config=%ux%u",
                     productId[0], productId[1], productId[2], productId[3], productId[5], productId[4],
                     productId[6] | (static_cast<uint16_t>(productId[7]) << 8U),
                     productId[8] | (static_cast<uint16_t>(productId[9]) << 8U),
                     _controllerWidth, _controllerHeight);
        if (_controllerWidth == 0 || _controllerWidth == 0xFFFFU) {
            _controllerWidth = config.width;
        }
        if (_controllerHeight == 0 || _controllerHeight == 0xFFFFU) {
            _controllerHeight = config.height;
        }

        for (uint8_t attempt = 0; !configureSingleTouch(error, attempt); ++attempt) {
#if FASTBEE_JC_V3_APP
            // A corrected checksum does not change the live coordinate range.
            if (attempt == 2 && _profileReads == 3 && beginReportStream(productId)) {
                _lastPoint = TouchPoint{};
                _lastPollMs = _lastDiagnosticMs = millis();
                _ready = true;
                LOGGER.infof("JC_V3_GT911_REPORT_ONLY width=%u height=%u configRejected=%u reads=3 live=1",
                             unsigned(_controllerWidth), unsigned(_controllerHeight),
                             unsigned(_configSnapshot[GT911_CONFIG_DATA_LENGTH] != _localChecksum));
                LOGGER.infof("JC_V3_GT911_CACHE device=%02X local=%02X verified=1",
                             unsigned(_configSnapshot[GT911_CONFIG_DATA_LENGTH]), unsigned(_localChecksum));
                error = "";
                return true;
            }
#endif
            // An address/product ACK may precede a usable power-on config.
            // Retry only reads/validation: never repeat a partially staged write.
            const bool retryable = error == "SCREEN_TOUCH_GT911_CONFIG_READ_FAILED" ||
                error == "SCREEN_TOUCH_GT911_CONFIG_CONFIRM" ||
                error == "SCREEN_TOUCH_GT911_CONFIG_PENDING" ||
                error == "SCREEN_TOUCH_GT911_CONFIG_CHECKSUM_INVALID" ||
                error == "SCREEN_TOUCH_GT911_CONFIG_INVALID";
            if (!retryable || attempt == 2) {
                end();
                return false;
            }
            delay(50);
        }

#if FASTBEE_JC_V3_APP
        // A different parameter image can have a valid checksum too. Never
        // use its config dimensions to interpret this controller's reports.
        if (!std::memcmp(productId, kObservedV3Controller, sizeof(productId))) {
            error = "SCREEN_TOUCH_GT911_CONFIG_CHANGED";
            end();
            return false;
        }
#endif
        // Register/config reads also work outside coordinate-reporting mode.
        // Explicitly select coordinates and discard any startup packet before
        // publishing readiness. Do not use command 2: newer GT911 firmware
        // defines it as raw/differential data, not a software reset.
        const uint8_t coordinateMode = 0;
        if (!writeRegister(GT911_REG_COMMAND, &coordinateMode, 1)) {
            error = "SCREEN_TOUCH_GT911_MODE_WRITE_FAILED";
            end();
            return false;
        }
        if (!clearStatus()) {
            error = "SCREEN_TOUCH_GT911_STATUS_CLEAR_FAILED";
            end();
            return false;
        }
        _wasPressed = _waitForIdle = false;
        _pollFailing = false;
        _lastPoint = TouchPoint{};
        if (config.touchInt >= 0) {
            _pinsConfigured = true;
            pinMode(static_cast<uint8_t>(config.touchInt), INPUT);
        }
        _ready = true;
        _lastPollMs = _lastDiagnosticMs = millis();
        LOGGER.infof("GT911: ready address=0x%02X product=%02X%02X%02X%02X resolution=%ux%u rotation=%u",
                  _address, productId[0], productId[1], productId[2], productId[3],
                  _controllerWidth, _controllerHeight, _config.rotation);
        error = "";
        return true;
    }

    void end() override {
        _ready = false;
#if FASTBEE_JC_V3_APP
        _reportOnly = false;
        _profileReads = 0;
        _localChecksum = _burstChecksum = 0;
        _snapshotHash = 0;
        _auditStep = _auditFailures = _stepFailures = 0;
        _auditSum = 0;
        _moduleId = 0xff;
        _workingReady = _auditMismatch = false;
#endif
        _wasPressed = _waitForIdle = false;
        _pollFailing = false;
        if (_pinsConfigured) {
            if (_config.touchInt >= 0) {
                pinMode(static_cast<uint8_t>(_config.touchInt), INPUT);
            }
            if (_config.touchRst >= 0) {
                pinMode(static_cast<uint8_t>(_config.touchRst), INPUT);
            }
            _pinsConfigured = false;
        }
        if (_leased) {
            if (!I2CBusManager::instance().release(this, 100)) {
                I2CBusManager::instance().deferRelease(this);
            }
            _leased = false;
        }
        if (_alternateLeased) {
            if (!I2CBusManager::instance().release(&_alternateOwner, 100)) {
                I2CBusManager::instance().deferRelease(&_alternateOwner);
            }
            _alternateLeased = false;
        }
        _address = 0;
    }

    bool ready() const override { return _ready; }

    bool poll(TouchPoint& point) override {
        if (!_ready || _address == 0) return false;
        const uint32_t now = millis();
        const uint32_t gap = now - _lastPollMs;
        if (gap > _maxPollGapMs) _maxPollGapMs = gap;
        _lastPollMs = now;
        ++_polls;
        if (now - _lastDiagnosticMs >= 30000U) {
#if FASTBEE_JC_V3_APP
            if (_reportOnly) {
                const bool intact = localConfigIntact();
                LOGGER.infof("JC_V3_GT911_IO bus=%u changed=%u retry=%u recovered=%u cache=%u",
                             _busErrors, _changedReports, _readRetries, _recoveredReads, unsigned(intact));
                if (!intact) {
                    _ready = false;
                    return cancelGesture(point);
                }
            }
#endif
            LOGGER.infof("GT911: polls=%u ready=%u down=%u up=%u readFail=%u ackFail=%u invalid=%u maxGap=%ums status=0x%02X",
                      _polls, _readyReports, _downReports, _upReports, _readFailures,
                      _ackFailures, _invalidReports, _maxPollGapMs, _lastStatus);
            _lastDiagnosticMs = now;
        }

        // An old release must never complete a gesture after a stalled controller.
        if (_wasPressed && now - _lastPoint.timestampMs >= 500U)
            return cancelGesture(point);
        uint8_t status = 0, data[8] = {};
#if FASTBEE_JC_V3_APP
        if (_reportOnly) {
            if (!readLiveReport(status, data)) return failedPoll(point);
        } else
#endif
        {
            if (!readRegister(GT911_REG_STATUS, &status, 1)) { ++_readFailures; return failedPoll(point); }
            if (status & GT911_STATUS_READY) {
                // Never acknowledge a partial or unread packet.
                if ((status & GT911_STATUS_POINT_MASK) == 1 &&
                    !readRegister(GT911_REG_FIRST_POINT, data, sizeof(data))) {
                    ++_readFailures;
                    return failedPoll(point);
                }
                if (!clearStatus()) { ++_ackFailures; return failedPoll(point); }
            }
        }
        _lastStatus = status;
        if ((status & GT911_STATUS_READY) == 0) { _pollFailing = false; return false; }
        if (_wasPressed && millis() - _lastPoint.timestampMs >= 500U) return cancelGesture(point);
        _pollFailing = false;
        ++_readyReports;

        const uint8_t pointCount = status & GT911_STATUS_POINT_MASK;
        if (pointCount == 0) {
#if FASTBEE_JC_V3_APP
            if (_reportOnly && !_wasPressed && !_waitForIdle) auditIdleConfig(now);
#endif
            if (!_wasPressed && !_waitForIdle) return false;
            _waitForIdle = false;
            point = _lastPoint;
            point.pressed = false;
            point.timestampMs = millis();
            _wasPressed = false;
            _lastPoint = point;
            ++_upReports;
            logPoint(point);
            return true;
        }
        if (pointCount != 1) {
            ++_invalidReports;
            return cancelGesture(point);
        }

        const uint16_t rawX = static_cast<uint16_t>(data[1]) |
            (static_cast<uint16_t>(data[2]) << 8U);
        const uint16_t rawY = static_cast<uint16_t>(data[3]) |
            (static_cast<uint16_t>(data[4]) << 8U);
        if (_waitForIdle) return false;
        if (rawX >= _controllerWidth || rawY >= _controllerHeight ||
#if FASTBEE_JC_V3_APP
            (_reportOnly && data[0] >= GT911_MAX_POINTS) ||
#endif
            (_wasPressed && data[0] != _lastPoint.contactId)) {
            ++_invalidReports;
            return cancelGesture(point);
        }
        point = {};
        uint16_t nativeX = scaleCoordinate(rawX, _controllerWidth, _config.width);
        uint16_t nativeY = scaleCoordinate(rawY, _controllerHeight, _config.height);
        transform(nativeX, nativeY, point.x, point.y);
        point.contactId = data[0];
        point.pressed = true;
        point.timestampMs = millis();
        _wasPressed = true;
        _lastPoint = point;
        ++_downReports;
        logPoint(point);
        return true;
    }

private:
    bool cancelGesture(TouchPoint& point) {
        _waitForIdle = true;
        if (!_wasPressed) return false;
        _wasPressed = false;
        _lastPoint = {};
        point = {};
        point.timestampMs = millis();
        point.cancelled = true;
        return true;
    }

    bool failedPoll(TouchPoint& point) {
        const uint32_t now = millis();
        if (!_pollFailing) {
            _pollFailing = true;
            _pollFailureSinceMs = now;
        } else if (now - _pollFailureSinceMs >= 2000U) {
            // The owning screen task cancels the gesture and retries startup.
            // Never fabricate a release: it could execute a stale control tap.
            _ready = false;
        }
        return _wasPressed && cancelGesture(point);
    }

    bool readTouchConfig(uint8_t (&config)[GT911_CONFIG_LENGTH]) {
#if FASTBEE_JC_V3_APP
        // Keep one snapshot under the recursive bus lock. Do not cross the
        // 0x80ff page boundary or mix the update flag into a data transfer.
        I2CBusLock lock(50);
        if (!lock.locked()) return false;
        constexpr size_t length = GT911_CONFIG_DATA_LENGTH;
        // Verify a suspect read with different transfer boundaries and a
        // separate refresh check. Return the actual on-chip checksum.
        const size_t chunk = _profileReads == 1 ? 11 : _profileReads == 2 ? 8 : 16;
        if (_profileReads) {
            uint8_t pending = 0;
            if (!readRegister(GT911_REG_CONFIG_FRESH, &pending, 1) || pending) return false;
        }
#else
        constexpr size_t length = GT911_CONFIG_LENGTH;
        constexpr size_t chunk = 32;
#endif
        for (size_t offset = 0; offset < length; offset += chunk) {
            const size_t count = length - offset < chunk ? length - offset : chunk;
            if (!readRegister(GT911_REG_CONFIG_START + offset, config + offset, count)) return false;
        }
#if FASTBEE_JC_V3_APP
        return readRegister(GT911_REG_CONFIG_CHECKSUM, config + length, 1) &&
               readRegister(GT911_REG_CONFIG_FRESH, config + length + 1, 1);
#else
        return true;
#endif
    }

#if FASTBEE_JC_V3_APP
    enum class LiveRead { Ok, Bus, Changed, Interrupted, Invalid, Ack };

    LiveRead sampleLiveReport(uint8_t& status, uint8_t (&data)[8]) {
        // Hold the recursive lease through the ACK. Read the status and the
        // first point together, so an intervening refresh cannot splice them.
        I2CBusLock lock(8);
        if (!lock.locked() || !readRegister(GT911_REG_STATUS, &status, 1)) return LiveRead::Bus;
        if (!status) return LiveRead::Ok;
        if (!validReportStatus(status)) return LiveRead::Invalid;
        if ((status & GT911_STATUS_POINT_MASK) == 1) {
            uint8_t a[9] = {}, b[9] = {};
            if (!readRegister(GT911_REG_STATUS, a, sizeof(a)) ||
                !readRegister(GT911_REG_STATUS, b, sizeof(b))) return LiveRead::Bus;
            if (a[0] != status || b[0] != status || a[1] != b[1]) return LiveRead::Interrupted;
            if (std::memcmp(a, b, sizeof(a))) return LiveRead::Changed;
            std::memcpy(data, a + 1, sizeof(data));
        } else {
            uint8_t confirm = 0;
            if (!readRegister(GT911_REG_STATUS, &confirm, 1)) return LiveRead::Bus;
            if (confirm != status) return LiveRead::Interrupted;
        }
        return clearStatus() ? LiveRead::Ok : LiveRead::Ack;
    }

    bool readLiveReport(uint8_t& status, uint8_t (&data)[8]) {
        const uint32_t start = millis();
        for (unsigned attempt = 0; ; ++attempt) {
            const LiveRead result = sampleLiveReport(status, data);
            if (result == LiveRead::Ok) {
                // A release following an ambiguous sample must not complete
                // an earlier press. Require a fresh contact after cancellation.
                if (attempt && _wasPressed && status != (GT911_STATUS_READY | 1)) {
                    ++_readFailures;
                    return false;
                }
                if (attempt) ++_recoveredReads;
                return true;
            }
            if (result == LiveRead::Ack) { ++_ackFailures; return false; }
            // A different finger, or two contacts collapsing into one,
            // cannot be retried as a new tap until we observe a release.
            if (result == LiveRead::Interrupted) {
                ++_changedReports;
                _waitForIdle = true;
                return false;
            }
            if (result == LiveRead::Invalid) {
                ++_invalidReports;
                _ready = false;
                return false;
            }
            if (result == LiveRead::Bus) ++_busErrors;
            else ++_changedReports;
            if (status > (GT911_STATUS_READY | 1)) _waitForIdle = true;
            if (attempt || status > (GT911_STATUS_READY | 1) || millis() - start >= 8U) {
                ++_readFailures;
                return false;
            }
            ++_readRetries;
        }
    }

    uint32_t snapshotHash() const {
        // FNV-1a also detects compensating changes that the byte sum misses.
        // This is a fingerprint for comparison, not an OEM signature.
        uint32_t hash = 2166136261U;
        for (uint8_t byte : _configSnapshot) hash = (hash ^ byte) * 16777619U;
        return hash;
    }

    bool sourceIntact() const {
        uint8_t sum = _localChecksum;
        for (size_t i = 0; i < GT911_CONFIG_DATA_LENGTH; ++i) sum += _configSnapshot[i];
        return !sum && _localChecksum == 0xc9 && snapshotHash() == _snapshotHash &&
               !_configSnapshot[GT911_CONFIG_DATA_LENGTH + 1];
    }

    bool localConfigIntact() const {
        return _workingReady && sourceIntact() && workingConfigIntact();
    }

    bool workingConfigIntact() const {
        constexpr size_t n = GT911_CONFIG_DATA_LENGTH;
        uint8_t sum = 0;
        for (size_t i = 0; i <= n; ++i) sum += _workingConfig[i];
        return !sum && _workingConfig[n] == _localChecksum && !_workingConfig[n+1] &&
               !std::memcmp(_workingConfig, _configSnapshot, n);
    }

    static bool parameterDigest(const uint8_t* data, size_t length, char (&text)[65]) {
        uint8_t digest[32];
        if (mbedtls_sha256(data, length, digest, 0) != 0) return false;
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < sizeof(digest); ++i) {
            text[i * 2] = hex[digest[i] >> 4];
            text[i * 2 + 1] = hex[digest[i] & 15];
        }
        text[64] = 0;
        return true;
    }

    void reportParameterBlocks() const {
        // Keep reserved bytes in the checksum. Include each channel map's
        // trailing padding so all three ranges cover the source exactly once.
        constexpr uint16_t edges[] = {GT911_REG_CONFIG_START, 0x80b7, 0x80d5, GT911_REG_CONFIG_CHECKSUM};
        for (size_t i = 0; i < 3; ++i) {
            const size_t length = edges[i + 1] - edges[i];
            const auto* bytes = _configSnapshot + (edges[i] - GT911_REG_CONFIG_START);
            char text[65];
            if (!parameterDigest(bytes, length, text)) return;
            unsigned sum = 0;
            for (size_t j = 0; j < length; ++j) sum += bytes[j];
            LOGGER.infof("JC_V3_GT911_BLOCK reg=%04X bytes=%u sum=%u sha256=%s",
                         unsigned(edges[i]), unsigned(length), sum, text);
        }
    }

    bool prepareWorkingConfig() {
        // Read through 0x80ff in one transaction without resizing shared Wire
        // buffers. Use the same HAL as Wire under the existing bus lease.
        constexpr size_t n = GT911_CONFIG_DATA_LENGTH;
        constexpr uint8_t pointer[] = {uint8_t(GT911_REG_CONFIG_START >> 8), uint8_t(GT911_REG_CONFIG_START)};
        size_t received = 0;
        bool complete = false;
        {
            I2CBusLock lock(50);
            TwoWire* wire = lock.locked() ? touchWireLocked() : nullptr;
            if (!wire || _address != GT911_ADDRESS_PRIMARY) return false;
            complete = i2cWriteReadNonStop(wire->getBusNum(), _address, pointer, sizeof(pointer),
                                            _workingConfig, n + 1, wire->getTimeOut(), &received) == ESP_OK &&
                       received == n + 1;
        }
        if (complete && std::memcmp(_workingConfig, _configSnapshot, n + 1)) {
            LOGGER.warningf("JC_V3_GT911_LINEAR conflict=1");
            return false;
        }
        // A failed extra transfer contributes no bytes. The three matching
        // snapshots, overlapping reads and full digest are still required.
        if (!complete) std::memcpy(_workingConfig, _configSnapshot, n + 1);
        const uint8_t device = _workingConfig[n];
        _workingConfig[n] = _localChecksum;
        _workingConfig[n + 1] = 0;
        _workingReady = sourceIntact() && workingConfigIntact();
        LOGGER.infof("JC_V3_GT911_LINEAR bytes=%u matched=%u chip=%02X ram=%02X ready=%u",
                     unsigned(complete ? n + 1 : 0), unsigned(complete), unsigned(device),
                     unsigned(_workingConfig[n]), unsigned(_workingReady));
        return _workingReady;
    }

    void finishConfigAudit() {
        // This pass is independent of the validated working copy. Never
        // replace that copy with a partial read or validate the chip from RAM.
        constexpr size_t n = GT911_CONFIG_DATA_LENGTH;
        const uint8_t device = _configSnapshot[n];
        char text[65];
        if (_moduleId != 0 || device != _burstChecksum || !localConfigIntact() ||
            static_cast<uint8_t>(_auditSum + _localChecksum) != 0 ||
            !parameterDigest(_workingConfig, n, text) || std::strcmp(text, kObservedV3Parameters)) {
            LOGGER.warningf("JC_V3_GT911_PROFILE module=%02X consistent=0", unsigned(_moduleId));
            return;
        }
        // Keep the existing 'valid' (RAM) field for older log readers.
        const bool chipValid = static_cast<uint8_t>(_auditSum + device) == 0;
        LOGGER.infof("JC_V3_GT911_PROFILE module=%02X bytes=184 sum=%u chip=%02X ram=%02X valid=%u fresh=0 "
                     "chipValid=%u ramValid=%u",
                     unsigned(_moduleId), unsigned(_auditSum), unsigned(device), unsigned(_workingConfig[n]),
                     unsigned(_workingReady), unsigned(chipValid), unsigned(_workingReady));
        LOGGER.infof("JC_V3_GT911_PARAMS sha256=%s", text);
        reportParameterBlocks();
    }

    bool verifyConfigReads() {
        // Repeat the New Panel demo's 3-byte ID and 1-byte version reads.
        // Also read 0x80ff at the end of two transfers without crossing Fresh.
        I2CBusLock lock(50);
        uint8_t product[3] = {}, version = 0;
        uint8_t pair[2] = {}, tail[16] = {}, fresh = 0;
        const size_t n = GT911_CONFIG_DATA_LENGTH;
        if (!lock.locked() ||
            !readRegister(GT911_REG_PRODUCT_ID, product, sizeof(product)) ||
            std::memcmp(product, "911", sizeof(product)) != 0 ||
            !readRegister(GT911_REG_CONFIG_START, &version, 1)) return false;
        LOGGER.infof("JC_V3_GT911_VENDOR version=%02X bulk=%02X",
                     unsigned(version), unsigned(_configSnapshot[0]));
        if (version != _configSnapshot[0] ||
            !readRegister(GT911_REG_CONFIG_CHECKSUM - 1, pair, sizeof(pair)) ||
            !readRegister(GT911_REG_CONFIG_CHECKSUM - 15, tail, sizeof(tail)) ||
            !readRegister(GT911_REG_CONFIG_FRESH, &fresh, 1) || fresh ||
            pair[0] != _configSnapshot[n - 1] ||
            std::memcmp(tail, _configSnapshot + n - 15, 15) != 0) return false;
        const uint8_t single = _configSnapshot[n];
        _burstChecksum = tail[15];
        LOGGER.infof("JC_V3_GT911_CHECK single=%02X pair=%02X tail=%02X calculated=%02X fresh=%u tag=%08X",
                     unsigned(single), unsigned(pair[1]), unsigned(tail[15]),
                     unsigned(_localChecksum), unsigned(fresh), unsigned(_snapshotHash));
        // A conflicting tail is not evidence of repair. All physical reads
        // must agree, even if one of them equals the calculated checksum.
        return pair[1] == single && tail[15] == single;
    }

    void auditIdleConfig(uint32_t now) {
        // One transfer per idle poll. Check 5 + 12*15 bytes in bursts,
        // then read each register individually between two module ID reads.
        constexpr uint8_t burstEnd = 14, firstByte = burstEnd + 2;
        constexpr size_t last = firstByte + GT911_CONFIG_LENGTH;
        static_assert(last < 255);
        if (_auditStep > last || static_cast<int32_t>(now - _auditAt) < 0) return;
        const bool single = _auditStep > burstEnd;
        _auditAt = now + (single ? 50U : 250U);
        const bool module = _auditStep == firstByte - 1 || _auditStep == last;
        const bool flag = _auditStep == 0 || _auditStep == burstEnd;
        const size_t offset = module ? 0 : single ? _auditStep - firstByte :
                              flag ? GT911_CONFIG_DATA_LENGTH + 1 :
                              _auditStep == 1 ? 0 : 5U + (_auditStep - 2U) * 15U;
        const size_t length = single || flag ? 1 : _auditStep == 1 ? 5 : 15;
        uint8_t data[15] = {};
        const bool received = readRegister(module ? GT911_REG_MODULE_ID : GT911_REG_CONFIG_START + offset,
                                           data, length);
        const bool finalBlock = _auditStep == burstEnd - 1;
        const bool same = received && (module ? data[0] == _moduleId :
                          (!std::memcmp(data, _configSnapshot + offset, length - unsigned(finalBlock)) &&
                           (!finalBlock || data[length - 1] == _burstChecksum)));
        if (!same) {
            _auditMismatch |= received;
            ++_auditFailures;
            if (++_stepFailures < 3) return;
            LOGGER.warningf("JC_V3_GT911_AUDIT matched=0 step=%u received=%u",
                            unsigned(_auditStep), unsigned(received));
            _auditStep = last + 1;
            // A read error cannot authorize a configuration change. A
            // confirmed difference requires re-identification before a tap.
            if (_auditMismatch) _ready = false;
            return;
        }
        _auditMismatch = false;
        _stepFailures = 0;
        if (_auditStep == burstEnd)
            LOGGER.infof("JC_V3_GT911_AUDIT matched=1 bytes=184 checksum=%02X fresh=0 retries=%u",
                         unsigned(_burstChecksum), unsigned(_auditFailures));
        if (single) {
            if (_auditStep == last) finishConfigAudit();
            else if (!module && offset < GT911_CONFIG_DATA_LENGTH) _auditSum += data[0];
        }
        ++_auditStep;
    }

    static bool validReportStatus(uint8_t value) {
        return (value & 0xf0) == GT911_STATUS_READY &&
               (value & GT911_STATUS_POINT_MASK) <= GT911_MAX_POINTS;
    }

    bool beginReportStream(const uint8_t (&id)[10]) {
        // This is the measured V3 controller and its read-only output
        // extent (0x8140..0x8149). Never derive scaling from rejected RAM.
        if (_profileReads != 3 || std::memcmp(id, kObservedV3Controller, sizeof(id)) != 0) return false;
        // Never overwrite the raw configuration to make it pass a checksum.
        _snapshotHash = snapshotHash();
        _localChecksum = 0;
        for (size_t i = 0; i < GT911_CONFIG_DATA_LENGTH; ++i) _localChecksum -= _configSnapshot[i];
        if (!sourceIntact() || !verifyConfigReads()) return false;
        // A matching header and modulo-256 sum cannot identify a panel.
        // Check the whole parameter image before accepting the first contact.
        char text[65];
        if (!readRegister(GT911_REG_MODULE_ID, &_moduleId, 1) || _moduleId != 0 ||
            !parameterDigest(_configSnapshot, GT911_CONFIG_DATA_LENGTH, text) ||
            std::strcmp(text, kObservedV3Parameters)) {
            LOGGER.warningf("JC_V3_GT911_SOURCE matched=0");
            return false;
        }
        const uint8_t residue = _configSnapshot[GT911_CONFIG_DATA_LENGTH] - _localChecksum;
        LOGGER.infof("JC_V3_GT911_SOURCE module=%02X matched=1 residue=%02X valid=%u",
                     unsigned(_moduleId), unsigned(residue), unsigned(residue == 0));
        if (!prepareWorkingConfig()) return false;
        _auditAt = millis() + 5000U;
        // F13 confirmed taps on this specific controller. Require a real
        // latched report (including idle), not just an ACK or a zero byte.
        // Wait for at most three refresh periods without holding the bus.
        uint8_t status = 0;
        for (unsigned n = 0; n < 4; ++n) {
            if (n) delay(20);
            if (!readRegister(GT911_REG_STATUS, &status, 1)) return false;
            if (status) break;
        }
        if (!validReportStatus(status)) return false;
        uint8_t current[10] = {}, confirmed = 0, fresh = 0;
        I2CBusLock lock(50);
        if (!lock.locked() ||
            !readRegister(GT911_REG_PRODUCT_ID, current, sizeof(current)) ||
            std::memcmp(id, current, sizeof(current)) != 0 ||
            !readRegister(GT911_REG_CONFIG_FRESH, &fresh, 1) || fresh ||
            !readRegister(GT911_REG_STATUS, &confirmed, 1) || confirmed != status) return false;
        _reportOnly = true;
        // Do not send a mode command or acknowledge a nonexistent report.
        // Discard any startup contact and require lift before a new gesture.
        if (!clearStatus()) return false;
        _waitForIdle = (status & GT911_STATUS_POINT_MASK) != 0;
        _controllerWidth = id[6] | (uint16_t(id[7]) << 8U);
        _controllerHeight = id[8] | (uint16_t(id[9]) << 8U);
        return true;
    }
#endif

    bool configureSingleTouch(String& error, uint8_t attempt) {
        // Match SensorLib's setMaxTouchPoint/reloadConfig sequence, while
        // retaining the panel vendor's electrode/timing configuration. Read
        // everything before the first write; keep each transfer within Wire's
        // existing buffer rather than reallocating a shared I2C bus buffer.
        uint8_t config[GT911_CONFIG_LENGTH] = {};
        if (!readTouchConfig(config)) {
            error = "SCREEN_TOUCH_GT911_CONFIG_READ_FAILED";
            return false;
        }
        uint8_t sum = 0;
        for (size_t i = 0; i <= GT911_CONFIG_DATA_LENGTH; ++i) sum += config[i];
        LOGGER.infof("GT911: config attempt=%u version=0x%02X maxPoints=%u switch1=0x%02X refresh=%ums checksum=0x%02X fresh=0x%02X valid=%u command=write-only",
                     attempt + 1U, config[0], config[5] & 0x0F, config[6], 5U + (config[15] & 0x0F),
                     config[GT911_CONFIG_DATA_LENGTH], config[GT911_CONFIG_DATA_LENGTH + 1], sum == 0);
        const uint16_t width = config[1] | (static_cast<uint16_t>(config[2]) << 8U);
        const uint16_t height = config[3] | (static_cast<uint16_t>(config[4]) << 8U);
        const uint8_t maxPoints = config[5] & 0x0F;
#if FASTBEE_JC_V3_APP
        const uint8_t checksum = config[GT911_CONFIG_DATA_LENGTH];
        const uint8_t fresh = config[GT911_CONFIG_DATA_LENGTH + 1];
        const uint8_t expected = static_cast<uint8_t>(checksum - sum);
        if (fresh != 0) {
            error = "SCREEN_TOUCH_GT911_CONFIG_PENDING";
            return false;
        }
        // Only the measured header and checksum pair qualify for independent
        // live reports. A matching additive residue alone is insufficient.
        if (_profileReads && std::memcmp(_configSnapshot, config, sizeof(config)) != 0) {
            error = "SCREEN_TOUCH_GT911_CONFIG_CHANGED";
            return false;
        }
        if ((checksum == 0xeb || checksum == 0xc9) && expected == 0xc9 &&
            width == _config.width && height == _config.height && maxPoints == 5 &&
            config[0] == 0x63 && config[6] == 0x0d && (config[15] & 0x0f) == 15) {
            // A missed or pending read consumes an attempt, not a confirmation.
            // Even C9 requires three complete, matching reads in this startup.
            if (_profileReads != attempt) {
                error = "SCREEN_TOUCH_GT911_CONFIG_CONFIRM";
                return false;
            }
            if (!attempt) std::memcpy(_configSnapshot, config, sizeof(config));
            ++_profileReads;
            if (!sum) {
                error = "SCREEN_TOUCH_GT911_CONFIG_CONFIRM";
                return false;
            }
        }
        if (attempt == 2 && sum) {
            LOGGER.warningf("GT911: V3 config=%ux%u points=%u version=%02X checksum=%02X expected=%02X fresh=%02X",
                            width, height, maxPoints, config[0], checksum, expected, fresh);
        }
#endif
        if (sum != 0) {
            error = "SCREEN_TOUCH_GT911_CONFIG_CHECKSUM_INVALID";
            return false;
        }
        // Zero-filled/uninitialized memory has a valid additive checksum too.
        // Never commit that as a vendor configuration merely by changing its
        // touch-count byte. The mapping/electrode data must come from a valid
        // controller configuration, not an invented generic fallback table.
        if (!width || width == 0xFFFFU || !height || height == 0xFFFFU ||
            !maxPoints || maxPoints > GT911_MAX_POINTS) {
            LOGGER.infof("GT911: config not ready width=%u height=%u maxPoints=%u",
                         width, height, maxPoints);
            error = "SCREEN_TOUCH_GT911_CONFIG_INVALID";
            return false;
        }
        _controllerWidth = width;
        _controllerHeight = height;
#if FASTBEE_JC_P4_DISPLAY
        // Preserve the vendor config. poll() rejects multiple contacts and
        // waits for all fingers to lift before accepting another gesture.
        if (width != _config.width || height != _config.height) {
            error = "SCREEN_TOUCH_JC_RESOLUTION";
            return false;
        }
        return true;
#else
        const uint8_t points = (config[5] & 0xF0U) | 1U;
        const uint8_t checksum = config[GT911_CONFIG_DATA_LENGTH] + config[5] - points;
        const uint8_t fresh = 1;
        // Even an already-single-touch config follows the vendor refresh
        // sequence on initialization; normal polling never rewrites config.
        if (!writeRegister(GT911_REG_TOUCH_NUMBER, &points, 1) ||
            !writeRegister(GT911_REG_CONFIG_CHECKSUM, &checksum, 1) ||
            !writeRegister(GT911_REG_CONFIG_FRESH, &fresh, 1)) {
            // A failed I2C acknowledgement may still mean the device received
            // bytes. Restore the original values and commit only if both
            // restoration writes succeeded; never continue with partial data.
            const bool restoredPoints = writeRegister(GT911_REG_TOUCH_NUMBER, config + 5, 1);
            const bool restoredChecksum = writeRegister(GT911_REG_CONFIG_CHECKSUM, config + GT911_CONFIG_DATA_LENGTH, 1);
            const bool restored = restoredPoints && restoredChecksum &&
                writeRegister(GT911_REG_CONFIG_FRESH, &fresh, 1);
            error = restored ? "SCREEN_TOUCH_GT911_CONFIG_WRITE_FAILED" :
                               "SCREEN_TOUCH_GT911_CONFIG_RESTORE_FAILED";
            return false;
        }
        delay(20);
        uint8_t actualPoints = 0, actualChecksum = 0;
        if (!readRegister(GT911_REG_TOUCH_NUMBER, &actualPoints, 1) ||
            !readRegister(GT911_REG_CONFIG_CHECKSUM, &actualChecksum, 1) ||
            actualPoints != points || actualChecksum != checksum) {
            error = "SCREEN_TOUCH_GT911_CONFIG_VERIFY_FAILED";
            return false;
        }
        LOGGER.infof("GT911: single-touch config applied maxPoints=%u checksum=0x%02X", actualPoints & 0x0F, actualChecksum);
        return true;
#endif
    }

    void logPoint(const TouchPoint& point) {
        if (_loggedPoints >= 8) return;
        ++_loggedPoints;
        LOGGER.infof("GT911: event=%s x=%u y=%u id=%u",
                  point.pressed ? "down" : "up", point.x, point.y, point.contactId);
    }
    static uint16_t scaleCoordinate(uint16_t value, uint16_t sourceExtent,
                                    uint16_t targetExtent) {
        if (targetExtent <= 1) return 0;
        if (sourceExtent <= 1) {
            return value < targetExtent ? value : targetExtent - 1;
        }
        if (value >= sourceExtent) value = sourceExtent - 1;
        return static_cast<uint16_t>(
            (static_cast<uint32_t>(value) * (targetExtent - 1U)) /
            (sourceExtent - 1U));
    }

    void transform(uint16_t nativeX, uint16_t nativeY,
                   uint16_t& logicalX, uint16_t& logicalY) const {
        const uint16_t maxX = _config.width - 1U;
        const uint16_t maxY = _config.height - 1U;
        switch (_config.rotation & 3U) {
            case 1:
                logicalX = nativeY;
                logicalY = maxX - nativeX;
                break;
            case 2:
                logicalX = maxX - nativeX;
                logicalY = maxY - nativeY;
                break;
            case 3:
                logicalX = maxY - nativeY;
                logicalY = nativeX;
                break;
            default:
                logicalX = nativeX;
                logicalY = nativeY;
                break;
        }
    }

    void resetController(bool selectAlternateAddress) {
        if (_config.touchRst < 0) return;
        _pinsConfigured = true;
        const uint8_t resetPin = static_cast<uint8_t>(_config.touchRst);
        pinMode(resetPin, OUTPUT);
        digitalWrite(resetPin, LOW);
        if (_config.touchInt >= 0) {
            const uint8_t interruptPin = static_cast<uint8_t>(_config.touchInt);
            pinMode(interruptPin, OUTPUT);
            // GT911 samples INT during reset: LOW selects 0x5D, HIGH 0x14.
            digitalWrite(interruptPin, selectAlternateAddress ? HIGH : LOW);
        }
        delay(12);
        digitalWrite(resetPin, HIGH);
        delay(12);
        if (_config.touchInt >= 0) {
            pinMode(static_cast<uint8_t>(_config.touchInt), INPUT);
        }
        delay(50);
    }

#if FASTBEE_JC_P4_DISPLAY
    enum class JcProbe { Missing, Found, Uncertain };

    JcProbe identifyJcTouch(uint8_t address) {
        _address = address;
        // ESP32 Wire defers the register pointer until requestFrom().
        // A separate address-only STOP distinguishes NACK from a short read.
        {
            I2CBusLock lock(50);
            TwoWire* wire = lock.locked() ? touchWireLocked() : nullptr;
            if (!wire) return JcProbe::Uncertain;
            wire->beginTransmission(address);
            const uint8_t status = wire->endTransmission(true);
            if (status == 2) return JcProbe::Missing;
            if (status != 0) return JcProbe::Uncertain;
        }
        uint8_t id[4] = {};
        if (!readRegister(GT911_REG_PRODUCT_ID, id, sizeof(id))) return JcProbe::Uncertain;
        return std::memcmp(id, "911", 4) == 0 ? JcProbe::Found : JcProbe::Missing;
    }
#else
    bool probeAddress(uint8_t address) {
        _address = address;
        uint8_t productId[4] = {};
        if (!readRegister(GT911_REG_PRODUCT_ID, productId, sizeof(productId))) {
            _address = 0;
            return false;
        }
        bool recognizable = false;
        for (uint8_t value : productId) {
            if ((value >= '0' && value <= '9') ||
                (value >= 'A' && value <= 'Z')) {
                recognizable = true;
                break;
            }
        }
        if (!recognizable) _address = 0;
        return recognizable;
    }
#endif

    bool clearStatus() {
        const uint8_t clear = 0;
        return writeRegister(GT911_REG_STATUS, &clear, 1);
    }

    TwoWire* touchWireLocked() {
        const void* owner = nullptr;
        if (_address == GT911_ADDRESS_PRIMARY && _leased) owner = this;
        if (_address == GT911_ADDRESS_SECONDARY && _alternateLeased) owner = &_alternateOwner;
        auto& bus = I2CBusManager::instance();
        return owner && bus.ownsAddress(owner, _address) ? bus.wire(owner) : nullptr;
    }

    bool readRegister(uint16_t reg, uint8_t* data, size_t length) {
        if (!_leased || _address == 0 || !data || length == 0 || length > 32) {
            return false;
        }
        I2CBusLock lock(50);
        TwoWire* wire = lock.locked() ? touchWireLocked() : nullptr;
        if (!wire) return false;
        wire->beginTransmission(_address);
        const bool highWritten = wire->write(static_cast<uint8_t>(reg >> 8U)) == 1;
        const bool lowWritten = highWritten && wire->write(static_cast<uint8_t>(reg)) == 1;
        // End every attempted transaction, but never issue a read with a
        // truncated register pointer. Only a complete pointer keeps the bus.
        const uint8_t status = wire->endTransmission(!lowWritten);
        if (!lowWritten || status != 0) return false;
        const size_t received = wire->requestFrom(
            _address, static_cast<uint8_t>(length));
        if (received != length) {
            // A broken adapter must not hold the shared lock indefinitely.
            for (size_t i = 0; i < 32 && wire->available() > 0; ++i) {
                if (wire->read() < 0) break;
            }
            return false;
        }
        // Do not expose a partial touch/config record as a successful read.
        uint8_t complete[32];
        for (size_t i = 0; i < length; ++i) {
            if (wire->available() <= 0) return false;
            const int value = wire->read();
            if (value < 0 || value > 255) return false;
            complete[i] = static_cast<uint8_t>(value);
        }
        if (wire->available() != 0) return false;
        std::memcpy(data, complete, length);
        return true;
    }

    bool writeRegister(uint16_t reg, const uint8_t* data, size_t length) {
#if FASTBEE_JC_V3_APP
        // V3 never stages or commits configuration, including the checksum.
        // Only a status ACK and the normal, validated coordinate-mode command
        // are permitted. Report-only operation cannot change the mode.
        if (!data || length != 1 || data[0] ||
            (reg != GT911_REG_STATUS && (_reportOnly || reg != GT911_REG_COMMAND))) return false;
#endif
        if (!_leased || _address == 0 || !data || length == 0 || length > 29) {
            return false;
        }
        I2CBusLock lock(50);
        TwoWire* wire = lock.locked() ? touchWireLocked() : nullptr;
        if (!wire) return false;
        wire->beginTransmission(_address);
        const bool highWritten = wire->write(static_cast<uint8_t>(reg >> 8U)) == 1;
        const bool lowWritten = highWritten && wire->write(static_cast<uint8_t>(reg)) == 1;
        const bool payloadWritten = lowWritten && wire->write(data, length) == length;
        const uint8_t status = wire->endTransmission();
        return payloadWritten && status == 0;
    }

    DisplayConfigParams _config{};
    TouchPoint _lastPoint{};
    uint16_t _controllerWidth = 0;
    uint16_t _controllerHeight = 0;
    uint8_t _address = 0;
    uint8_t _lastStatus = 0, _loggedPoints = 0;
    uint32_t _lastPollMs = 0, _lastDiagnosticMs = 0, _maxPollGapMs = 0;
    uint32_t _polls = 0, _readyReports = 0, _downReports = 0, _upReports = 0;
    uint32_t _readFailures = 0, _ackFailures = 0, _invalidReports = 0;
    bool _leased = false;
    bool _alternateLeased = false;
    bool _pinsConfigured = false;
    uint8_t _alternateOwner = 0;
    bool _ready = false;
#if FASTBEE_JC_V3_APP
    uint8_t _configSnapshot[GT911_CONFIG_LENGTH] = {};
    uint8_t _workingConfig[GT911_CONFIG_LENGTH] = {};
    uint8_t _moduleId = 0xff;
    bool _workingReady = false, _auditMismatch = false;
    uint32_t _snapshotHash = 0, _auditAt = 0;
    uint8_t _localChecksum = 0, _burstChecksum = 0;
    uint8_t _auditStep = 0, _stepFailures = 0;
    uint16_t _auditFailures = 0, _auditSum = 0;
    uint32_t _busErrors = 0, _changedReports = 0, _readRetries = 0, _recoveredReads = 0;
    uint8_t _profileReads = 0;
    bool _reportOnly = false;
#endif
    bool _wasPressed = false;
    bool _waitForIdle = false;
    bool _pollFailing = false;
    uint32_t _pollFailureSinceMs = 0;
};

}  // namespace

#endif

std::unique_ptr<ITouchBackend> createTouchBackend(
        const DisplayConfigParams& config, String& error) {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    if (strcasecmp(config.touchBackend, "none") == 0) {
        error = "";
        return nullptr;
    }
#if FASTBEE_BOARD_OSPTEK_4PRO
    if (!strcasecmp(config.touchBackend, "ft6336u") && config.matchesOsptekBoard())
        return createFt6336TouchBackend(error);
#else
    if (strcasecmp(config.touchBackend, "gt911") == 0) {
        std::unique_ptr<ITouchBackend> backend(
            new (std::nothrow) Gt911TouchBackend());
        if (!backend) error = "SCREEN_TOUCH_ALLOCATION_FAILED";
        return backend;
    }
#endif
    error = "SCREEN_TOUCH_BACKEND_UNSUPPORTED";
#else
    (void)config;
    error = "SCREEN_UI_NOT_AVAILABLE_ON_TARGET";
#endif
    return nullptr;
}

}  // namespace Screen
}  // namespace FastBee
