#include "core/PeripheralManager.h"
#include "core/AsyncExecTypes.h"
#include "core/ChipConfig.h"
#include "core/CheckedAdc.h"
#include <cstring>
#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/MotionPwm.h"
#endif
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
#include <esp32-hal-periman.h>

namespace {
// Arduino clears extra_type on every pin bus replacement. Compare the tag
// pointer, not its text: the same pin and channel may now have a new owner.
constexpr char kManagedLedcTag[] = "FastBee LEDC";

bool ownsLedcPin(const FastBee::LedcResourceSnapshot::Lease& lease) {
    return lease.channel < CHIP_MAX_PWM_CH && perimanGetPinBusType(lease.pin) == ESP32_BUS_TYPE_LEDC &&
           perimanGetPinBusNum(lease.pin) == lease.channel &&
           perimanGetPinBusExtraType(lease.pin) == kManagedLedcTag;
}

bool exclusiveLedcChannel(uint8_t pin, uint8_t channel) {
    // ledcAttachChannel silently joins an occupied channel. Screen backlights
    // and other SDK clients are not necessarily present in the PM ledger.
    for (uint8_t other = 0; other < SOC_GPIO_PIN_COUNT; ++other) {
        if (other == pin || !perimanPinIsValid(other) ||
            perimanGetPinBusType(other) != ESP32_BUS_TYPE_LEDC) continue;
        const int actual = perimanGetPinBusNum(other); // bus channel is the timer
        if (actual < 0 || actual >= CHIP_MAX_PWM_CH || actual == channel) return false;
    }
    return true;
}
}  // namespace

bool PeripheralManager::managedLedcWritable(const String& id, uint8_t pin, uint8_t channel,
                                            bool commandScript, bool releasing) const {
    if (pin == 255 || id.length() != std::strlen(id.c_str()) ||
        (commandScript ? (channel != 255 || id.length() != 0) : (channel >= CHIP_MAX_PWM_CH || !id.length())))
        return false;
    for (const auto& lease : _ledcResourceLeases) {
        if (lease.pin != pin) continue;
        return lease.commandScript == commandScript && !std::strcmp(lease.id, id.c_str()) &&
               (commandScript || lease.channel == channel) && (releasing || !lease.cleanupFailed) &&
               ownsLedcPin(lease) && exclusiveLedcChannel(pin, lease.channel);
    }
    return false;
}
#endif

bool PeripheralManager::attachManagedLedc(const String& id, uint8_t pin,
                                         uint32_t frequency, uint8_t resolution,
                                         uint8_t channel, bool commandScript) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || _managedPinIo.hasGpio(pin) || _managedPinIo.hasDac(pin) || FastBee::adcPinUnavailable(pin) ||
        (!commandScript && id.length() == 0) || id.length() >= 41 ||
        std::strlen(id.c_str()) != id.length() || !isValidPin(pin) ||
        isReservedPin(pin) || isInputOnlyPin(pin) || (!commandScript && channel >= CHIP_MAX_PWM_CH) ||
        (commandScript && (channel != 255 || id.length() != 0)) ||
        frequency == 0 || resolution == 0 || resolution >= 32) return false;
#if FASTBEE_ENABLE_PID_CONTROL
    const bool pidPin = FastBee::Robot::MotionPwm::protectedPin(pin);
    if (pidPin != FastBee::Robot::MotionPwm::protectedOutput(id.c_str()) ||
        (pidPin && !FastBee::Robot::MotionPwm::initializing(id.c_str()))) return false;
#endif
    static_assert(CHIP_MAX_PWM_CH <= FastBee::LedcResourceSnapshot::CAPACITY, "LEDC ledger capacity");
    FastBee::LedcResourceSnapshot::Lease* available = nullptr;
    for (auto& lease : _ledcResourceLeases) {
        if (lease.pin == 255) { if (!available) available = &lease; continue; }
        if (lease.pin == pin) {
            // A failed cleanup retains its exact target until explicit release.
            // No alias, rename, parameter change or automatic recovery here.
            if (lease.commandScript != commandScript || std::strcmp(lease.id, id.c_str()) != 0 || lease.cleanupFailed ||
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
                (!commandScript && lease.channel != channel) ||
#else
                lease.channel != channel ||
#endif
                lease.requestedFrequency != frequency ||
                lease.requestedResolution != resolution) return false;
            // The SDK rejects a second attach on an attached pin. Reuse this
            // unchanged reservation only; callers must check the ensuing
            // ledcWrite. Do not reattach after an unknown external pin change
            // or treat this branch as a fresh hardware attachment result.
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
            return managedLedcWritable(id, pin, channel, commandScript);
#else
            return true;
#endif
        }
        if ((channel != 255 && lease.channel == channel) ||
            (!commandScript && !lease.commandScript && std::strcmp(lease.id, id.c_str()) == 0)) return false;
    }
    if (!available) return false;
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
    // A released servo is put into GPIO input mode. Other buses must not
    // be implicitly disconnected by Arduino while acquiring an LEDC pin.
    const auto busType = perimanGetPinBusType(pin);
    if ((busType != ESP32_BUS_TYPE_INIT && busType != ESP32_BUS_TYPE_GPIO) ||
        (!commandScript && !exclusiveLedcChannel(pin, channel))) return false;
    if (commandScript) {
        // ledcAttach may select any free channel. If a retained lease has
        // lost its bus, the SDK could reuse it before cleanup is confirmed.
        for (const auto& lease : _ledcResourceLeases)
            if (lease.pin != 255 && (perimanGetPinBusType(lease.pin) != ESP32_BUS_TYPE_LEDC ||
                perimanGetPinBusNum(lease.pin) != lease.channel)) return false;
    }
#endif
    // A slot is available before hardware is touched. Publish only SDK success;
    // no configuration entry or readback value is evidence of an attachment.
    if (!(commandScript ? ledcAttach(pin, frequency, resolution) : ledcAttachChannel(pin, frequency, resolution, channel))) return false;
    available->pin = pin;
    available->channel = channel;
    available->requestedFrequency = frequency;
    available->requestedResolution = resolution;
    available->commandScript = commandScript;
    std::memcpy(available->id, id.c_str(), id.length() + 1);
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
    // Keep even a failed post-attach verification in the ledger. Never drop
    // a possibly active SDK lease or detach an unconfirmed replacement.
    const int actual = perimanGetPinBusNum(pin);
    if (commandScript && actual >= 0 && actual < CHIP_MAX_PWM_CH)
        available->channel = static_cast<uint8_t>(actual);
    if (perimanGetPinBusType(pin) != ESP32_BUS_TYPE_LEDC || actual != available->channel ||
        perimanGetPinBusExtraType(pin) || !perimanSetPinBusExtraType(pin, kManagedLedcTag) ||
        !managedLedcWritable(id, pin, channel, commandScript)) {
        available->cleanupFailed = true;
        return false;
    }
#endif
    return true;
}

bool PeripheralManager::detachManagedLedc(const String& id, uint8_t pin, bool commandScript) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) return false;
    for (auto& lease : _ledcResourceLeases) {
        if (lease.pin == 255 || lease.pin != pin) continue;
        if (lease.commandScript != commandScript || id.length() != std::strlen(id.c_str()) ||
            std::strcmp(lease.id, id.c_str()) != 0)
            return false; // Never detach a different retained owner.
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
        // Detach affects this pin only. A shared channel blocks duty writes,
        // but must not prevent this exact owner from dropping its own pin.
        if (!ownsLedcPin(lease)) { lease.cleanupFailed = true; return false; }
#endif
        if (!ledcDetach(pin)) { lease.cleanupFailed = true; return false; }
        lease = FastBee::LedcResourceSnapshot::Lease{};
        return true;
    }
    return true; // No managed successful attachment to release (e.g. failed init).
}

bool PeripheralManager::writeScriptPwm(uint8_t pin, uint32_t duty) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || duty > 255 || !scriptPinReady(pin, 1) ||
        !attachManagedLedc("", pin, 5000, 8, 255, true)) return false;
    if (ledcWrite(pin, duty)) return true;
    detachManagedLedc("", pin, true);
    return false;
}

bool PeripheralManager::releaseScriptPwm(uint8_t pin) {
    // Called before raw GPIO/DAC can implicitly detach LEDC. A native owner or
    // failed cleanup blocks that switch; unknown SDK users are not inferred.
    return detachManagedLedc("", pin, true);
}

void PeripheralManager::snapshotLedcResources(FastBee::LedcResourceSnapshot& result) const {
    result = FastBee::LedcResourceSnapshot{};
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) { result.status = FastBee::ResourceObservation::Busy; return; }
    for (size_t i = 0; i < FastBee::LedcResourceSnapshot::CAPACITY; ++i) {
        if (_ledcResourceLeases[i].pin == 255) continue;
        auto& lease = result.leases[result.count++];
        lease = _ledcResourceLeases[i];
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
        if (lease.commandScript) lease.channel = 255; // Public field is the requested channel.
#endif
        lease.slot = static_cast<uint8_t>(i);
    }
}
