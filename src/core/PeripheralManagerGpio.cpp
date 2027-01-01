#include "core/PeripheralManager.h"
#include "core/AsyncExecTypes.h"
#include "core/ChipConfig.h"
#include "systems/LoggerSystem.h"
#include "core/CheckedAdc.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/MotionPwm.h"
#include <cstring>
#endif
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotMotion.h"
#endif
#if FASTBEE_ENABLE_NEOPIXEL
#include "peripherals/NeoPixelTransport.h"
#endif

bool PeripheralManager::managedPinConflict(const PeripheralConfig& config) const {
    const bool digital = isGpioDigitalInputType(config.type) ||
        config.type == PeripheralType::RADAR_SENSOR ||
        (config.type == PeripheralType::RF_MODULE && config.params.rf.mode == RF_MODE_TX) ||
        config.type == PeripheralType::ENCODER || config.type == PeripheralType::STEPPER_MOTOR ||
        (config.type == PeripheralType::GPIO_DIGITAL_OUTPUT && !config.params.gpio.passive);
    for (uint8_t i = 0; i < config.configuredPinCount(); ++i) {
        const uint8_t pin = config.configuredPinAt(i);
        if (pin == 255) continue;
#if FASTBEE_ENABLE_PID_CONTROL
        if (FastBee::Robot::MotionPwm::protectedPin(pin) &&
            (config.type != PeripheralType::GPIO_PWM_OUTPUT ||
             config.id.length() != std::strlen(config.id.c_str()) ||
             !FastBee::Robot::MotionPwm::protectedOutput(config.id.c_str()))) return true;
#endif
#if FASTBEE_ENABLE_CHASSIS
        if (FastBee::Robot::robotMotionPinClaimed(pin)) return true;
#endif
        if (!isAnalogInputType(config.type) && FastBee::adcPinUnavailable(pin)) return true;
        if (_managedPinIo.conflicts(config.id.c_str(), false, pin) ||
            (_managedPinIo.hasGpio(pin) && !digital) ||
            (_managedPinIo.hasDac(pin) && config.type != PeripheralType::DAC)) return true;
    }
    return false;
}
bool PeripheralManager::managedPinAvailableForAdc(uint8_t pin) const {
    RecursiveMutexGuard lock(_mutex, 0);
#if FASTBEE_ENABLE_PID_CONTROL
    if (FastBee::Robot::MotionPwm::protectedPin(pin)) return false;
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (FastBee::Robot::robotMotionPinClaimed(pin)) return false;
#endif
    if (!lock.isLocked() || !isValidPin(pin) || isReservedPin(pin) ||
        _managedPinIo.hasGpio(pin) || _managedPinIo.hasDac(pin) ||
        controlOutputPinIsClaimed(pin)) return false;
#if FASTBEE_ENABLE_NEOPIXEL
    if (fastbeeNeoPixelProjectPinRetained(pin)) return false;
#endif
    for (const auto& lease : _ledcResourceLeases) if (lease.pin != 255 && lease.pin == pin) return false;
    return true;
}
bool PeripheralManager::setupManagedDigital(const PeripheralConfig& config) {
    RecursiveMutexGuard lock(_mutex, 0);
    const uint8_t pin = config.getPrimaryPin();
    if (!lock.isLocked() || !isValidPin(pin) || isReservedPin(pin) || controlOutputPinIsClaimed(pin) ||
        checkPinConflict(pin, config.id) || FastBee::adcPinUnavailable(pin)) return false;
    FastBee::ManagedGpioMode mode = FastBee::ManagedGpioMode::Input;
    if (config.type == PeripheralType::GPIO_DIGITAL_OUTPUT) {
        if (config.params.gpio.passive || isInputOnlyPin(pin)) return false;
        mode = FastBee::ManagedGpioMode::Output;
    } else if (isGpioDigitalInputType(config.type)) {
        uint8_t input = config.params.gpio.inputMode;
        if (input == static_cast<uint8_t>(DigitalInputMode::AUTO)) {
            input = config.type == PeripheralType::GPIO_DIGITAL_INPUT_PULLUP
                ? static_cast<uint8_t>(DigitalInputMode::PULL_UP)
                : config.type == PeripheralType::GPIO_DIGITAL_INPUT_PULLDOWN
                    ? static_cast<uint8_t>(DigitalInputMode::PULL_DOWN)
                    : static_cast<uint8_t>(DigitalInputMode::FLOATING);
        }
        if (input == static_cast<uint8_t>(DigitalInputMode::PULL_UP)) mode = FastBee::ManagedGpioMode::PullUp;
        else if (input == static_cast<uint8_t>(DigitalInputMode::PULL_DOWN)) mode = FastBee::ManagedGpioMode::PullDown;
        else if (input != static_cast<uint8_t>(DigitalInputMode::FLOATING)) return false;
    } else return false;
    const bool ok = _managedPinIo.configure(config.id.c_str(), false, pin, mode,
                                           config.params.gpio.initialState == GPIOState::STATE_HIGH);
    auto state = runtimeStates.find(config.id);
    if (state != runtimeStates.end()) {
        state->second.lastError = ok ? "" : "GPIO_SETUP_UNCONFIRMED";
        state->second.state.gpio.currentState = ok && mode == FastBee::ManagedGpioMode::Output
            ? config.params.gpio.initialState : GPIOState::STATE_UNDEFINED;
    }
    return ok;
}
bool PeripheralManager::releaseManagedDigital(const PeripheralConfig& config) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || controlOutputIsClaimed(config.id)) return false;
    const bool ok = _managedPinIo.release(config.id.c_str(), false, config.getPrimaryPin());
    auto state = runtimeStates.find(config.id);
    if (state != runtimeStates.end()) {
        state->second.lastError = ok ? "" : "GPIO_RELEASE_UNCONFIRMED";
        if (ok) state->second.state.gpio.interruptAttached = false;
    }
    return ok;
}
bool PeripheralManager::writeManagedDac(const String& id, uint8_t pin, uint8_t value) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || !isValidPin(pin) || isReservedPin(pin) || isInputOnlyPin(pin) ||
        controlOutputPinIsClaimed(pin) || checkPinConflict(pin, id) || FastBee::adcPinUnavailable(pin)) return false;
    const bool ok = _managedPinIo.writeDac(id.c_str(), false, pin, value);
    auto state = runtimeStates.find(id);
    if (state != runtimeStates.end()) state->second.lastError = ok ? "" : "DAC_WRITE_UNCONFIRMED";
    return ok;
}
bool PeripheralManager::releaseManagedDac(const String& id, uint8_t pin) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || controlOutputPinIsClaimed(pin)) return false;
    const bool ok = _managedPinIo.releaseDac(id.c_str(), false, pin);
    auto state = runtimeStates.find(id);
    if (state != runtimeStates.end()) state->second.lastError = ok ? "" : "DAC_RELEASE_UNCONFIRMED";
    return ok;
}
bool PeripheralManager::prepareScriptPin(uint8_t pin, uint8_t kind) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || kind > 2 || !isValidPin(pin) || isReservedPin(pin) || isInputOnlyPin(pin) ||
        controlOutputPinIsClaimed(pin) || checkPinConflict(pin) || _managedPinIo.conflicts("", true, pin) ||
        FastBee::adcPinUnavailable(pin)) return false;
#if !CHIP_HAS_DAC
    if (kind == 2) return false;
#else
    if (kind == 2 && pin != 25 && pin != 26) return false;
#endif
    // No implicit SDK detach: a failure retains its old record and prevents
    // the next operation. The caller rechecks UART origin after this stage.
    if (kind != 1 && !releaseScriptPwm(pin)) return false;
    if (kind != 0 && !_managedPinIo.release("", true, pin)) return false;
    if (kind != 2 && !_managedPinIo.releaseDac("", true, pin)) return false;
    return true;
}
bool PeripheralManager::writeScriptGpio(uint8_t pin, bool high) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || !scriptPinReady(pin, 0)) return false;
    return _managedPinIo.configure("", true, pin, FastBee::ManagedGpioMode::Output, high);
}
bool PeripheralManager::writeScriptDac(uint8_t pin, uint8_t value) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked() || !scriptPinReady(pin, 2)) return false;
    return _managedPinIo.writeDac("", true, pin, value);
}
bool PeripheralManager::scriptPinReady(uint8_t pin, uint8_t kind) const {
    // No cleanup here: source provenance was rechecked after prepareScriptPin.
    // Direct callers must prepare a function switch explicitly too.
    if (kind > 2 || !isValidPin(pin) || isReservedPin(pin) || isInputOnlyPin(pin) ||
        controlOutputPinIsClaimed(pin) || checkPinConflict(pin) || _managedPinIo.conflicts("", true, pin) ||
        FastBee::adcPinUnavailable(pin)) return false;
    if ((kind != 0 && _managedPinIo.hasGpio(pin)) || (kind != 2 && _managedPinIo.hasDac(pin))) return false;
    for (const auto& lease : _ledcResourceLeases)
        if (lease.pin == pin && (kind != 1 || !lease.commandScript || lease.cleanupFailed)) return false;
    return true;
}
void PeripheralManager::snapshotGpioResources(FastBee::GpioResourceSnapshot& result) const {
    result = FastBee::GpioResourceSnapshot{};
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) { result.status = FastBee::ResourceObservation::Busy; return; }
    _managedPinIo.snapshot(result);
}
void PeripheralManager::snapshotDacResources(FastBee::DacResourceSnapshot& result) const {
    result = FastBee::DacResourceSnapshot{};
    result.supported = CHIP_HAS_DAC != 0;
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) { result.status = FastBee::ResourceObservation::Busy; return; }
    _managedPinIo.snapshot(result);
}

bool PeripheralManager::setupGPIOPin(const PeripheralConfig& config) {
    uint8_t pin = config.getPrimaryPin();
    if (pin == 255) return false;
    // 双保险：底层 pinMode 前再核验一次引脚，避免无效 pin 触发底层 abort
    if (!isValidPin(pin)) {
        LOG_ERRORF("Peripheral Manager: setupGPIOPin '%s' reject invalid pin %u on %s",
                   config.id.c_str(), (unsigned)pin, CHIP_NAME);
        return false;
    }

    switch (config.type) {
        case PeripheralType::GPIO_TOUCH:
            return false;

        case PeripheralType::GPIO_DIGITAL_INPUT:
        case PeripheralType::GPIO_DIGITAL_INPUT_PULLUP:
        case PeripheralType::GPIO_DIGITAL_INPUT_PULLDOWN:
        case PeripheralType::GPIO_INTERRUPT_RISING:
        case PeripheralType::GPIO_INTERRUPT_FALLING:
        case PeripheralType::GPIO_INTERRUPT_CHANGE: {
            return setupManagedDigital(config);
        }

        case PeripheralType::GPIO_DIGITAL_OUTPUT:
            if (config.params.gpio.passive) {
                // 无源蜂鸣器：使用 PWM 驱动（默认 2700Hz / 8bit）
                uint32_t freq = config.params.gpio.pwmFrequency >= 100
                                    ? config.params.gpio.pwmFrequency : 2700;
                uint8_t res = config.params.gpio.pwmResolution > 0
                                    ? config.params.gpio.pwmResolution : 8;
                uint8_t channel = config.params.gpio.pwmChannel;
                if (!attachManagedLedc(config.id, pin, freq, res, channel)) {
                    LOG_ERRORF("Peripheral Manager: Passive buzzer LEDC attach failed pin=%u channel=%u",
                               (unsigned)pin, (unsigned)channel);
                    return false;
                }
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
                if (!managedLedcWritable(config.id, pin, channel)) return false;
#endif
                if (!ledcWrite(pin, 0)) {
                    detachManagedLedc(config.id, pin);
                    return false;
                }  // 初始静音
                auto state = runtimeStates.find(config.id);
                if (state != runtimeStates.end()) state->second.state.gpio.currentState = GPIOState::STATE_LOW;
                LOG_INFOF("Peripheral Manager: Passive buzzer '%s' pin=%d freq=%lu res=%d",
                          config.id.c_str(), pin, (unsigned long)freq, res);
                return true;
            }
            return setupManagedDigital(config);

        case PeripheralType::GPIO_ANALOG_INPUT:
            // ESP32模拟输入不需要特殊设置，但仍应用统一 ADC 参数，避免
            // GPIO_ANALOG_INPUT 与 ADC 两条配置路径行为不一致。
#if defined(SOC_ADC_MAX_BITWIDTH) && SOC_ADC_MAX_BITWIDTH >= 9
            analogReadResolution((config.params.adc.resolution >= 9 && config.params.adc.resolution <= 12)
                                     ? config.params.adc.resolution : 12);
#endif
            break;

        case PeripheralType::GPIO_PWM_OUTPUT:
        case PeripheralType::GPIO_ANALOG_OUTPUT:
        case PeripheralType::PWM_SERVO:
            return setupPWMPin(config);

        default:
            break;
    }

    return true;
}

bool PeripheralManager::setupPWMPin(const PeripheralConfig& config) {
    if (config.type == PeripheralType::PWM_SERVO) {
        return setupServoPin(config);
    }

    uint8_t pin = config.getPrimaryPin();
    if (pin == 255) return false;
    if (!isValidPin(pin)) {
        LOG_ERRORF("Peripheral Manager: setupPWMPin '%s' reject invalid pin %u on %s",
                   config.id.c_str(), (unsigned)pin, CHIP_NAME);
        return false;
    }

    uint8_t channel = config.params.gpio.pwmChannel;
    if (channel >= CHIP_MAX_PWM_CH) {
        LOG_ERRORF("Peripheral Manager: Invalid PWM channel %d (max: %d)", channel, CHIP_MAX_PWM_CH - 1);
        return false;
    }

#if FASTBEE_ENABLE_PID_CONTROL
    const bool pid = FastBee::Robot::MotionPwm::protectedOutput(config.id.c_str());
    if (pid) {
        // attachManagedLedc normally permits reuse. A PID session must
        // never adopt a pre-existing attachment, even for the same ID.
        if (!FastBee::Robot::MotionPwm::initializing(config.id.c_str())) return false;
        for (const auto& lease : _ledcResourceLeases)
            if (lease.pin == pin) return false;
    }
#endif
    if (!attachManagedLedc(config.id, pin, config.params.gpio.pwmFrequency,
                           config.params.gpio.pwmResolution, channel)) {
#if FASTBEE_ENABLE_PID_CONTROL
        // SDK attach may have succeeded before an ownership check failed.
        // A new retained lease must quarantine the session, not be orphaned.
        if (pid) {
            for (const auto& lease : _ledcResourceLeases) {
                if (lease.pin != pin) continue;
                (void)FastBee::Robot::MotionPwm::attached(config.id.c_str());
                break;
            }
        }
#endif
        LOG_ERRORF("Peripheral Manager: LEDC attach failed pin=%u channel=%u",
                   (unsigned)pin, (unsigned)channel);
        return false;
    }

#if FASTBEE_ENABLE_PID_CONTROL
    if (pid && (!FastBee::Robot::MotionPwm::attached(config.id.c_str()) ||
                !managedLedcWritable(config.id, pin, channel) ||
                !FastBee::Robot::MotionPwm::initializing(config.id.c_str()))) return false;
#endif
    // 设置初始值
    const uint32_t initialDuty = config.params.gpio.initialState == GPIOState::STATE_HIGH
        ? (1UL << config.params.gpio.pwmResolution) - 1 : 0;
    if (!ledcWrite(pin, initialDuty)) {
#if FASTBEE_ENABLE_PID_CONTROL
        if (pid) return false; // The owner trips first and checks the detach result.
#endif
        detachManagedLedc(config.id, pin);
        return false;
    }
    auto state = runtimeStates.find(config.id);
    if (state != runtimeStates.end()) state->second.state.gpio.currentState = initialDuty
        ? GPIOState::STATE_HIGH : GPIOState::STATE_LOW;

    return true;
}

bool PeripheralManager::attachServoSignal(const PeripheralConfig& config) {
    if (config.type != PeripheralType::PWM_SERVO || !isServoConfigValid(config)) return false;
    const uint8_t pin = config.getPrimaryPin();
    if (pin == 255 || !isValidPin(pin) || isReservedPin(pin) || isInputOnlyPin(pin)) {
        return false;
    }

    auto stateIt = runtimeStates.find(config.id);
    if (stateIt != runtimeStates.end() && stateIt->second.state.servo.signalAttached) {
        return true;
    }
    if (!attachManagedLedc(config.id, pin, config.params.servo.frequency,
                           config.params.servo.pwmResolution,
                           config.params.servo.pwmChannel)) {
        LOG_ERRORF("Peripheral Manager: Servo LEDC attach failed id='%s' pin=%u channel=%u",
                   config.id.c_str(), static_cast<unsigned>(pin),
                   static_cast<unsigned>(config.params.servo.pwmChannel));
        return false;
    }
    if (stateIt != runtimeStates.end()) {
        stateIt->second.state.servo.signalAttached = true;
    }
    return true;
}

bool PeripheralManager::setupServoPin(const PeripheralConfig& config) {
    if (!attachServoSignal(config)) return false;
    const uint16_t pulseUs = servoAngleToPulseUs(
        config.params.servo.initialAngle,
        config.params.servo.minAngle, config.params.servo.maxAngle,
        config.params.servo.minPulse, config.params.servo.maxPulse,
        config.params.servo.inverted);
    const uint32_t duty = servoPulseUsToDuty(
        pulseUs, config.params.servo.frequency, config.params.servo.pwmResolution,
        config.params.servo.minPulse, config.params.servo.maxPulse);
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
    if (!managedLedcWritable(config.id, config.getPrimaryPin(), config.params.servo.pwmChannel)) return false;
#endif
    if (!ledcWrite(config.getPrimaryPin(), duty)) {
        auto previous = runtimeStates.find(config.id);
        if (previous != runtimeStates.end()) {
            previous->second.state.servo.currentPulseUs = 0;
            previous->second.state.servo.currentAngle = -1;
        }
        if (detachManagedLedc(config.id, config.getPrimaryPin())) {
            auto failedState = runtimeStates.find(config.id);
            if (failedState != runtimeStates.end()) failedState->second.state.servo.signalAttached = false;
        }
        return false;
    }

    auto stateIt = runtimeStates.find(config.id);
    if (stateIt != runtimeStates.end()) {
        stateIt->second.state.servo.currentAngle = config.params.servo.initialAngle;
        stateIt->second.state.servo.currentPulseUs = pulseUs;
        stateIt->second.state.servo.signalAttached = true;
    }
    if (config.params.servo.releaseAfterMove && !scheduleServoRelease(config.id)) {
#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
        // Invalidate the callback first. A timer retirement failure must not
        // prevent an immediate attempt to drop the owned startup signal.
        (void)cancelServoRelease(config.id);
        (void)releaseServoSignal(config.id, config.getPrimaryPin());
#endif
        return false;
    }
    LOG_INFOF("Peripheral Manager: Servo '%s' initialized pin=%u angle=%d pulse=%uus",
              config.id.c_str(), static_cast<unsigned>(config.getPrimaryPin()),
              static_cast<int>(config.params.servo.initialAngle),
              static_cast<unsigned>(pulseUs));
    return true;
}
