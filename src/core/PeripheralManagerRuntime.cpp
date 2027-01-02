#include "core/PeripheralManager.h"
#include "core/AsyncExecTypes.h"
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "core/SensorDriverCache.h"
#include "PeripheralManagerConfigHelpers.h"
#include "screen/ScreenRuntime.h"
#if FASTBEE_ENABLE_SCREEN_PANEL
#include "core/ScreenPanelManager.h"
#endif
#include "systems/LoggerSystem.h"
#include <cstring>

using FastBee::PeripheralManagerConfigDetail::initializeAdcDefaults;
using FastBee::PeripheralManagerConfigDetail::isAdcInputType;

PeripheralConfig* PeripheralManager::getPeripheral(const String& id) {
    // 注意：返回的裸指针仅在调用方持有 _mutex 期间保证有效（递归锁），
    // 外部调用应优先使用返回拷贝的 getAllPeripherals/getPeripheralsByType
    RecursiveMutexGuard lock(_mutex);
    auto it = peripherals.find(id);
    if (it != peripherals.end()) {
        return &(it->second);
    }
    return nullptr;
}

const PeripheralConfig* PeripheralManager::getPeripheral(const String& id) const {
    RecursiveMutexGuard lock(_mutex);
    auto it = peripherals.find(id);
    if (it != peripherals.end()) {
        return &(it->second);
    }
    return nullptr;
}

// C 字符串零分配查找：std::less<String> 非透明比较器导致 find(const char*)
// 会隐式构造 String（堆分配），热路径改为线性扫描 strcmp 规避
PeripheralConfig* PeripheralManager::getPeripheralCStrLocked(const char* id) {
    if (!id || id[0] == '\0') return nullptr;
    for (auto& pair : peripherals) {
        if (strcmp(pair.first.c_str(), id) == 0) {
            return &pair.second;
        }
    }
    return nullptr;
}

PeripheralRuntimeState* PeripheralManager::getRuntimeStateCStrLocked(const char* id) {
    if (!id || id[0] == '\0') return nullptr;
    for (auto& pair : runtimeStates) {
        if (strcmp(pair.first.c_str(), id) == 0) {
            return &pair.second;
        }
    }
    return nullptr;
}

std::vector<PeripheralConfig> PeripheralManager::getPeripheralsByType(PeripheralType type) const {
    RecursiveMutexGuard lock(_mutex);
    std::vector<PeripheralConfig> result;
    for (const auto& pair : peripherals) {
        if (pair.second.type == type) {
            result.push_back(pair.second);
        }
    }
    return result;
}

std::vector<PeripheralConfig> PeripheralManager::getPeripheralsByCategory(PeripheralCategory category) const {
    RecursiveMutexGuard lock(_mutex);
    std::vector<PeripheralConfig> result;
    for (const auto& pair : peripherals) {
        if (getPeripheralCategory(pair.second.type) == category) {
            result.push_back(pair.second);
        }
    }
    return result;
}

std::vector<PeripheralConfig> PeripheralManager::getAllPeripherals() const {
    RecursiveMutexGuard lock(_mutex);
    std::vector<PeripheralConfig> result;
    for (const auto& pair : peripherals) {
        result.push_back(pair.second);
    }
    return result;
}

uint64_t PeripheralManager::getConfigurationReviewVersion() const {
    RecursiveMutexGuard lock(_mutex, pdMS_TO_TICKS(50));
    return lock.isLocked() ? _configurationReviewVersion : 0;
}

bool PeripheralManager::releaseSensorCache(const String& id) {
    {
        RecursiveMutexGuard lock(_mutex, pdMS_TO_TICKS(50));
        if (!lock.isLocked()) return false;
        const auto it = peripherals.find(id);
        if (it == peripherals.end() || it->second.type != PeripheralType::SENSOR_GENERIC) return false;
        invalidateSensorConfigurationLocked();
    }
    FastBee::SensorDriverCache::instance().release(id);
    return true;
}

void PeripheralManager::forEachPeripheral(std::function<void(const PeripheralConfig&)> callback) const {
    RecursiveMutexGuard lock(_mutex);
    for (const auto& pair : peripherals) {
        callback(pair.second);
    }
}

bool PeripheralManager::hasPeripheral(const String& id) const {
    RecursiveMutexGuard lock(_mutex);
    return peripherals.find(id) != peripherals.end();
}

bool PeripheralManager::isPeripheralEnabled(const String& id) const {
    RecursiveMutexGuard lock(_mutex);
    auto config = getPeripheral(id);
    return config ? config->enabled : false;
}

#if FASTBEE_ENABLE_IMU_ICM42670P
bool PeripheralManager::isRisingInterruptReadyByCStr(const char* id) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) return false;
    const auto* pin = getPeripheralCStrLocked(id);
    if (!pin || !pin->enabled || pin->type != PeripheralType::GPIO_INTERRUPT_RISING ||
        pin->isExpanderChannel() || pin->params.gpio.invertLogic) return false;
    const auto* state = getRuntimeStateCStrLocked(id);
    return state && !state->memorySuspended && !state->memoryCleanupPending &&
           (state->status == PeripheralStatus::PERIPHERAL_INITIALIZED ||
            state->status == PeripheralStatus::PERIPHERAL_RUNNING) && state->state.gpio.interruptAttached;
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
bool PeripheralManager::isI2cSensorReady(const String& id) {
    RecursiveMutexGuard lock(_mutex, 0);
    if (!lock.isLocked()) return false;
    const auto ready = [](const PeripheralRuntimeState* state) {
        return state && !state->memorySuspended && !state->memoryCleanupPending &&
               (state->status == PeripheralStatus::PERIPHERAL_INITIALIZED ||
                state->status == PeripheralStatus::PERIPHERAL_RUNNING);
    };
    const auto* sensor = getPeripheral(id);
    if (!sensor || !sensor->enabled || sensor->type != PeripheralType::SENSOR_GENERIC ||
        !ready(getRuntimeState(id))) return false;
    const auto& parent = sensor->params.sensor.busPeripheralId;
    if (!parent[0]) return true;  // Pins were validated on admission.
    if (!std::memchr(parent, 0, sizeof(parent))) return false;
    const auto* bus = getPeripheralCStrLocked(parent);
    return bus && bus->enabled && bus->type == PeripheralType::I2C && bus->params.i2c.isMaster &&
           !bus->params.i2c.address && !sensor->pinCount && ready(getRuntimeState(bus->id));
}
#endif

PeripheralStatus PeripheralManager::getPeripheralStatus(const String& id) const {
    RecursiveMutexGuard lock(_mutex);
    auto it = runtimeStates.find(id);
    if (it != runtimeStates.end()) {
        return it->second.status;
    }
    return PeripheralStatus::PERIPHERAL_DISABLED;
}

PeripheralRuntimeState* PeripheralManager::getRuntimeState(const String& id) {
    RecursiveMutexGuard lock(_mutex);
    auto it = runtimeStates.find(id);
    if (it != runtimeStates.end()) {
        return &(it->second);
    }
    return nullptr;
}

// 外设类型 → 网络依赖功能 key 映射（仅列出 setupHardware 中早期 eager 初始化、
// 且被 requiresNetwork 门控的类型）。返回 nullptr 表示该类型不受网络延迟门控。
// 说明：注册 I2C 传感器与 RFID 为惰性初始化（轮询/使用时才 begin），
//       天然落在网络就绪之后，无需在此重试；此处仅覆盖启动期被跳过的 eager 类型。
static const char* deferredFeatureKeyForType(PeripheralType type) {
    switch (type) {
        case PeripheralType::IR_RECEIVER: return "irRemote";
        case PeripheralType::RFID_MFRC522: return "rfid";
        default: return nullptr;
    }
}

int PeripheralManager::retryDeferredPeripherals() {
    int retried = 0, ok = 0;
    for (auto& pair : peripherals) {
        if (!pair.second.enabled) continue;
        auto* rtState = getRuntimeState(pair.first);
        if (!rtState || rtState->status != PeripheralStatus::PERIPHERAL_ERROR) continue;
        const char* featureKey = deferredFeatureKeyForType(pair.second.type);
        if (!featureKey) continue;  // 非网络延迟门控类型，不重试（避免误触真实硬件故障）
        // 网络就绪后门控解除才重试（此时 shouldEnable 应返回 true）
        if (!FastBee::RuntimeFeatureManager::instance().shouldEnable(featureKey)) continue;
        rtState->status = PeripheralStatus::PERIPHERAL_ENABLED;
        if (initHardware(pair.first)) ok++;
        retried++;
    }
    if (retried > 0) {
        LOG_INFOF("Peripheral Manager: Deferred init retry after network: %d/%d succeeded",
                  ok, retried);
    }
    return ok;
}

namespace {
// Optional drivers are the first recovery targets because they may retain
// display/RMT buffers or bus-driver state. GPIO, ADC and UART remain available
// so the device can still be diagnosed and controlled while memory recovers.
bool isMemoryOptionalPeripheralType(PeripheralType type) {
    switch (type) {
        case PeripheralType::LCD:
        case PeripheralType::LCD1602:
        case PeripheralType::SCREEN_DISPLAY:
        case PeripheralType::NEO_PIXEL:
        case PeripheralType::SEVEN_SEGMENT_TM1637:
        case PeripheralType::IR_RECEIVER:
        case PeripheralType::DS1302_RTC:
        case PeripheralType::STEPPER_MOTOR:
        case PeripheralType::CAMERA:
        case PeripheralType::SDIO:
        case PeripheralType::PCA9685_PWM:
            return true;
        default:
            return false;
    }
}
}  // namespace

size_t PeripheralManager::suspendOptionalForMemory() {
    RecursiveMutexGuard lock(_mutex);
    if (!_mutex || !_memoryRestoringDisplayId.isEmpty()) return 0;

    size_t suspended = 0;
    for (auto& pair : peripherals) {
        PeripheralConfig& config = pair.second;
        auto stateIt = runtimeStates.find(pair.first);
        if (!config.enabled || !isMemoryOptionalPeripheralType(config.type) ||
            stateIt == runtimeStates.end() || stateIt->second.memorySuspended) {
            continue;
        }

        // Stop admission even if cleanup fails, but preserve explicit evidence
        // that the old owner must be retired before update or recovery.
        const bool stopped = teardownHardware(config);
        config.enabled = false;  // runtime-only; saveConfiguration is not called
        stateIt->second.status = stopped ? PeripheralStatus::PERIPHERAL_DISABLED : PeripheralStatus::PERIPHERAL_ERROR;
        stateIt->second.memorySuspended = true;
        stateIt->second.memoryCleanupPending = !stopped;
        if (stopped) stateIt->second.lastError = "memory_pressure_suspended";
        else if (stateIt->second.lastError.isEmpty()) stateIt->second.lastError = "memory_pressure_cleanup_pending";
        suspended++;
    }

    _memorySuspendedCount += suspended;
    if (suspended > 0) {
        LOG_WARNINGF("Peripheral Manager: suspended %u optional peripherals for memory pressure",
                     (unsigned)suspended);
    }
    return suspended;
}

size_t PeripheralManager::restoreOptionalAfterMemory() {
    size_t restored = 0;
    String displayToStart;
    {
        RecursiveMutexGuard lock(_mutex);
        if (!_mutex || !_memoryRestoringDisplayId.isEmpty()) return 0;
        for (auto& pair : peripherals) {
            PeripheralConfig& config = pair.second;
            auto stateIt = runtimeStates.find(pair.first);
            if (stateIt == runtimeStates.end() || !stateIt->second.memorySuspended) {
                continue;
            }
            if (stateIt->second.memoryCleanupPending && !deinitHardware(pair.first)) continue;

#if defined(ESP_PLATFORM)
            // Leave enough contiguous DRAM for Web/MQTT while restoring one
            // optional driver at a time. A later health sample can retry.
            if (FastBee::MemoryBudget::dram8Free() <
                    FastBee::MemoryBudget::PERIPH_EXEC_MIN_DRAM + 4096U ||
                FastBee::MemoryBudget::dram8Largest() <
                    FastBee::MemoryBudget::PERIPH_EXEC_MIN_LARGEST) {
                break;
            }
#endif

            invalidateSensorConfigurationLocked();
            config.enabled = true;
            stateIt->second.status = PeripheralStatus::PERIPHERAL_ENABLED;
            if (initHardware(pair.first)) {
                if (config.type == PeripheralType::SCREEN_DISPLAY) {
                    // configure() alone does not create the UI task or activate
                    // display/touch backends. Keep recovery pending until start.
                    displayToStart = pair.first;
                    _memoryRestoringDisplayId = pair.first;
                    stateIt->second.lastError = "memory_pressure_restore_pending";
                } else {
                    stateIt->second.memorySuspended = false;
                    stateIt->second.lastError = "";
                    restored++;
                }
            } else {
                // Keep the runtime suspension if the driver still cannot be
                // initialized (for example a user-disabled compile-time feature).
                config.enabled = false;
                stateIt->second.status = PeripheralStatus::PERIPHERAL_DISABLED;
                stateIt->second.lastError = "memory_pressure_restore_pending";
            }
        }
    }

    if (!displayToStart.isEmpty()) {
        // The new screen task obtains PeripheralManager's mutex while loading
        // its first snapshot. Never wait for that task with _mutex held.
        String screenError;
        const bool started = FastBee::Screen::ScreenRuntime::instance().start(screenError);
        if (!started) FastBee::Screen::ScreenRuntime::instance().stop();
#if FASTBEE_ENABLE_SCREEN_PANEL
        ScreenPanelManager::instance().reportApplication(started, false, screenError);
#endif
        RecursiveMutexGuard lock(_mutex);
        auto config = peripherals.find(displayToStart);
        auto state = runtimeStates.find(displayToStart);
        if (_memoryRestoringDisplayId == displayToStart &&
            config != peripherals.end() && state != runtimeStates.end() &&
            config->second.type == PeripheralType::SCREEN_DISPLAY &&
            state->second.memorySuspended) {
            if (started) {
                state->second.memorySuspended = false;
                state->second.status = PeripheralStatus::PERIPHERAL_INITIALIZED;
                state->second.lastError = "";
                restored++;
            } else {
                config->second.enabled = false;
                state->second.status = PeripheralStatus::PERIPHERAL_DISABLED;
                state->second.lastError = "memory_pressure_restore_pending: " + screenError;
            }
        }
        _memoryRestoringDisplayId = "";
    }

    RecursiveMutexGuard lock(_mutex);
    _memorySuspendedCount = 0;
    for (const auto& pair : runtimeStates) {
        if (pair.second.memorySuspended) _memorySuspendedCount++;
    }
    if (restored > 0) {
        LOG_INFOF("Peripheral Manager: restored %u optional peripherals after memory recovery",
                  (unsigned)restored);
    }
    return restored;
}

bool PeripheralManager::configurePin(uint8_t pin, PeripheralType type) {
    if (!isValidPin(pin)) return false;

    // 生成唯一ID
    String id = generateUniqueId(type);

    PeripheralConfig config;
    config.id = id;
    config.name = "Pin" + String(pin);
    config.type = type;
    config.enabled = true;
    config.pinCount = 1;
    config.pins[0] = pin;

    // 根据类型设置默认参数
    if (type == PeripheralType::GPIO_PWM_OUTPUT) {
        config.params.gpio.pwmChannel = pin % 16;  // 使用引脚号模16作为通道
        config.params.gpio.pwmFrequency = 1000;
        config.params.gpio.pwmResolution = 8;
    } else if (isAdcInputType(type)) {
        initializeAdcDefaults(config);
    }

    return addPeripheral(config);
}

bool PeripheralManager::configurePin(const PeripheralConfig& config) {
    return addPeripheral(config);
}
