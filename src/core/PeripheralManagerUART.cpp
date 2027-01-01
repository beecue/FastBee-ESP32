#include "core/PeripheralManager.h"
#if FASTBEE_ENABLE_UART_FRAMES
#include "core/FeatureBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "core/MemoryBudget.h"
#include "core/UartFrameParams.h"
#include "core/UartFramePolicy.h"
#include "core/PeriphExecManager.h"
#include <esp_timer.h>
#endif
#if FASTBEE_ENABLE_CAMERA
#include "core/CameraCondition.h"
#include "core/RuntimeFeatureManager.h"
#include <esp_timer.h>
#endif
#include "core/AsyncExecTypes.h"
#include "core/ChipConfig.h"
#include "core/UartPortPolicy.h"
#include "core/SensorConfigEpoch.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/RobotSensorEvents.h"
#endif
#include "PeripheralManagerUartSupport.h"
#include "systems/LoggerSystem.h"
#include <esp_arduino_version.h>

namespace FastBee { namespace PeripheralUart {
HardwareSerial* serialForPort(uint8_t port) {
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
    // ESP32-S3: Serial is HWCDC (USB), Serial0 is UART0
    if (port == 0) return &Serial0;
#else
    if (port == 0) return &Serial;
#endif
#if CHIP_UART_COUNT >= 2
    if (port == 1) return &Serial1;
#endif
#if CHIP_UART_COUNT >= 3
    if (port == 2) return &Serial2;
#endif
    return nullptr;
}

uint16_t boundedUartAvailable(HardwareSerial* serial) {
    if (!serial) return 0;
    const int available = serial->available();
    if (available <= 0) return 0;
    return available > UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(available);
}
} }

namespace {
bool installUartReceiveFaultObserver(HardwareSerial* serial, uint8_t port, uint32_t generation) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    if (!serial || !port || port >= 3 || !generation) return false;
    serial->onReceiveError([port, generation](hardwareSerial_error_t error) {
        using Fault = FastBee::UartReceiveFault;
        switch (error) {
            case UART_FIFO_OVF_ERROR: Fault::observe(port, generation, Fault::Error::FifoOverflow); break;
            case UART_BUFFER_FULL_ERROR: Fault::observe(port, generation, Fault::Error::BufferFull); break;
            case UART_FRAME_ERROR: Fault::observe(port, generation, Fault::Error::Frame); break;
            case UART_PARITY_ERROR: Fault::observe(port, generation, Fault::Error::Parity); break;
            case UART_BREAK_ERROR: Fault::observe(port, generation, Fault::Error::Break); break;
            default: break;
        }
    });
    // The installed Core API returns void and exposes no event-task creation
    // result. This confirms callback registration only, never observer readiness.
    return true;
#else
    (void)serial; (void)port; (void)generation;
    return false; // Unverified SDKs must not pretend to monitor hardware errors.
#endif
}
constexpr uint8_t UART_PORT_UNASSIGNED = 255;
uint32_t uartSerialConfig(const PeripheralConfig& config) {
    const uint8_t dataBits = config.params.uart.dataBits;
    const uint8_t parity = config.params.uart.parity;
    const bool twoStopBits = config.params.uart.stopBits == 2;

    switch (dataBits) {
        case 5:
            if (parity == 1) return twoStopBits ? SERIAL_5O2 : SERIAL_5O1;
            if (parity == 2) return twoStopBits ? SERIAL_5E2 : SERIAL_5E1;
            return twoStopBits ? SERIAL_5N2 : SERIAL_5N1;
        case 6:
            if (parity == 1) return twoStopBits ? SERIAL_6O2 : SERIAL_6O1;
            if (parity == 2) return twoStopBits ? SERIAL_6E2 : SERIAL_6E1;
            return twoStopBits ? SERIAL_6N2 : SERIAL_6N1;
        case 7:
            if (parity == 1) return twoStopBits ? SERIAL_7O2 : SERIAL_7O1;
            if (parity == 2) return twoStopBits ? SERIAL_7E2 : SERIAL_7E1;
            return twoStopBits ? SERIAL_7N2 : SERIAL_7N1;
        case 8:
        default:
            if (parity == 1) return twoStopBits ? SERIAL_8O2 : SERIAL_8O1;
            if (parity == 2) return twoStopBits ? SERIAL_8E2 : SERIAL_8E1;
            return twoStopBits ? SERIAL_8N2 : SERIAL_8N1;
    }
}

bool isProtocolOwnedUartId(const String& id) {
    return FastBee::isProtocolUartId(id.c_str());
}
#if FASTBEE_ENABLE_UART_FRAMES
// The pinned Arduino 3.x core creates its error event worker inside begin().
// operator bool() only reports driver installation. Inspect the protected
// handle via a pointer to the base member, without casting a global SerialN.
struct UartTaskView : HardwareSerial {
    static bool allocated(const HardwareSerial& port) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR == 3
        return (port.*(&UartTaskView::_eventTask)) != nullptr;
#else
        (void)port;
        return false;
#endif
    }
};

bool frameHeadroom(const char* starting = nullptr) {
    uint32_t floor = 0;
    if (starting) {
        auto& manager = FastBee::RuntimeFeatureManager::instance();
        for (size_t i = 0; i < manager.featureCount(); ++i) {
            const auto* meta = manager.getFeatureAt(i);
            if (meta && meta->compiled && !strcmp(meta->key, starting)) {
                floor = static_cast<uint32_t>(meta->minDramKB) * 1024U;
                break;
            }
        }
        if (!floor) return false;
    }
    return FastBee::UartFrames::hasHeadroom(FastBee::MemoryBudget::dram8Free(),
                                           FastBee::MemoryBudget::dram8Largest(), floor);
}

bool frameEnabled(const FastBee::UartFrames::Settings& s) {
    auto& features = FastBee::RuntimeFeatureManager::instance();
    auto& budget = FastBee::FeatureBudgetRegistry::instance();
    if (!budget.checked() || !features.shouldEnable("uartFrames") || budget.isDenied("uartFrames")) return false;
#if FASTBEE_ENABLE_LORA_UART
    if (s.mode == FastBee::UartFrames::LoRa)
        return features.shouldEnable("loraUart") && !budget.isDenied("loraUart");
#endif
    return s.mode == FastBee::UartFrames::Binary;
}

bool frameRulesCompatible(const PeripheralConfig& c) {
    auto& manager = PeriphExecManager::getInstance();
    // Never wait on the rule graph while holding the peripheral mutex.
    MutexGuard guard(manager.getRulesMutex(), 0);
    if (!guard.isLocked()) return false;
    for (const auto& entry : manager.getRules()) {
        const auto& rule = entry.second;
        for (const auto& trigger : rule.triggers)
            if (trigger.triggerPeriphId == c.id ||
                (trigger.eventId.startsWith("ds:") && c.id == trigger.eventId.c_str() + 3))
                return false;
        for (const auto& action : rule.actions) {
            if (action.actionType == static_cast<uint8_t>(ExecActionType::ACTION_SCRIPT) &&
                action.actionValue.indexOf(c.id) >= 0) return false;
            if (action.targetPeriphId != c.id) continue;
            uint8_t wire[FastBee::UartFrames::MaxWire];
            if (action.actionType != static_cast<uint8_t>(ExecActionType::ACTION_UART_SEND) ||
                action.useReceivedValue || !FastBee::UartFrames::encode(c.params.uart.frame,
                    action.actionValue.c_str(), action.actionValue.length(), wire)) return false;
        }
    }
    return true;
}

uint64_t frameClockMs() { return static_cast<uint64_t>(esp_timer_get_time()) / 1000; }
void accountFrameBytes(uint32_t& counter, size_t bytes) {
    counter = bytes > UINT32_MAX - counter ? UINT32_MAX : counter + static_cast<uint32_t>(bytes);
}
#endif
}
using FastBee::PeripheralUart::serialForPort;
using FastBee::PeripheralUart::boundedUartAvailable;

// Called under the existing PeripheralManager lock; lease and I/O semantics
// are unchanged from the monolithic manager implementation.
bool PeripheralManager::validateUartCapacity(const PeripheralConfig& candidate,
                                             const String& excludeId,
                                             String& errorMsg) const {
    if (candidate.type != PeripheralType::UART || !candidate.enabled ||
        isProtocolOwnedUartId(candidate.id)) {
        return true;
    }
#if FASTBEE_ENABLE_UART_FRAMES
    if (candidate.params.uart.frame.mode) {
        if (!frameEnabled(candidate.params.uart.frame)) {
            errorMsg = "UART_FRAME_FEATURE_NOT_READY";
            return false;
        }
        for (const auto& pair : peripherals) {
            if (pair.first != excludeId && pair.second.enabled && pair.second.type == PeripheralType::UART &&
                pair.second.params.uart.frame.mode) {
                errorMsg = "UART_FRAME_RECEIVER_IN_USE";
                return false;
            }
        }
        if (!frameRulesCompatible(candidate)) {
            errorMsg = "UART_FRAME_RULE_CONFLICT_OR_BUSY";
            return false;
        }
    }
#endif

#if CHIP_UART_COUNT <= 1
    errorMsg = "UART_RESOURCE_EXHAUSTED: UART0 reserved for logging/USB; no generic UART port available";
    return false;
#else
    size_t enabledGenericUarts = 0;
    for (const auto& pair : peripherals) {
        if (!excludeId.isEmpty() && pair.first == excludeId) continue;
        const PeripheralConfig& existing = pair.second;
        if (existing.enabled && existing.type == PeripheralType::UART &&
            !isProtocolOwnedUartId(existing.id)) {
            ++enabledGenericUarts;
        }
    }

    bool protocolConfigured = false;
    for (const auto& pair : peripherals) {
        if (pair.second.enabled && pair.second.type == PeripheralType::UART &&
            isProtocolOwnedUartId(pair.second.id)) protocolConfigured = true;
    }
    size_t genericCapacity = static_cast<size_t>(CHIP_UART_COUNT - 1);
    for (uint8_t port = 1; port < CHIP_UART_COUNT && port < FastBee::UartPortLease::PORT_COUNT; ++port) {
        if ((protocolConfigured && port == FastBee::serviceUartPort(CHIP_UART_COUNT)) ||
            (!FastBee::UartPortLease::available(port) && !uartPortLeases[port].owned())) --genericCapacity;
    }
    if (enabledGenericUarts >= genericCapacity) {
        errorMsg = String("UART_RESOURCE_EXHAUSTED: all ") + String(genericCapacity) +
                   " generic UART port(s) are in use; UART0 is reserved for logging/USB";
        return false;
    }
    return true;
#endif
}

HardwareSerial* PeripheralManager::getUartSerial(const String& id) {
    auto it = uartPortById.find(id);
    if (it == uartPortById.end()) return nullptr;
    if (it->second >= FastBee::UartPortLease::PORT_COUNT || !uartPortLeases[it->second].owned()) return nullptr;
    return serialForPort(it->second);
}

bool PeripheralManager::isUartEventOriginCurrent(const FastBee::UartEventOrigin& origin) const {
    if (origin.unbound()) return true;
    if (!origin.required || !origin.configEpoch || !origin.receiveGeneration) return false;
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
    // Bounded observation only, before entering PM. A robot origin cannot
    // fall through and accidentally validate against an equal UART token.
    if (origin.sensorSource) return FastBee::Robot::robotSensorEventCurrent(origin);
#endif
#if FASTBEE_ENABLE_CAMERA
    if (origin.cameraSource) {
        const auto* slot = FastBee::Camera::compiledSlot();
        return slot && FastBee::RuntimeFeatureManager::instance().shouldEnable("camera") &&
               FastBee::Camera::conditionCurrent(*slot->owner, origin,
                   static_cast<uint64_t>(esp_timer_get_time()) / 1000);
    }
#endif
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) return false;
    const uint32_t epoch = FastBee::SensorConfigEpoch::current();
    // No callbacks or I/O under this lock. The allocator never reuses a receive
    // generation, even when a controller changes owners with the same config.
    for (const auto& entry : uartPortById) {
        const uint8_t port = entry.second;
        if (port > 0 && port < FastBee::UartPortLease::PORT_COUNT &&
            uartPortLeases[port].owned() &&
            origin.matches(epoch, uartReceiveGenerations.current(port)) &&
            FastBee::UartReceiveFault::healthy(port, origin.receiveGeneration)) return true;
    }
    return false;
}

uint32_t PeripheralManager::getUartReceiveGeneration(const String& id) const {
    RecursiveMutexGuard guard(_mutex, 0);
    if (!guard.isLocked()) return 0;
    const auto it = uartPortById.find(id);
    if (it == uartPortById.end() || it->second >= FastBee::UartPortLease::PORT_COUNT ||
        !uartPortLeases[it->second].owned()) return 0;
    const uint32_t generation = uartReceiveGenerations.current(it->second);
    return FastBee::UartReceiveFault::healthy(it->second, generation) ? generation : 0;
}

bool PeripheralManager::setupUartHardware(const PeripheralConfig& config) {
#if FASTBEE_ENABLE_UART_FRAMES
    const auto& framing = config.params.uart.frame;
    if (framing.mode) {
        auto fail = [&](const char* why) {
            lastEnableError = why;
            auto it = runtimeStates.find(config.id);
            if (it != runtimeStates.end()) it->second.lastError = why;
            return false;
        };
        if (!FastBee::UartFrames::admissible(config)) return fail("UART_FRAME_INVALID");
        if (!frameEnabled(framing)) return fail("UART_FRAME_FEATURE_NOT_READY");
#if FASTBEE_ENABLE_LORA_UART
        if (framing.mode == FastBee::UartFrames::LoRa && !uartFrameBatches.allows(framing))
            return fail("UART_FRAME_NEW_BATCH_REQUIRED");
#endif
        if (!PeriphExecManager::getInstance().isInitialized())
            return fail("UART_FRAME_WAIT_RULES");
        const char* required = "uartFrames";
#if FASTBEE_ENABLE_LORA_UART
        if (framing.mode == FastBee::UartFrames::LoRa) required = "loraUart";
#endif
        if (!frameHeadroom(required)) return fail("UART_FRAME_MEMORY_PRESSURE");
    }
#endif
    if (config.pinCount < 2) {
        LOG_WARNINGF("Peripheral Manager: UART '%s' requires RX/TX pins", config.id.c_str());
        return false;
    }

    if (isProtocolOwnedUartId(config.id)) {
        LOG_INFOF("Peripheral Manager: UART '%s' reserved for protocol stack, skip generic serial init",
                  config.id.c_str());
        auto stateIt = runtimeStates.find(config.id);
        if (stateIt != runtimeStates.end()) {
            stateIt->second.state.comm.isConnected = false;
            stateIt->second.state.comm.port = UART_PORT_UNASSIGNED;
            stateIt->second.state.comm.rxAvailable = 0;
        }
        return true;
    }

    String capacityError;
    if (!validateUartCapacity(config, config.id, capacityError)) {
        lastEnableError = capacityError;
        LOG_WARNINGF("Peripheral Manager: %s", capacityError.c_str());
        return false;
    }

    uint8_t rxPin = config.pins[0];
    uint8_t txPin = config.pins[1];
    uint8_t port = UART_PORT_UNASSIGNED;

    auto existing = uartPortById.find(config.id);
    if (existing != uartPortById.end()) {
        port = existing->second;
        if (port >= FastBee::UartPortLease::PORT_COUNT || !uartPortLeases[port].owned()) {
            lastEnableError = "UART_LEASE_LOST: refusing to reinitialize another owner";
            return false;
        }
    } else {
        bool used[CHIP_UART_COUNT] = {false};
        used[0] = true; // UART0 is exclusively reserved for logging/USB.
        // Configuration intent reserves the protocol's fixed controller even
        // before Modbus starts. Runtime leases still arbitrate actual owners.
        for (const auto& pair : peripherals) {
            if (pair.second.enabled && pair.second.type == PeripheralType::UART &&
                isProtocolOwnedUartId(pair.second.id)) {
                const uint8_t reserved = FastBee::serviceUartPort(CHIP_UART_COUNT);
                if (reserved < CHIP_UART_COUNT) used[reserved] = true;
            }
        }
        for (const auto& pair : uartPortById) {
            if (pair.second < CHIP_UART_COUNT) used[pair.second] = true;
        }
        for (uint8_t i = 1; i < CHIP_UART_COUNT && i < FastBee::UartPortLease::PORT_COUNT; i++) {
            if (!used[i] && uartPortLeases[i].acquire(i, FastBee::ResourceConsumerRole::Peripheral,
                                                    config.id.c_str())) {
                port = i;
                break;
            }
        }
    }

    HardwareSerial* serial = serialForPort(port);
    if (!serial) {
        if (port < FastBee::UartPortLease::PORT_COUNT && uartPortLeases[port].owned())
            uartPortLeases[port].releaseAfterStop();
        lastEnableError = "UART_RESOURCE_BUSY: controller is owned by another service";
        LOG_WARNINGF("Peripheral Manager: No free UART port for '%s'", config.id.c_str());
        return false;
    }

    // Every actual begin is a new receive stream, including re-beginning an
    // already owned controller without a configuration epoch change.
    if (!uartReceiveGenerations.begin(port)) {
        if (existing == uartPortById.end()) uartPortLeases[port].releaseAfterStop();
        lastEnableError = "UART_RECEIVE_GENERATION_EXHAUSTED";
        return false;
    }
    const uint32_t generation = uartReceiveGenerations.current(port);
    // Even same-config begin must remove old driver bytes/events and callbacks.
    // The controller lease remains held throughout this explicit restart.
    if (existing != uartPortById.end()) serial->end();
    FastBee::UartReceiveFault::arm(port, generation);
    if (!installUartReceiveFaultObserver(serial, port, generation)) {
        FastBee::UartReceiveFault::disarm(port, generation);
        uartReceiveGenerations.end(port);
        serial->end();
        uartPortLeases[port].releaseAfterStop();
        uartPortById.erase(config.id);
        lastEnableError = "UART_RX_ERROR_OBSERVER_UNSUPPORTED";
        return false;
    }
    uartPortById[config.id] = port;
    uint32_t baud = config.params.uart.baudRate > 0
        ? config.params.uart.baudRate : UART_DEFAULT_BAUD_RATE;
    serial->begin(baud, uartSerialConfig(config), rxPin, txPin);
    if (!*serial) {
        FastBee::UartReceiveFault::disarm(port, generation);
        serial->end();
        uartReceiveGenerations.end(port);
        uartPortLeases[port].releaseAfterStop();
        uartPortById.erase(config.id);
        lastEnableError = "UART_DRIVER_INIT_FAILED";
        return false;
    }
    serial->setTimeout(0);
#if FASTBEE_ENABLE_UART_FRAMES
    if (framing.mode) {
        const auto failAfterBegin = [&](const char* reason) {
            lastEnableError = teardownHardware(config) ? reason : "HARDWARE_CLEANUP_PENDING";
            auto it = runtimeStates.find(config.id);
            if (it != runtimeStates.end()) it->second.lastError = lastEnableError;
            return false;
        };
        if (!UartTaskView::allocated(*serial)) return failAfterBegin("UART_FRAME_OBSERVER_UNAVAILABLE");
        if (!frameHeadroom()) return failAfterBegin("UART_FRAME_MEMORY_PRESSURE");
        if (!uartFrameReceiver.begin(framing, generation)) return failAfterBegin("UART_FRAME_INIT_FAILED");
        uartFrameLastPoll = frameClockMs();
#if FASTBEE_ENABLE_LORA_UART
        if (framing.mode == FastBee::UartFrames::LoRa) {
            auto owner = peripherals.find(config.id);
            if (owner == peripherals.end() || &owner->second != &config)
                return failAfterBegin("UART_FRAME_BINDING_CHANGED");
            uartFrameBatches.consume(owner->second.params.uart.frame);
        }
#endif
    }
#endif
    auto stateIt = runtimeStates.find(config.id);
    if (stateIt != runtimeStates.end()) {
        stateIt->second.state.comm.bytesSent = 0;
        stateIt->second.state.comm.bytesReceived = 0;
        stateIt->second.state.comm.isConnected = true;
        stateIt->second.state.comm.port = port;
        stateIt->second.state.comm.rxAvailable = boundedUartAvailable(serial);
    }
    LOG_INFOF("Peripheral Manager: UART '%s' initialized on Serial%d RX=%d TX=%d baud=%lu framing=%s",
              config.id.c_str(), port, rxPin, txPin, (unsigned long)baud,
              uartFramingName(config).c_str());
    return true;
}

#if FASTBEE_ENABLE_UART_FRAMES
void PeripheralManager::pollUartFrameReceiver(bool suspend) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) return;
    for (const auto& item : peripherals) {
        const auto& c = item.second;
        if (!c.enabled || c.type != PeripheralType::UART || !c.params.uart.frame.mode) continue;
        auto state = runtimeStates.find(c.id);
        if (state == runtimeStates.end()) continue;
        auto& rt = state->second;
        if (!frameEnabled(c.params.uart.frame)) {
            if (uartPortById.count(c.id) && deinitHardware(c.id)) rt.lastError = "UART_FRAME_DISABLED";
            continue;
        }
        if (rt.lastError == "UART_FRAME_WAIT_RULES" && !suspend) {
            // Startup initializes peripheral hardware before the rule graph.
            // Defer this one admission. A rejected admission is not retried.
            rt.lastError = "";
            if (!initHardware(c.id)) rt.lastError = lastEnableError;
            return;
        }
        const auto binding = uartPortById.find(c.id);
        if (binding == uartPortById.end()) continue;
        const uint8_t port = binding->second;
        auto* serial = getUartSerial(c.id);
        const uint32_t generation = uartReceiveGenerations.current(port);
        const uint64_t now = frameClockMs();
        const uint32_t tick = static_cast<uint32_t>(now);
        // The manager lock pins the lease and binding. Only read atomics in
        // the byte loop; never reacquire the lock or look up the map there.
        const auto current = [&]() {
            return generation && generation == uartFrameReceiver.generation() &&
                   generation == uartReceiveGenerations.current(port) &&
                   FastBee::UartReceiveFault::healthy(port, generation);
        };
        if (!serial || !current()) {
            if (generation && generation == uartFrameReceiver.generation()) uartFrameReceiver.loss(tick);
            if (deinitHardware(c.id)) rt.lastError = "UART_FRAME_RX_FAULT_RESTART_REQUIRED";
            return;
        }
        const uint64_t gap = now - uartFrameLastPoll;
        uartFrameLastPoll = now;
        size_t n = 0;
        const bool blocked = suspend || rt.memorySuspended || !frameHeadroom() ||
                             gap > uartFrameReceiver.sample().ttlMs;
        using Poll = FastBee::UartFrames::Receiver::Poll;
        const auto result = uartFrameReceiver.poll(*serial, now, blocked, n, current);
        if (result != Poll::Ready) {
            rt.lastError = result == Poll::Discarded ? "UART_FRAME_BACKLOG_DISCARDED" : "UART_FRAME_READ_FAILED";
            return;
        }
        accountFrameBytes(rt.state.comm.bytesReceived, n);
        // The entire snapshot was consumed. Live status samples the driver separately.
        rt.state.comm.rxAvailable = 0;
        if (n) rt.lastActivity = tick;
        if (uartFrameReceiver.sample().fresh(now)) rt.lastError = "";
        return;
    }
}

bool PeripheralManager::readUartFrame(const String& id, uint32_t epoch, FastBee::UartFrames::Sample& out) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || !FastBee::SensorConfigEpoch::matches(epoch) || !frameHeadroom()) return false;
    const auto* c = getPeripheral(id);
    const auto state = runtimeStates.find(id);
    if (!c || c->type != PeripheralType::UART || !c->enabled || !frameEnabled(c->params.uart.frame) ||
        state == runtimeStates.end() || state->second.memorySuspended || !uartFrameReceiver.generation() ||
        getUartReceiveGeneration(id) != uartFrameReceiver.generation()) return false;
    out = uartFrameReceiver.sample();
    return true;
}

bool PeripheralManager::sendUartFrame(const String& id, uint32_t epoch, const String& literal) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || !FastBee::SensorConfigEpoch::matches(epoch) || !frameHeadroom()) return false;
    const auto* c = getPeripheral(id);
    auto state = runtimeStates.find(id);
    if (!c || c->type != PeripheralType::UART || !c->enabled || !frameEnabled(c->params.uart.frame) ||
        state == runtimeStates.end() || state->second.memorySuspended || !uartFrameReceiver.generation() ||
        getUartReceiveGeneration(id) != uartFrameReceiver.generation()) return false;
    uint8_t bytes[FastBee::UartFrames::MaxWire];
    const size_t len = FastBee::UartFrames::encode(c->params.uart.frame, literal.c_str(), literal.length(), bytes);
    auto* serial = getUartSerial(id);
    if (!len || !serial || serial->availableForWrite() < static_cast<int>(len)) return false;
    const size_t sent = serial->write(bytes, len);
    accountFrameBytes(state->second.state.comm.bytesSent, sent);
    if (sent) state->second.lastActivity = millis();
    if (sent != len) state->second.lastError = "UART_FRAME_INCOMPLETE_NO_RETRY";
    return sent == len;
}
#endif
