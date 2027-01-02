#include "screen/ScreenRuntime.h"

#include "core/FeatureBudget.h"
#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_APP
#include "camera/boards/JcStill.h"
#endif
#if FASTBEE_ENABLE_AUDIO
#include "core/AudioService.h"
#include "LocalAudioButton.h"
#endif
#include "core/RuntimeFeatureManager.h"
#include "core/ScreenPanelManager.h"
#include "core/MotorControlService.h"
#include "screen/ScreenDevice.h"
#include "screen/ScreenGeometry.h"
#include "screen/ScreenInteraction.h"
#include "screen/RgbRecovery.h"
#include "screen/StripeChangeCache.h"
#include "screen/WeatherStatusText.h"
#include "StripeRenderer.h"
#include "systems/LoggerSystem.h"

#ifndef FASTBEE_SCREEN_WORKER_ISOLATION
#define FASTBEE_SCREEN_WORKER_ISOLATION 0
#endif
#ifndef FASTBEE_SCREEN_PERF_TELEMETRY
#define FASTBEE_SCREEN_PERF_TELEMETRY 0
#endif

#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
#include "screen/ScreenWorkerIsolation.h"
#endif

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#define SCREEN_HAS_ROBOT_HOLD 1
#include "robot/RobotMotionLocal.h"
#include <esp_timer.h>
#else
#define SCREEN_HAS_ROBOT_HOLD 0
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
#include <WiFi.h>
#include <esp_timer.h>
#include "core/FastBeeFramework.h"
#include "core/SensorConfigEpoch.h"
#if FASTBEE_ENABLE_REMOTE_RESOURCES
#include "protocols/RemoteResourceManager.h"
#endif
#include "protocols/ProtocolManager.h"
#if FASTBEE_ENABLE_MQTT
#include "protocols/MQTTClient.h"
#endif
#endif
#include <U8g2lib.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <new>
#include <time.h>

namespace FastBee {
namespace Screen {

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)

namespace {

constexpr uint32_t SNAPSHOT_INTERVAL_MS = 500;
constexpr uint32_t MOTOR_PENDING_SNAPSHOT_INTERVAL_MS = 100;
constexpr uint32_t START_TIMEOUT_MS = 5000;
constexpr uint32_t STOP_TIMEOUT_MS = 2000;
constexpr uint32_t TOUCH_POLL_MS = 20;
constexpr uint32_t TAP_MAX_MS = 900;
constexpr uint32_t REPEAT_START_MS = 600;
constexpr uint32_t REPEAT_INTERVAL_MS = 150;
constexpr uint32_t REPEAT_FAST_AFTER_MS = 2000;
constexpr int REPEAT_FAST_MULTIPLIER = 10;
constexpr uint16_t TAP_MOVE_PX = 14;
constexpr uint16_t MIN_SWIPE_PX = 40;
constexpr uint32_t BUZZER_PULSE_MS = 80;
constexpr uint32_t BUZZER_OFF_RETRY_MS = 100;
#if FASTBEE_ENABLE_VOICE_CHAT
// Include the persistent renderer answer and its temporary snapshot.
constexpr uint32_t TASK_STACK_BYTES = 10240;
#else
constexpr uint32_t TASK_STACK_BYTES = 8192;
#endif
constexpr UBaseType_t TASK_PRIORITY = 2;
constexpr size_t SCREEN_INTERNAL_RESERVE_PSRAM = 20U * 1024U;
constexpr size_t SCREEN_INTERNAL_RESERVE_NO_PSRAM = 16U * 1024U;

struct VisibleCards {
    size_t first;
    size_t end;
};

VisibleCards visibleCards(const ScreenPanelSnapshot& snapshot) {
    if (snapshot.activePageIndex >= snapshot.pageCount ||
        snapshot.activePageIndex >= snapshot.pages.size() || !snapshot.pages.data() ||
        !snapshot.cards.data()) return {0, 0};
    const auto& page = snapshot.pages[snapshot.activePageIndex];
    const size_t count = std::min<size_t>(snapshot.cardCount, snapshot.cards.size());
    if (page.firstCard >= count) return {0, 0};
    return {page.firstCard, std::min<size_t>(count, page.firstCard + page.cardCount)};
}

uint32_t snapshotIntervalMs(const ScreenPanelSnapshot& snapshot) {
    const auto visible = visibleCards(snapshot);
    for (size_t index = visible.first; index < visible.end; ++index) {
        const auto& card = snapshot.cards[index];
        if (card.pending && card.visualType == ScreenVisualType::MOTOR_CONTROL)
            return MOTOR_PENDING_SNAPSHOT_INTERVAL_MS;
    }
    return SNAPSHOT_INTERVAL_MS;
}

enum class ScreenRefresh { None, Cached, Capture };

#if FASTBEE_SCREEN_WORKER_ISOLATION != 1
ScreenRefresh nextRefresh(const ScreenPanelSnapshot& snapshot, uint32_t elapsed,
                          bool held, bool requested, bool forced, bool snapshotFailed,
                          bool displayReady, bool animationDue, bool editing = false) {
    if (held) return forced && displayReady ? ScreenRefresh::Cached : ScreenRefresh::None;
    // A drag redraw only moves geometry. Keep sampling on the original
    // schedule and give a concurrent layout change priority over the draft.
    if (requested || (forced && !editing && !snapshotFailed && displayReady) ||
        elapsed >= snapshotIntervalMs(snapshot)) return ScreenRefresh::Capture;
    if ((animationDue || (editing && forced)) && !snapshotFailed && displayReady) return ScreenRefresh::Cached;
    return ScreenRefresh::None;
}
#endif

struct RuntimeState {
    SemaphoreHandle_t mutex = nullptr;
    std::atomic<SemaphoreHandle_t> observationMutex{nullptr};
    SemaphoreHandle_t started = nullptr;
    TaskHandle_t task = nullptr;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> refreshRequested{false};
#if FASTBEE_JC_V3_APP
    std::atomic<bool> holdBootPage{false};
#endif
    bool running = false;
    bool sleeping = false;
    bool startSucceeded = false;
    ScreenSystemAction pendingSystemAction = ScreenSystemAction::NONE;
    uint8_t pendingSystemValue = 0;
    ScreenSystemActionCapabilities systemActionCapabilities{};
    DisplayCapabilities displayCapabilities{};
    size_t allocated = 0;
    String lastError;
    std::atomic<bool> backlightChanging{true};
    BacklightResourceSnapshot backlightResources;
};

std::atomic<RuntimeState*> runtimeObserverState{nullptr};

RuntimeState& runtimeState() {
    static RuntimeState value;
    runtimeObserverState.store(&value, std::memory_order_release);
    return value;
}

bool ensureRuntimeSynchronization(RuntimeState& state) {
    // First-start callers must not publish different lifetime mutexes. Failed
    // allocations may be retried by a later business start, never by a query.
    static std::atomic_flag initializing = ATOMIC_FLAG_INIT;
    if (initializing.test_and_set(std::memory_order_acquire)) return false;
    if (!state.mutex) state.mutex = xSemaphoreCreateMutex();
    if (!state.started) state.started = xSemaphoreCreateBinary();
    const bool ready = state.mutex && state.started;
    if (ready) state.observationMutex.store(state.mutex, std::memory_order_release);
    initializing.clear(std::memory_order_release);
    return ready;
}

class StateLock {
public:
    explicit StateLock(TickType_t timeout = pdMS_TO_TICKS(100))
        : _state(runtimeState()),
          _locked(_state.mutex &&
                  xSemaphoreTake(_state.mutex, timeout) == pdTRUE) {}
    ~StateLock() {
        if (_locked) xSemaphoreGive(_state.mutex);
    }
    bool locked() const { return _locked; }
private:
    RuntimeState& _state;
    bool _locked;
};

void publishBacklightResources() {
    BacklightResourceSnapshot snapshot;
    ScreenDevice::instance().snapshotBacklightResource(snapshot); // Screen task only.
    auto& state = runtimeState();
    StateLock lock;
    if (!lock.locked()) return; // Keep changing=true instead of publishing stale data.
    snapshot.sampledAt = millis();
    state.backlightResources = snapshot;
    state.backlightChanging.store(false, std::memory_order_release);
}

bool deactivateScreenDeviceResources(String* error) {
    runtimeState().backlightChanging.store(true, std::memory_order_release);
    const bool stopped = ScreenDevice::instance().deactivate(error);
    publishBacklightResources();
    return stopped;
}

size_t screenFramebufferBytes(const DisplayConfigParams* config) {
#if FASTBEE_JC_P4_DISPLAY
    if (config && config->matchesJcBoard()) return size_t(1024) * 600 * sizeof(uint16_t);
#endif
    return config && strcasecmp(config->backend, "rgb") == 0
        ? static_cast<size_t>(config->width) * config->height * sizeof(uint16_t) : 0;
}

bool screenMemoryAvailable(const DisplayConfigParams* config, String& error) {
    if (!config) {
        error = "SCREEN_DISPLAY_NOT_CONFIGURED";
        return false;
    }
    const bool landscape = (config->rotation & 1U) != 0;
    const size_t width = landscape ? config->height : config->width;
    const size_t height = landscape ? config->width : config->height;
    const size_t stripeLines = std::max<size_t>(1, std::min<size_t>(config->bufferLines, height));
    const size_t stripeBytes = width * stripeLines * sizeof(uint16_t);
    const size_t snapshotBytes = sizeof(ScreenPanelSnapshot) +
        ScreenPanelManager::instance().snapshotPayloadBytes();
    const size_t framebufferBytes = screenFramebufferBytes(config);
#if FASTBEE_JC_P4_DISPLAY
    if (!config->matchesJcBoard() ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < framebufferBytes) {
        error = "SCREEN_JC_PROFILE_OR_DMA_PSRAM_INVALID";
        return false;
    }
#endif
    const size_t largestPayload = std::max(std::max(snapshotBytes, stripeBytes),
        framebufferBytes ? framebufferBytes + 4096U : 0U);
    const size_t internalFree = heap_caps_get_free_size(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t internalLargest = heap_caps_get_largest_free_block(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const bool hasPsram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;

    if (hasPsram) {
        const size_t psramFree = heap_caps_get_free_size(
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        const size_t psramLargest = heap_caps_get_largest_free_block(
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (internalFree >= SCREEN_INTERNAL_RESERVE_PSRAM + TASK_STACK_BYTES &&
            internalLargest >= TASK_STACK_BYTES &&
            psramFree >= framebufferBytes + snapshotBytes + stripeBytes + SCREEN_PSRAM_RESERVE &&
            psramLargest >= largestPayload) {
            error = "";
            return true;
        }
    }

#if FASTBEE_USE_PSRAM
    if (!hasPsram) {
        error = "SCREEN_PANEL_PSRAM_REQUIRED";
        return false;
    }
#endif
    // Continuous RGB DMA requires a PSRAM framebuffer; do not admit it through
    // the SPI renderer's internal-memory fallback when PSRAM is absent/full.
    if (hasPsram || framebufferBytes) {
        error = hasPsram ? "SCREEN_PANEL_PSRAM_OR_DRAM_LOW" : "SCREEN_RGB_PSRAM_REQUIRED";
        return false;
    }
    const size_t requiredInternal = snapshotBytes + stripeBytes +
        TASK_STACK_BYTES + SCREEN_INTERNAL_RESERVE_NO_PSRAM;
    if (internalFree >= requiredInternal &&
        internalLargest >= std::max<size_t>(largestPayload, TASK_STACK_BYTES)) {
        error = "";
        return true;
    }
    error = hasPsram ? "SCREEN_PANEL_PSRAM_OR_DRAM_LOW" :
                       "SCREEN_PANEL_DRAM_LOW";
    return false;
}

uint32_t hashBytes(uint32_t hash, const void* data, size_t length) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619UL;
    }
    return hash;
}

uint32_t snapshotHash(const ScreenPanelSnapshot& snapshot,
                      const char* confirmationCardId) {
    uint32_t hash = 2166136261UL;
    hash = hashBytes(hash, &snapshot.revision, sizeof(snapshot.revision));
    hash = hashBytes(hash, &snapshot.activePageIndex,
                     sizeof(snapshot.activePageIndex));
    hash = hashBytes(hash, &snapshot.pageCount, sizeof(snapshot.pageCount));
    hash = hashBytes(hash, &snapshot.cardCount, sizeof(snapshot.cardCount));
    hash = hashBytes(hash, &snapshot.bottomNavCount, sizeof(snapshot.bottomNavCount));
    hash = hashBytes(hash, &snapshot.compactNavigation, sizeof(snapshot.compactNavigation));
    hash = hashBytes(hash, snapshot.bottomNavPageIds.data(),
                     sizeof(snapshot.bottomNavPageIds));
    hash = hashBytes(hash, snapshot.themeId, sizeof(snapshot.themeId));
    hash = hashBytes(hash, snapshot.backgroundPresetId,
                     sizeof(snapshot.backgroundPresetId));
    if (snapshot.pageCount > 0) {
        const uint8_t pageIndex = std::min<uint8_t>(
            snapshot.activePageIndex, snapshot.pageCount - 1U);
        const ScreenPanelPageSnapshot& page = snapshot.pages[pageIndex];
        hash = hashBytes(hash, &page, sizeof(page));
        for (uint8_t offset = 0; offset < page.cardCount; ++offset) {
            const size_t index = page.firstCard + offset;
            if (index >= snapshot.cardCount) break;
            const ScreenPanelCardSnapshot& card = snapshot.cards[index];
            // Receipt time alone is not visible. System sources update it on
            // every snapshot; hashing it needlessly redraws an unchanged page.
            const size_t timestampOffset = offsetof(ScreenPanelCardSnapshot, updatedMs);
            hash = hashBytes(hash, &card, timestampOffset);
            const size_t afterTimestamp = timestampOffset + sizeof(card.updatedMs);
            hash = hashBytes(hash, reinterpret_cast<const uint8_t*>(&card) + afterTimestamp,
                             offsetof(ScreenPanelCardSnapshot, history) - afterTimestamp);
            hash = hashBytes(hash, card.history.data(),
                             card.history.size() * sizeof(ScreenPanelHistoryPoint));
            hash = hashBytes(hash, card.series.data(),
                             card.series.size() * sizeof(ScreenPanelBarValue));
        }
    }
    if (confirmationCardId) {
        hash = hashBytes(hash, confirmationCardId,
                         strlen(confirmationCardId));
    }
    const time_t now = time(nullptr);
    const uint32_t minute = now > 0 ? static_cast<uint32_t>(now / 60) : 0;
    return hashBytes(hash, &minute, sizeof(minute));
}

void updateRuntimeState(bool running, bool sleeping, size_t allocated,
                        const String& error = "") {
    StateLock lock;
    if (!lock.locked()) return;
    RuntimeState& state = runtimeState();
    state.running = running;
    state.sleeping = sleeping;
    state.allocated = allocated;
    state.lastError = error;
}

ScreenSystemActionCapabilities readSystemActionCapabilities() {
    ScreenSystemActionCapabilities caps{};
    ScreenDevice& device = ScreenDevice::instance();
    IDisplayBackend* display = device.display();
    ITouchBackend* touch = device.touch();
    caps.displayReady = display && display->ready();
    caps.touchConfigured = device.config() &&
        strcasecmp(device.config()->touchBackend, "none") != 0;
    caps.touchReady = touch && touch->ready();
    strlcpy(caps.touchError, device.touchError().c_str(), sizeof(caps.touchError));
    if (caps.displayReady && caps.touchReady) {
        const DisplayCapabilities displayCaps = display->capabilities();
        caps.brightness = displayCaps.brightness;
        caps.brightnessContinuous = screenBrightnessAdjustable(displayCaps);
        caps.minVisibleBrightnessPercent = displayCaps.minVisibleBrightnessPercent;
        caps.sleep = displayCaps.sleep;
        caps.touchWake = true;
        caps.buzzer = displayCaps.buzzer;
        caps.restart = true;
    }
    return caps;
}

void signalStarted(bool success, const String& error) {
    LOG_INFOF("ScreenRuntime: start=%s error=%s internal=%u psram=%u",
              success ? "running" : "failed", error.c_str(),
              static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
              static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    {
        StateLock lock;
        if (lock.locked()) {
            RuntimeState& state = runtimeState();
            state.displayCapabilities = success ? ScreenDevice::instance().capabilities() : DisplayCapabilities{};
            state.startSucceeded = success;
            state.running = success;
            state.systemActionCapabilities = success ? readSystemActionCapabilities() :
                ScreenSystemActionCapabilities{};
            state.lastError = error;
        }
    }
    RuntimeState& state = runtimeState();
    if (state.started) xSemaphoreGive(state.started);
}

void finishTask() {
    // Never delete the task while its published handle still points to it.
    // A contended state lock is retryable, just like backend cleanup.
    for (;;) {
        {
            StateLock lock;
            if (lock.locked()) {
                RuntimeState& state = runtimeState();
                state.running = false;
                state.sleeping = false;
                state.pendingSystemAction = ScreenSystemAction::NONE;
                state.pendingSystemValue = 0;
                state.systemActionCapabilities = {};
                state.allocated = 0;
                state.task = nullptr;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelete(nullptr);
}

struct TouchGesture {
    bool down = false;
    bool confirmationDisplayed = false;
    bool suppressUntilRelease = false;
    bool tapCancelled = false;
    int tapTarget = 0;
#if FASTBEE_ENABLE_VOICE_CHAT
    int handsChoice = 0;
    uint32_t lastHandsContact = 0;
#endif
    uint32_t revision = 0;
    uint8_t pageIndex = 0;
    int slider = -1;
    uint32_t sliderUpdatedMs = 0;
    uint16_t startX = 0;
    uint16_t startY = 0;
    uint16_t lastX = 0;
    uint16_t lastY = 0;
    uint32_t startedMs = 0;
    // Auto-repeat state for motor adjust and numeric ± controls only. Every
    // `gesture = TouchGesture{}` reset (release, invalidation, layout save,
    // controller recovery, sleep) also disarms a pending repeat.
    int repeatCard = -1;
    uint8_t repeatRow = 0;
    uint8_t repeatCol = 0;
    uint32_t repeatNextMs = 0;
    bool repeated = false;
};

bool dispatchCardAction(ScreenPanelCardSnapshot& card,
                        bool discardUnsavedRestartHistory = false,
                        uint32_t displayedRevision = 0, bool confirmed = false) {
    if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
        if (!card.controlRef[0]) return false;
        const char* actions[] = {"", "forward", "reverse", "setSpeed", "setPulse"};
        const uint8_t selected = card.motorConfirmAction;
        card.motorConfirmAction = 0;
        if (!selected || selected > 4) return false;
        const char* blocked = selected <= 2 ? screenMotorStartBlockReason(card, selected == 1) :
            card.pending ? "请等待指令完成" : nullptr;
        if (blocked) {
            strlcpy(card.error, blocked, sizeof(card.error));
            screenRememberMotorFeedback(card, millis());
            return false;
        }
        card.motorUiFeedback[0] = '\0';
        String action(actions[selected]);
        if (selected > 2) action += ":" + String(card.motorConfirmValue);
        uint32_t operation = 0; String error;
        if (ScreenPanelManager::instance().dispatchAction(card.id, ScreenActionKind::MOTOR_COMMAND,
                action, operation, error, card.controlRef, displayedRevision)) {
            card.pending = true; card.error[0] = '\0'; return true;
        }
        strlcpy(card.error, error.c_str(), sizeof(card.error));
        screenRememberMotorFeedback(card, millis());
        return false;
    }
    ScreenActionKind kind = ScreenActionKind::TRIGGER;
    bool target = true;
    if (card.kind == ScreenCardKind::SYSTEM) {
        const bool restart = !strcmp(card.systemActionId, "restart");
        if (restart && (!confirmed || !card.requiresConfirmation || !displayedRevision)) return false;
        kind = restart ? ScreenActionKind::SYSTEM_RESTART : ScreenActionKind::SYSTEM_ACTION;
        target = !strcmp(card.systemActionId, "touch-beep")
            ? !(strcmp(card.value, "true") == 0 || strcmp(card.value, "1") == 0)
            : discardUnsavedRestartHistory;
    } else if (card.visualType == ScreenVisualType::SWITCH) {
        kind = ScreenActionKind::SET_BOOLEAN;
        target = !(card.value[0] &&
                   (strcasecmp(card.value, "true") == 0 ||
                    strcasecmp(card.value, "on") == 0 ||
                    strcmp(card.value, "1") == 0));
    } else if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
        char value[32];
        snprintf(value, sizeof(value), "%.*f", card.precision,
                 static_cast<double>(card.numericValue));
        uint32_t operationId = 0;
        String error;
        if (!ScreenPanelManager::instance().dispatchAction(
                card.id, ScreenActionKind::SET_NUMBER, String(value),
                operationId, error, card.controlRef, displayedRevision)) {
            LOG_WARNINGF("ScreenRuntime: numeric action '%s' rejected: %s",
                         card.id, error.c_str());
            strlcpy(card.error, error.c_str(), sizeof(card.error));
            return false;
        }
        return true;
    }
    uint32_t operationId = 0;
    String error;
    if (!ScreenPanelManager::instance().dispatchAction(
            card.id, kind, kind == ScreenActionKind::SET_BOOLEAN ? String(target ? "on" : "off") :
                card.kind == ScreenCardKind::SYSTEM ? String(target ? "true" : "false") : String(),
            operationId, error, card.controlRef, displayedRevision)) {
        LOG_WARNINGF("ScreenRuntime: action '%s' rejected: %s",
                     card.id, error.c_str());
        strlcpy(card.error, error.c_str(), sizeof(card.error));
        return false;
    }
    return true;
}

bool handleContentTap(StripeRenderer& renderer, ScreenPanelSnapshot& snapshot,
                      ScreenPanelCardSnapshot& card, uint16_t x, uint16_t y,
                      char* confirmationCardId = nullptr, size_t confirmationCapacity = 0,
                      ScreenControlSession* controlSession = nullptr, uint32_t now = 0) {
    const PixelRect bounds = renderer.cardBounds(snapshot, card);
    if (card.visualType == ScreenVisualType::LINE) {
        // A still tap highlights the nearest plotted sample (detail row reads
        // that point). Swipe arbitration stays untouched: any drag past
        // TAP_MOVE_PX cancels the tap before this branch can run.
        const int nearest = renderer.historyTapIndex(card, bounds, x);
        if (nearest >= 0) card.selectedHistorySequence = card.history[nearest].sequence;
        return true;
    }
    // Data, chart, clock and weather surfaces stay read-only; a tap there
    // must not fall through to dispatchCardAction().
    if (card.kind == ScreenCardKind::DATA ||
        card.kind == ScreenCardKind::CHART ||
        card.kind == ScreenCardKind::CLOCK ||
        card.kind == ScreenCardKind::WEATHER) {
        return true;
    }
    if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
        if (!card.controlRef[0]) return true;
        const ScreenMotorLayout layout{bounds};
        if (!layout.valid()) return true;
        String action;
        if (screenRectContains(layout.stop(), x, y)) action = "stop";
        for (unsigned col = 0; col < 2; ++col) {
            if (screenRectContains(layout.direction(col), x, y)) {
                if (const char* blocked = screenMotorStartBlockReason(card, col == 0)) {
                    strlcpy(card.error, blocked, sizeof(card.error));
                    screenRememberMotorFeedback(card, now);
                    return true;
                }
                action = col ? "reverse" : "forward";
            }
        }
        if (action.isEmpty()) {
            if (card.pending) return true;
            for (unsigned row = 0; row < 2; ++row) for (unsigned col = 0; col < 3; ++col) {
                if (!screenRectContains(layout.adjust(row, col), x, y)) continue;
                uint16_t& value = row ? card.motorPulseInput : card.motorSpeedInput;
                bool& dirty = row ? card.motorPulseDirty : card.motorSpeedDirty;
                if (controlSession) controlSession->used(card.controlRef, now);
                if (col < 2) {
                    const int step = row ? card.motorPulseStep : card.motorSpeedStep;
                    value = std::max(0, std::min(65535, static_cast<int>(value) + (col ? step : -step)));
                    dirty = true; card.error[0] = '\0'; card.motorUiFeedback[0] = '\0'; return true;
                }
                action = String(row ? "setPulse:" : "setSpeed:") + String(value);
            }
        }
        if (action.isEmpty()) return true;
        card.motorUiFeedback[0] = '\0';
        const bool motion = action == "forward" || action == "reverse";
        if (motion && card.requiresConfirmation && (!controlSession || !controlSession->allows(card.controlRef))) {
            if (confirmationCardId && confirmationCapacity) {
                card.motorConfirmAction = action == "forward" ? 1 : action == "reverse" ? 2 : action.startsWith("setSpeed:") ? 3 : 4;
                card.motorConfirmValue = card.motorConfirmAction == 3 ? card.motorSpeedInput : card.motorPulseInput;
                strlcpy(confirmationCardId, card.id, confirmationCapacity);
            }
            return true;
        }
        uint32_t operation = 0; String error;
        // Stop may cross an unrelated layout edit, never a change of motor.
        if (!ScreenPanelManager::instance().dispatchAction(card.id, ScreenActionKind::MOTOR_COMMAND,
                action, operation, error, card.controlRef, action == "stop" ? 0 : snapshot.revision)) {
            strlcpy(card.error, error.c_str(), sizeof(card.error));
            screenRememberMotorFeedback(card, now);
        }
        else { card.pending = true; card.error[0] = '\0'; if (controlSession) controlSession->used(card.controlRef, now); }
        return true;
    }
    if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "touch-beep")) {
        const bool enabled = !snapshot.touchBeepEnabled;
        String error;
        if (ScreenPanelManager::instance().queueSetting("touchBeepEnabled", enabled ? 1 : 0, error)) {
            snapshot.touchBeepEnabled = enabled;
            card.numericValue = enabled ? 1 : 0;
            strlcpy(card.value, enabled ? "true" : "false", sizeof(card.value));
            card.error[0] = '\0';
        } else strlcpy(card.error, error.c_str(), sizeof(card.error));
        return true;
    }
    if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "sleep-time") && card.visualType == ScreenVisualType::SWITCH) {
        const uint32_t value = snapshot.idleSleepSeconds == 0 ? 30 : 0;
        String error;
        if (ScreenPanelManager::instance().queueSetting("idleSleepSeconds", value, error)) {
            snapshot.idleSleepSeconds = value;
            card.numericValue = value;
            strlcpy(card.value, value == 0 ? "true" : "false", sizeof(card.value));
            card.error[0] = '\0';
        } else strlcpy(card.error, error.c_str(), sizeof(card.error));
        return true;
    }
    if (card.visualType == ScreenVisualType::SLIDER) {
        // Sliders are changed only by the drag path in the worker. Labels
        // and card padding are deliberately inert.
        return true;
    }
    if (card.visualType == ScreenVisualType::ACTION ||
        card.visualType == ScreenVisualType::SWITCH) {
        // Parent cards are display surfaces; only their explicit control
        // rectangle may fall through to dispatchCardAction().
        if (!renderer.actionHitTest(snapshot, card, x, y)) return true;
    }
    if (card.visualType == ScreenVisualType::NUMBER_CONTROL &&
        renderer.numericControlHitTest(snapshot, card, x, y) == NumericControlHit::NONE) {
        return true;
    }
    if (card.visualType == ScreenVisualType::SELECT) {
        const bool confirm = strcmp(card.systemActionId, "confirm-idle") == 0;
        const uint32_t sleepChoices[] = {0, 30, 60, 120, 300, 600};
        const uint32_t confirmChoices[] = {15, 30, 60, 120, 300, 600};
        const auto* choices = confirm ? confirmChoices : sleepChoices;
        const bool next = screenRectContains(screenSelectButton(bounds, true), x, y);
        if (!next && !screenRectContains(screenSelectButton(bounds, false), x, y)) return true;
        const uint32_t current = static_cast<uint32_t>(card.numericValue);
        uint32_t value = current;
        if (next) { for (size_t i = 0; i < 6; ++i) if (choices[i] > current) { value = choices[i]; break; } }
        else { for (int i = 5; i >= 0; --i) if (choices[i] < current) { value = choices[i]; break; } }
        if (value == current) return true;
        String error;
        if (ScreenPanelManager::instance().queueSetting(confirm ? "controlConfirmIdleSeconds" : "idleSleepSeconds", value, error)) {
            card.numericValue = value; card.error[0] = '\0';
            if (confirm) snapshot.controlConfirmIdleSeconds = value;
            else snapshot.idleSleepSeconds = value;
        }
        else strlcpy(card.error, error.c_str(), sizeof(card.error));
        return true;
    }
    return false;
}

void handleTap(StripeRenderer& renderer, ScreenPanelSnapshot& snapshot,
               uint16_t x, uint16_t y, char* confirmationCardId,
               size_t confirmationCapacity, ScreenControlSession* controlSession = nullptr,
               uint32_t now = 0, bool confirmationDisplayed = false) {
    if (controlSession) controlSession->observe(snapshot.revision, now, snapshot.controlConfirmIdleSeconds);
    const int pageTab = renderer.pageNavigationHit(snapshot, x, y);
    if (pageTab >= 0) {
        confirmationCardId[0] = '\0';
        const int pageIndex = renderer.navigationPageIndex(snapshot, pageTab);
        if (pageIndex == -2) renderer.toggleNavigation();
        else if (pageIndex >= 0 && pageIndex < snapshot.pageCount) {
            renderer.closeNavigation();
            ScreenPanelManager::instance().setActivePage(snapshot, snapshot.pages[pageIndex].id);
        }
        return;
    }
    if (renderer.navigationOpen()) {
        const int pageIndex = renderer.pageMenuHit(snapshot, x, y);
        if (pageIndex >= 0) {
            renderer.closeNavigation();
            confirmationCardId[0] = '\0';
            ScreenPanelManager::instance().setActivePage(snapshot, snapshot.pages[pageIndex].id);
        }
        return;
    }
    if (confirmationCardId[0]) {
        ScreenPanelCardSnapshot* selected = nullptr;
        for (uint8_t i = 0; i < snapshot.cardCount; ++i)
            if (!strcmp(snapshot.cards[i].id, confirmationCardId)) { selected = &snapshot.cards[i]; break; }
        const bool motor = selected && selected->visualType == ScreenVisualType::MOTOR_CONTROL;
        if (motor && renderer.confirmationStopHit(x, y)) {
            uint32_t operation = 0; String error;
            if (!ScreenPanelManager::instance().dispatchAction(selected->id, ScreenActionKind::MOTOR_COMMAND, String("stop"), operation, error, selected->controlRef))
                strlcpy(selected->error, error.c_str(), sizeof(selected->error));
            else { selected->pending = true; selected->error[0] = '\0'; }
            selected->motorConfirmAction = 0;
            confirmationCardId[0] = '\0';
            return;
        }
        bool confirmed = false;
        if (!renderer.confirmationChoice(x, y, confirmed, motor)) return;
        if (confirmed && confirmationDisplayed) {
            for (uint8_t i = 0; i < snapshot.cardCount; ++i) {
                if (strncmp(snapshot.cards[i].id, confirmationCardId,
                            confirmationCapacity) == 0) {
                    const bool discardHistory =
                        snapshot.cards[i].kind == ScreenCardKind::SYSTEM &&
                        strcmp(snapshot.cards[i].error,
                               "history_save_failed") == 0;
                    if (dispatchCardAction(snapshot.cards[i], discardHistory, snapshot.revision, true) && controlSession &&
                        snapshot.cards[i].visualType == ScreenVisualType::MOTOR_CONTROL)
                        controlSession->approve(snapshot.cards[i].controlRef, now);
                    break;
                }
            }
        }
        confirmationCardId[0] = '\0';
        return;
    }

    const int index = renderer.hitTest(snapshot, x, y);
    if (index < 0 || index >= snapshot.cardCount) return;
    ScreenPanelCardSnapshot& card = snapshot.cards[index];
#if FASTBEE_JC_V3_APP
    if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot")) {
        if (!runtimeState().refreshRequested.load(std::memory_order_acquire)) {
            const StripeRenderer::StillLayout layout(renderer.cardBounds(snapshot, card));
#if FASTBEE_JC_V3_GB
            if (renderer.gbShown()) {
                if (screenRectContains(layout.other, x, y)) Camera::JcStill::gbCancel();
                return;
            }
#endif
            Camera::JcStill::tap(layout.hit(x, y), snapshot.revision, snapshot.activePageIndex, now);
        }
        return;
    }
#endif
    if (card.kind == ScreenCardKind::PAGE_LINK) {
        if (card.targetPageId[0]) {
            ScreenPanelManager::instance().setActivePage(snapshot, card.targetPageId);
        }
        return;
    }
    if (handleContentTap(renderer, snapshot, card, x, y, confirmationCardId, confirmationCapacity, controlSession, now)) return;
    if (card.pending) return;
    if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
        const NumericControlHit hit = renderer.numericControlHitTest(
            snapshot, card, x, y);
        if (hit == NumericControlHit::DECREMENT ||
            hit == NumericControlHit::INCREMENT) {
            const double direction = hit == NumericControlHit::INCREMENT ? 1.0 : -1.0;
            const double next = std::max<double>(card.rangeMin,
                std::min<double>(card.rangeMax,
                    static_cast<double>(card.numericValue) +
                    direction * card.numericStep));
            const double scale = std::pow(10.0, card.precision);
            card.numericValue = static_cast<float>(std::round(next * scale) / scale);
            return;
        }
        if (hit != NumericControlHit::EXECUTE) return;
    }
    if (card.requiresConfirmation) {
        strlcpy(confirmationCardId, card.id, confirmationCapacity);
        return;
    }
#if FASTBEE_JC_V3_APP
    // Factory pages exist before the first save. Only a local tap on their
    // sleep buttons may blank the display without a persisted action binding.
    if (card.kind == ScreenCardKind::SYSTEM && card.visualType == ScreenVisualType::ACTION &&
        !strcmp(card.systemActionId, "sleep")) {
        if (!card.interactive || snapshot.activePageIndex >= snapshot.pageCount ||
            runtimeState().refreshRequested.load(std::memory_order_acquire)) return;
        const bool builtIn = ScreenPanelManager::instance().isDefaultSleepTarget(
            snapshot.revision, snapshot.pages[snapshot.activePageIndex].id, card.id);
        bool accepted;
        if (builtIn) {
            String error;
            accepted = ScreenRuntime::instance().requestSystemAction(ScreenSystemAction::SLEEP, 0, error);
            strlcpy(card.error, error.c_str(), sizeof(card.error));
        } else {
            accepted = dispatchCardAction(card, false, snapshot.revision);
        }
        Serial.printf("JC_V3_SLEEP_REQUEST source=%s accepted=%u\n", builtIn ? "default" : "saved", unsigned(accepted));
        return;
    }
#endif
    dispatchCardAction(card, false, snapshot.revision);
}

void changePage(ScreenPanelSnapshot& snapshot, int direction) {
    if (snapshot.pageCount < 2) return;
    int next = static_cast<int>(snapshot.activePageIndex) + direction;
    if (next < 0 || next >= snapshot.pageCount) return;
    ScreenPanelManager::instance().setActivePage(snapshot, snapshot.pages[next].id);
}

#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
// The snapshot contains every page's geometry. No extra device reads are
// needed to find a voice card on a page that has not been opened yet.
int voiceWakePage(const ScreenPanelSnapshot& panel, const StripeRenderer& renderer) {
#if FASTBEE_JC_V3_APP
    // A trained wake listener owns RX even without a turn. Yield it when
    // entering a camera page so a tap need not race the listener's shutdown.
    if (panel.activePageIndex < panel.pageCount) {
        const auto& active = panel.pages[panel.activePageIndex];
        for (size_t j = active.firstCard; j < active.firstCard + active.cardCount && j < panel.cardCount; ++j) {
            const auto& card = panel.cards[j];
            if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot")) return -1;
        }
    }
#endif
    int first = -1;
    for (uint8_t i = 0; i < panel.pageCount; ++i) {
        const auto& page = panel.pages[i];
        for (size_t j = page.firstCard; j < page.firstCard + page.cardCount && j < panel.cardCount; ++j) {
            const auto& card = panel.cards[j];
            if (card.kind != ScreenCardKind::SYSTEM || card.visualType != ScreenVisualType::ACTION ||
                strcmp(card.systemActionId, "voice-chat") || !renderer.canWakeOnCard(card, page)) continue;
            if (i == panel.activePageIndex) return i;
            if (first < 0) first = i;
            break;
        }
    }
    return first;
}

// Resolve only saved controls. A voice turn may originate on any tab, so
// motor readiness cannot be inferred from the inactive tab's cached values.
struct VoicePanelControl {
    uint32_t ticket = 0, epoch = 0;
    char binding[97]{};
    const ScreenPanelCardSnapshot* motor = nullptr;

    const char* resolve(const VoiceLocalAction& a, const ScreenPanelSnapshot& panel) {
        using A = VoiceLocalAction;
        binding[0] = 0;
        motor = nullptr;
        epoch = SensorConfigEpoch::current();
        if (a.kind == A::Light || a.kind == A::SetVolume) {
            strcpy(binding, a.kind == A::Light ? "local.brightness" : "local.volume");
            return nullptr;
        }
        if (!a.motor() && a.kind != A::On && a.kind != A::Off) return "操作不可用";
        char title[65]{};
        snprintf(title, sizeof(title), "%s%s", a.kind == A::On ? "打开" : "关闭", a.name);
        const ScreenPanelCardSnapshot* found = nullptr;
        for (uint8_t i = 0; i < panel.cardCount; ++i) {
            const auto& c = panel.cards[i];
            if (a.motor()) {
                if (c.kind != ScreenCardKind::CONTROL || c.visualType != ScreenVisualType::MOTOR_CONTROL ||
                    !c.controlRef[0]) continue;
            } else if (!a.name[0] || strcmp(title, c.title)) continue;
            if (found) return a.motor() ? "有多台电机，请在电机页操作" : "卡片重名，请修改名称";
            found = &c;
        }
        if (!found || !found->interactive || found->kind != ScreenCardKind::CONTROL)
            return a.motor() ? "请先绑定步进电机" : "未找到可用按钮";
        if (!a.motor()) {
            if (found->visualType != ScreenVisualType::ACTION ||
                !ScreenPanelManager::instance().voiceRuleTarget(found->controlRef, binding))
                return "请核对按钮和开关规则";
        } else {
            if (!found->requiresConfirmation || strncmp(found->controlRef, "motor.", 6) ||
                strlen(found->controlRef) >= sizeof(binding)) return "请核对电机绑定和确认设置";
            strcpy(binding, found->controlRef);
            motor = found;
        }
        return nullptr;
    }

    bool submitMotor(const VoiceLocalAction& a, uint32_t revision, char (&out)[256]) const {
        using A = VoiceLocalAction;
        auto reject = [&](const char* s) { strlcpy(out, s, sizeof(out)); return false; };
        if (!motor || !a.motor() || !SensorConfigEpoch::matches(epoch) || strcmp(binding, motor->controlRef))
            return reject("电机绑定已变化");
        if (a.kind != A::MotorStop) {
            MotorControlState live;
            if (!MotorControlService::instance().state(String(binding), live)) return reject("电机状态不可用");
            if (live.pending) return reject("请等待上一条指令完成");
            if (motor->motorSpeedDirty || motor->motorPulseDirty) return reject("请先应用电机参数");
            if (live.softLimitEnabled && !live.referenceKnown) return reject("请先核对电机参考位置");
        }
        const char* command = a.kind == A::MotorForward ? "forward" : a.kind == A::MotorReverse ? "reverse" : "stop";
        uint32_t operation = 0;
        String error;
        if (!ScreenPanelManager::instance().dispatchAction(motor->id, ScreenActionKind::MOTOR_COMMAND,
                String(command), operation, error, binding, revision, true, epoch))
            return reject("未提交，请检查电机页");
        snprintf(out, sizeof(out), "%s请求已提交，请核对电机",
                 a.kind == A::MotorForward ? "正转" : a.kind == A::MotorReverse ? "反转" : "停止");
        return true;
    }
};

// Neither measurements nor the outcome are returned to the speech service.
void applyLocalVoiceChoice(const VoiceLocalAction& a, const ScreenPanelSnapshot& panel,
                           AudioService& audio, char (&out)[256], bool* acceptedControl = nullptr,
                           uint32_t voiceEpoch = 0, const char* voiceTarget = nullptr) {
    using A = VoiceLocalAction;
    if (acceptedControl) *acceptedControl = false;
    auto reply = [&](const char* s) { strlcpy(out, s, sizeof(out)); };
    auto mqttStatus = []() -> const char* {
#if FASTBEE_ENABLE_MQTT
        auto* framework = FastBeeFramework::getInstance();
        auto* protocols = framework ? framework->getProtocolManager() : nullptr;
        if (protocols) {
            auto client = protocols->acquireMQTTClient();
            if (client) return client->getIsConnected() && !client->isStopped()
                               ? "MQTT 已连接" : "MQTT 未连接";
        }
#endif
        return "MQTT 状态不可用";
    };
    switch (a.kind) {
    case A::Overview: {
        const auto seconds = static_cast<unsigned long>(esp_timer_get_time() / 1000000);
        snprintf(out, sizeof(out), "WiFi %s  %s\n内存可用 %u KB  音量 %u%%\n已运行 %lu 小时 %lu 分",
                 WiFi.status() == WL_CONNECTED ? "已连接" : "未连接", mqttStatus(),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
                 unsigned(audio.volume()), seconds / 3600, seconds / 60 % 60);
        return;
    }
    case A::MotorStatus: {
        // Cached command evidence only. Do not poll the bus or infer physical motion.
        const char* ref = nullptr;
        for (uint8_t i = 0; i < panel.cardCount; ++i) {
            const auto& card = panel.cards[i];
            if (card.kind != ScreenCardKind::CONTROL || card.visualType != ScreenVisualType::MOTOR_CONTROL ||
                strncmp(card.controlRef, "motor.", 6)) continue;
            if (ref) return reply("有多台电机，请在电机页查看");
            ref = card.controlRef;
        }
        MotorControlState live;
        if (!ref || !MotorControlService::instance().state(String(ref), live)) return reply("电机运动状态未知");
        if (live.pending) return reply("电机指令处理中，运动状态未知");
        if (!live.commandKnown || !live.commandUpdatedMs || millis() - live.commandUpdatedMs > 60000)
            return reply("电机运动状态未知");
        return reply(live.commandSuccess && live.acknowledgedMs && millis() - live.acknowledgedMs <= 60000
                     ? "电机指令已应答，运动状态未知" : "电机指令未确认，请检查连接");
    }
    case A::Temperature:
    case A::Weather:
#if FASTBEE_ENABLE_REMOTE_RESOURCES
        RemoteResourceManager::instance().describeCurrentWeather(out, sizeof(out));
        return;
#else
        return reply("此版本未启用天气服务");
#endif
    case A::Memory:
        snprintf(out, sizeof(out), "内部可用内存 %u KB", unsigned(heap_caps_get_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024)); return;
    case A::Wifi:
        if (WiFi.status() != WL_CONNECTED) return reply("WiFi 未连接");
        {
            const int signal = WiFi.RSSI();
            if (signal >= 0 || signal < -126 || WiFi.status() != WL_CONNECTED)
                return reply("WiFi 信号暂不可用");
            snprintf(out, sizeof(out), "WiFi 已连接，信号 %d dBm", signal); return;
        }
    case A::Uptime: {
        auto seconds = static_cast<unsigned long>(esp_timer_get_time() / 1000000);
        snprintf(out, sizeof(out), "已运行 %lu 小时 %lu 分 %lu 秒", seconds / 3600, seconds / 60 % 60, seconds % 60);
        return;
    }
    case A::Mqtt: return reply(mqttStatus());
    case A::SetVolume:
        if (!a.value || !audio.setVolume(a.value)) return reply("音量调整失败");
        if (acceptedControl) *acceptedControl = true;
        [[fallthrough]];
    case A::Volume:
        snprintf(out, sizeof(out), "当前音量 %u%%", unsigned(audio.volume())); return;
    case A::Draft:
        snprintf(out, sizeof(out), "规则草案（未启用）\n温度%s%u度时%s%s。请在外设执行中核对配置。",
                 a.above ? "高于" : "低于", unsigned(a.value), a.enable ? "打开" : "关闭", a.name);
        return;
    case A::Read: case A::On: case A::Off: break;
    default: return reply("此操作不可用");
    }
    // Only exact, unique titles in the current panel can be addressed.
    char title[65]{};
    snprintf(title, sizeof(title), "%s%s", a.kind == A::Read ? "" : a.kind == A::On ? "打开" : "关闭", a.name);
    const ScreenPanelCardSnapshot* found = nullptr;
    for (uint8_t i = 0; i < panel.cardCount; ++i) {
        const auto& c = panel.cards[i];
        if (!a.name[0] || strcmp(title, c.title)) continue;
        if (found) return reply("卡片重名，请修改名称");
        found = &c;
    }
    if (!found) return reply("未找到同名屏幕卡片");
    auto& manager = ScreenPanelManager::instance();
    if (a.kind == A::Read) {
        if (found->kind != ScreenCardKind::DATA || !found->sourceRef[0]) return reply("请选择数据卡片");
        // Off-page values in the active-only snapshot may never have been sampled.
        constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        auto* storage = heap_caps_get_free_size(caps) >= sizeof(ScreenPanelSnapshot) + panel.storage.bytes + 65536 &&
                        heap_caps_get_largest_free_block(caps) >= sizeof(ScreenPanelSnapshot)
                      ? heap_caps_malloc(sizeof(ScreenPanelSnapshot), caps) : nullptr;
        if (!storage) return reply("内存不足，暂时无法读取");
        auto* fresh = new (storage) ScreenPanelSnapshot{};
        reply("暂无有效读数");
        if (manager.getSnapshot(*fresh) && panel.revision == fresh->revision) {
            for (uint8_t i = 0; i < fresh->cardCount; ++i) {
                const auto& c = fresh->cards[i];
                if (strcmp(c.id, found->id) || strcmp(c.sourceRef, found->sourceRef) ||
                    c.quality != ScreenValueQuality::GOOD || c.pending || c.error[0] ||
                    !c.updatedMs || !c.value[0] ||
                    millis() - c.updatedMs > 60000) continue;
                if (!strcmp(c.sourceRef, "system.wifiRssi")) {
                    char* end = nullptr;
                    const auto dbm = strtol(c.value, &end, 10);
                    if (*end || dbm >= 0 || dbm < -126) continue;
                }
                snprintf(out, sizeof(out), "%s：%s %s\n%lu 秒前更新", a.name, c.value, c.unit,
                         static_cast<unsigned long>((millis() - c.updatedMs) / 1000));
                break;
            }
        }
        fresh->~ScreenPanelSnapshot();
        heap_caps_free(storage);
        return;
    }
    if (found->kind != ScreenCardKind::CONTROL || found->visualType != ScreenVisualType::ACTION ||
        !found->interactive || strncmp(found->controlRef, "rule.", 5))
        return reply("仅支持已绑定的动作按钮");
    uint32_t operation = 0;
    String error;
    const bool accepted = manager.dispatchAction(found->id, ScreenActionKind::TRIGGER,
        String(), operation, error, found->controlRef, panel.revision, true, voiceEpoch, voiceTarget);
    if (acceptedControl) *acceptedControl = accepted;
    if (!accepted && error == "VOICE_CONTROL_PENDING") return reply("请先核对上次操作结果");
    reply(accepted ? "操作已提交，请核对开关状态" : "未提交，请检查卡片和规则");
}
#endif

#if FASTBEE_JC_V3_APP
// Keep the startup page read-only while the rest of the framework initializes.
// Discard contacts here so a held finger cannot activate an action on handoff.
bool waitForJcPanel(RuntimeState& state, ScreenDevice& device, TouchGesture& gesture) {
    const uint32_t started = millis();
    while (state.holdBootPage.load(std::memory_order_acquire)) {
        if (state.stopRequested.load(std::memory_order_acquire)) return false;
        const uint32_t now = millis();
        if (now - started >= 60000U) {
            Serial.println("JC_V3_BOOT_HANDOFF_TIMEOUT");
            return false;
        }
        device.display()->service(now);
        ITouchBackend* touch = device.touch();
        TouchPoint point;
        if (touch && touch->ready() && touch->poll(point))
            gesture.suppressUntilRelease = point.pressed || point.cancelled;
        vTaskDelay(pdMS_TO_TICKS(TOUCH_POLL_MS));
    }
    return !state.stopRequested.load(std::memory_order_acquire);
}
#endif

void runScreenTask() {
    RuntimeState& state = runtimeState();
    ScreenDevice& device = ScreenDevice::instance();
    StripeRenderer renderer;
    ScreenPanelSnapshot* snapshot = nullptr;
    size_t snapshotBytes = 0;
    String error;

    if (!device.configured()) {
        signalStarted(false, "SCREEN_DISPLAY_NOT_CONFIGURED");
        return;
    }
    state.backlightChanging.store(true, std::memory_order_release);
    const bool activated = device.activate(error);
    publishBacklightResources();
    if (!activated) {
        signalStarted(false, error);
        return;
    }

    void* snapshotMemory = allocatePreferred(sizeof(ScreenPanelSnapshot));
    if (!snapshotMemory) {
        signalStarted(false, "SCREEN_SNAPSHOT_ALLOCATION_FAILED");
        return;
    }
    snapshot = new (snapshotMemory) ScreenPanelSnapshot();
    ScreenPanelSnapshotCache snapshotCache;
    if (!ScreenPanelManager::instance().getActiveSnapshot(*snapshot, snapshotCache)) {
        snapshot->~ScreenPanelSnapshot();
        heap_caps_free(snapshotMemory);
        signalStarted(false, "SCREEN_SNAPSHOT_UNAVAILABLE");
        return;
    }

    snapshotBytes = sizeof(ScreenPanelSnapshot) + snapshot->storage.bytes;
    const DisplayConfigParams* config = device.config();
    if (!config || !renderer.begin(device.display(), *config, error)) {
        snapshot->~ScreenPanelSnapshot();
        heap_caps_free(snapshotMemory);
        signalStarted(false, error.isEmpty() ?
                      String("SCREEN_RENDER_INIT_FAILED") : error);
        return;
    }

    TouchGesture gesture;
#if SCREEN_HAS_ROBOT_HOLD
    Robot::RobotMotionTouchPort robotTouch;
    uint32_t shownRevision = 0;
    uint8_t shownPage = 0;
    bool robotContactDown = false;
#endif
#if FASTBEE_JC_V3_APP
    const bool bootDark = state.holdBootPage.load(std::memory_order_acquire);
    if (bootDark) {
        if (!device.display()->holdBootBacklight(true) || !renderer.renderJcBootPage()) {
            snapshot->~ScreenPanelSnapshot();
            heap_caps_free(snapshotMemory);
            signalStarted(false, "SCREEN_JC_BOOT_RENDER_FAILED");
            return;
        }
        Serial.println("JC_V3_BOOT_DRAWN");
        Serial.println("JC_V3_BOOT_DARK");
    }
#endif
    const size_t framebufferBytes = screenFramebufferBytes(config);
    signalStarted(true, "");
    updateRuntimeState(true, false, snapshotBytes + renderer.bufferBytes() + framebufferBytes);
#if FASTBEE_JC_V3_APP
    const bool handedOff = waitForJcPanel(state, device, gesture);
    if (!handedOff || (bootDark && !device.display()->holdBootBacklight(false))) {
        if (handedOff) Serial.println("JC_V3_LIGHT_RELEASE_FAILED");
        snapshot->~ScreenPanelSnapshot();
        heap_caps_free(snapshotMemory);
        return;
    }
    if (bootDark) Serial.println("JC_V3_LIGHT_RELEASE");
#endif
    char confirmationCardId[41] = {};
    bool confirmationDisplayed = false;
    ScreenControlSession controlSession;
    uint32_t controlSessionRevision = snapshot->revision;
    uint8_t controlSessionPage = snapshot->activePageIndex;
#if FASTBEE_ENABLE_AUDIO
    LocalAudioButton micButton;
    auto& localAudio = AudioService::instance();
#if FASTBEE_ENABLE_VOICE_CHAT
    uint32_t lastVoiceCheck = 0;
    // A local choice belongs to the page that started the turn. A late
    // response cannot migrate to a second voice card after a layout change.
    uint32_t voiceTurnRevision = 0;
    uint8_t voiceTurnPage = 0;
    uint32_t displayedTicket = 0;
    uint32_t wakeRevision = 0;
    uint32_t wakeRoutedAt = 0;
    uint8_t wakePage = 0;
    uint32_t handsRevision = 0, handsAt = 0;
    bool voiceTouchDown = false;
    uint8_t handsPage = 0;
    bool handsDisplayed = false;
    const char* handsNotice = nullptr;
    VoicePanelControl voiceControl;
    auto invalidateTurn = [&]() {
        voiceControl.ticket = 0;
        wakeRevision = 0;
        handsRevision = 0;
        handsDisplayed = false;
        handsNotice = nullptr;
        localAudio.cancelHandsFree();
        voiceTurnRevision = displayedTicket = 0;
        if (const auto ticket = localAudio.pendingVoiceChoice()) localAudio.finishVoiceChoice(ticket, false);
#if FASTBEE_JC_V3_APP
        // The incoming page can have its own voice card. Hide the old one
        // first to cancel late replies and clear its local control grants.
        localAudio.setVoiceCardVisible(false);
#else
        localAudio.resetVoiceControls();
#endif
    };
#endif
#endif
    uint32_t lastSnapshotMs = 0;
    uint32_t lastMotorReadMs = 0;
    uint32_t lastInteractionMs = millis();
    uint32_t previousHash = 0;
    uint8_t appliedBrightness = 255;
    uint32_t idleSleepSeconds = snapshot->idleSleepSeconds;
    bool sleeping = false;
    bool forceRender = true;
#if FASTBEE_JC_V3_APP
    bool firstRender = true, firstTouch = true, firstFrame = true;
    bool panelDrawn = false;
    uint32_t lastPanelReportMs = lastInteractionMs;
#endif
    bool snapshotRetryPending = false;
    bool touchWakePending = false;
    bool touchWakeContactDown = false;
    uint8_t touchWakeAttempts = 0;
    uint32_t touchWakeNextAttemptMs = 0;
    bool renderRetryPending = false;
    uint32_t lastRenderAttemptMs = 0;
    uint32_t renderFaultFirstMs = 0;
    uint8_t renderedFaultFlags = SCREEN_FAULT_NONE;
    bool brightnessOverridden = false;
    uint32_t brightnessOverrideRevision = 0;
    const auto applySlider = [&](uint16_t x, bool released) {
        auto& card = snapshot->cards[gesture.slider];
        const auto rect = renderer.cardBounds(*snapshot, card);
        const uint8_t value = std::max(0, std::min(100, (static_cast<int>(x) - rect.x - 20) * 100 /
                                                   std::max<int>(1, rect.w - 40)));
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_AUDIO
        if (!strcmp(card.systemActionId, "volume")) {
            // Volume is a local runtime preference. Never unmute, play a
            // preview, persist it, or fall through to the brightness path.
            if (!card.interactive || !localAudio.enabled() || !strcmp(localAudio.toneState(), "cleanup_pending") ||
                gesture.revision != snapshot->revision || gesture.pageIndex != snapshot->activePageIndex ||
                state.refreshRequested.load(std::memory_order_acquire)) return;
            const uint8_t level = std::max<uint8_t>(1, value);
            if (level != localAudio.volume() && localAudio.setVolume(level)) {
                card.numericValue = localAudio.volume();
                forceRender = true;
            }
            return;
        }
#endif
        if (strcmp(card.systemActionId, "brightness")) return;
#if FASTBEE_JC_V3_GB
        if (!value) Camera::JcStill::gbCancel();
#endif
        if (device.display()->setBrightness(value)) {
            appliedBrightness = value;
            card.numericValue = value;
            brightnessOverridden = true;
            brightnessOverrideRevision = snapshot->revision;
            if (!released) {
                forceRender = true;
                state.refreshRequested.store(true, std::memory_order_release);
            }
        }
        if (released) {
            String saveError;
            if (!ScreenPanelManager::instance().queueSetting("brightnessPercent", appliedBrightness, saveError)) {
                strlcpy(card.error, saveError.c_str(), sizeof(card.error));
                ScreenPanelManager::instance().reportApplication(false, false, saveError);
            }
        }
    };
#if FASTBEE_ENABLE_VOICE_CHAT
    auto executeVoice = [&](uint32_t ticket) {
        VoiceLocalAction action;
        if (!localAudio.takeVoiceChoice(ticket, action)) return;
        bool accepted = false;
        char response[256]{};
        if (action.control() && (voiceControl.ticket != ticket || !SensorConfigEpoch::matches(voiceControl.epoch))) {
            strlcpy(response, "设备已变化，请重新操作", sizeof(response));
        } else if (action.motor()) {
            accepted = voiceControl.submitMotor(action, snapshot->revision, response);
        } else if (action.kind == VoiceLocalAction::Light) {
            const auto cap = device.display()->capabilities();
            if (!screenBrightnessAdjustable(cap) || !cap.brightness)
                strlcpy(response, "此屏幕不支持调节亮度", sizeof(response));
            else if ((cap.brightnessContinuous && action.value < cap.minVisibleBrightnessPercent) ||
                     !device.display()->setBrightness(action.value))
                strlcpy(response, "亮度调整失败", sizeof(response));
            else {
                appliedBrightness = action.value;
                brightnessOverridden = accepted = true;
                brightnessOverrideRevision = snapshot->revision;
                forceRender = true;
                snprintf(response, sizeof(response), "当前亮度 %u%%", unsigned(appliedBrightness));
            }
        } else applyLocalVoiceChoice(action, *snapshot, localAudio, response, &accepted, voiceControl.epoch,
                                     voiceControl.binding);
        voiceControl.ticket = 0;
        localAudio.reportVoiceChoice(ticket, response, accepted);
    };
#endif
    // Clear a retained latch before accepting feedback, including MCU-only
    // resets. A failed OFF stays pending through sleep and bus recovery.
    bool buzzerNeedsOff = device.display()->capabilities().buzzer;
    uint32_t buzzerOffAtMs = 0;
    uint32_t buzzerOffFailureLoggedAtMs = 0;
    uint32_t lastTouchBeepMs = 0;
    bool touchBeepStarted = false;
    const auto touchFeedback = [&](uint32_t now) {
#if FASTBEE_ENABLE_AUDIO
        if (!device.display()->capabilities().buzzer && snapshot->touchBeepEnabled &&
            (!touchBeepStarted || now - lastTouchBeepMs >= 100U) &&
            AudioService::instance().requestTone()) {
            lastTouchBeepMs = now;
            touchBeepStarted = true;
            return;
        }
#endif
        if (!snapshot->touchBeepEnabled || buzzerNeedsOff ||
            !device.display()->capabilities().buzzer ||
            (touchBeepStarted && now - lastTouchBeepMs < 100U)) return;
        // One short asynchronous pulse per touch. The common off/retry path
        // also clears a pulse whose I2C write failed part way through.
        const bool sounded = device.display()->setBuzzer(true);
        buzzerNeedsOff = true;
        const uint32_t duration = std::max<uint32_t>(20U,
            std::min<uint32_t>(150U, config->touchBuzzerDurationMs));
        buzzerOffAtMs = sounded ? now + duration : now;
        lastTouchBeepMs = now; touchBeepStarted = true;
    };
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
    uint32_t lastPerfReportMs = millis();
    uint32_t snapshotCount = 0, renderCount = 0;
    uint64_t snapshotMicros = 0, renderMicros = 0;
    uint32_t snapshotMaxMicros = 0, renderMaxMicros = 0;
#endif
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
    // Start the real-time deadline even if a snapshot/render fails. Diagnostic
    // errors or early task notifications must never leave touch frozen forever.
    ScreenWorkerIsolation isolation(millis());
    int announcedIsolationPhase = -1;
#endif

#if FASTBEE_ENABLE_SD_BACKGROUND
    size_t observedBufferBytes = renderer.bufferBytes();
#endif
    while (!state.stopRequested.load(std::memory_order_acquire)) {
        const uint32_t now = millis();
#if FASTBEE_JC_V3_GB
        if (Camera::JcStill::gbAllowed()) {
            if (renderRetryPending || !device.touch() || !device.touch()->ready() ||
                device.touchError().length()) {
                Camera::JcStill::gbCancel();
            } else if (sleeping) {
                const auto level = brightnessOverridden ? appliedBrightness : snapshot->brightnessPercent;
                if (!level || !device.display()->setBrightness(level) || !device.display()->setSleep(false)) {
                    Camera::JcStill::gbCancel();
                } else {
                    appliedBrightness = level;
                    sleeping = false;
                    lastInteractionMs = now;
                    renderer.invalidate();
                    forceRender = true;
                    updateRuntimeState(true, false, snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                }
            }
        }
#endif
#if FASTBEE_JC_V3_APP
        if (Camera::JcStill::service(snapshot->revision, snapshot->activePageIndex, now,
                sleeping || renderer.editing() || renderer.navigationOpen() || confirmationCardId[0] ||
                renderRetryPending || snapshotRetryPending || !device.touch() || !device.touch()->ready() ||
                device.touchError().length() ||
                state.refreshRequested.load(std::memory_order_acquire))) forceRender = true;
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
        if (renderer.pollSdBackground(now, sleeping)) forceRender = true;
        // The reader can allocate/free between polls, outside the UI task.
        const size_t currentBytes = renderer.bufferBytes();
        if (observedBufferBytes != currentBytes) {
            observedBufferBytes = currentBytes;
            updateRuntimeState(true, sleeping, snapshotBytes + currentBytes + framebufferBytes);
        }
#endif
        controlSession.observe(snapshot->revision, now, snapshot->controlConfirmIdleSeconds);
        if (confirmationCardId[0] && now - lastInteractionMs >= snapshot->controlConfirmIdleSeconds * 1000U)
            { confirmationCardId[0] = '\0'; forceRender = true; }
        // The driver latches underflow events in VSYNC. Admission and recovery
        // requests run here, outside the interrupt and without file logging.
        fastbee_rgb_recovery_service(now);
        if (device.display()) device.display()->service(now);
        if (device.serviceTouch(now)) {
#if FASTBEE_ENABLE_AUDIO
            micButton.reset(localAudio);
#if FASTBEE_ENABLE_VOICE_CHAT
            invalidateTurn();
#endif
#endif
            // Never complete a gesture or a pending confirmation across a
            // controller failure/reinitialization. Only the screen task owns I/O.
#if FASTBEE_SCREEN_DESKTOP_EDIT
            renderer.editor.interrupt();
#endif
            gesture = TouchGesture{};
            gesture.suppressUntilRelease = true;
            renderer.setPressed(nullptr);
            confirmationCardId[0] = '\0';
            controlSession.reset();
            lastInteractionMs = now;
            if (sleeping && device.display()->setSleep(false)) {
                sleeping = false;
                renderer.invalidate();
                updateRuntimeState(true, false, snapshotBytes + renderer.bufferBytes() + framebufferBytes);
            }
            const auto caps = readSystemActionCapabilities();
            {
                StateLock lock;
                if (lock.locked()) state.systemActionCapabilities = caps;
            }
            forceRender = true;
        }

        // The active-high buzzer must always converge to off. A failed I2C
        // write remains pending and is retried without blocking rendering.
        if (buzzerNeedsOff &&
            static_cast<int32_t>(now - buzzerOffAtMs) >= 0) {
            if (device.display()->setBuzzer(false)) {
                buzzerNeedsOff = false;
            } else {
                buzzerOffAtMs = now + BUZZER_OFF_RETRY_MS;
                if (!buzzerOffFailureLoggedAtMs ||
                    now - buzzerOffFailureLoggedAtMs >= 1000U) {
                    LOG_WARNING("ScreenRuntime: buzzer off write failed; retrying");
                    buzzerOffFailureLoggedAtMs = now;
                }
            }
        }

        ScreenSystemAction pendingAction = ScreenSystemAction::NONE;
        uint8_t pendingValue = 0;
        {
            StateLock lock(0);
            if (lock.locked() &&
                state.pendingSystemAction != ScreenSystemAction::NONE) {
                pendingAction = state.pendingSystemAction;
                pendingValue = state.pendingSystemValue;
                state.pendingSystemAction = ScreenSystemAction::NONE;
                state.pendingSystemValue = 0;
            }
        }
        if (pendingAction != ScreenSystemAction::NONE) {
            const DisplayCapabilities caps = device.display()->capabilities();
            bool applied = false;
            if (pendingAction == ScreenSystemAction::SET_BRIGHTNESS &&
                caps.brightness) {
                if (sleeping) {
                    applied = device.display()->setSleep(false);
                    if (applied) sleeping = false;
                } else {
                    applied = true;
                }
#if FASTBEE_JC_V3_GB
                if (!pendingValue) Camera::JcStill::gbCancel();
#endif
                if (applied) applied = device.display()->setBrightness(pendingValue);
                if (applied) {
                    appliedBrightness = pendingValue;
                    renderer.invalidate();
                    forceRender = true;
                    brightnessOverridden = true;
                    brightnessOverrideRevision = snapshot->revision;
                    lastInteractionMs = now;
                    updateRuntimeState(true, sleeping,
                        snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                }
            } else if (pendingAction == ScreenSystemAction::SLEEP &&
                       caps.sleep && device.touch() && device.touch()->ready()) {
#if FASTBEE_JC_V3_GB
                Camera::JcStill::gbCancel();
#endif
                // A sleep tap is intentionally silent.  Clear any earlier
                // feedback pulse before blanking the backlight so a failed
                // or delayed I2C write cannot leave the buzzer latched while
                // the panel is asleep.
                if (caps.buzzer) {
                    buzzerNeedsOff = !device.display()->setBuzzer(false);
                    buzzerOffAtMs = now + BUZZER_OFF_RETRY_MS;
                    if (!buzzerNeedsOff) buzzerOffFailureLoggedAtMs = 0;
                }
#if FASTBEE_ENABLE_AUDIO
                micButton.reset(localAudio);
                AudioService::instance().cancel();
#endif
                applied = device.display()->setSleep(true);
#if FASTBEE_JC_V3_APP
                if (applied) Camera::JcStill::presented(snapshot->revision, snapshot->activePageIndex, false);
                Serial.printf("JC_V3_SLEEP_APPLY ok=%u\n", unsigned(applied));
#endif
                if (applied) {
                    sleeping = true;
#if FASTBEE_SCREEN_DESKTOP_EDIT
                    renderer.editor.interrupt();
#endif
#if FASTBEE_SCREEN_LVGL
                    renderer.pollDesktop(now, true);
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                    localAudio.setVoiceCardVisible(false);
#endif
                    controlSession.reset();
                    confirmationCardId[0] = '\0';
                    gesture = TouchGesture{};
                    updateRuntimeState(true, true,
                        snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                }
            } else if (pendingAction == ScreenSystemAction::BUZZER &&
                       caps.buzzer && !buzzerNeedsOff) {
                // Clear a stale latch before starting or extending the pulse.
                if (device.display()->setBuzzer(false))
                    applied = device.display()->setBuzzer(true);
                buzzerNeedsOff = true;
                buzzerOffAtMs = applied ? now + BUZZER_PULSE_MS : now;
                buzzerOffFailureLoggedAtMs = 0;
                lastInteractionMs = now;
            }
            if (!applied) {
                LOG_WARNINGF("ScreenRuntime: system action %u could not be applied",
                             static_cast<unsigned>(pendingAction));
            }
        }
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
        const auto isolationPhase = isolation.phase(now);
        const bool isolationPhaseFrame = isolation.needsPhaseFrame(isolationPhase);
        if (announcedIsolationPhase != static_cast<int>(isolationPhase)) {
            announcedIsolationPhase = static_cast<int>(isolationPhase);
            const char* title = ScreenWorkerIsolation::title(isolationPhase);
            LOG_INFOF("[SCRISO] %s elapsed=%lums",
                title ? title : "NORMAL: title and touch restored",
                static_cast<unsigned long>(isolation.elapsedMs(now)));
            gesture = TouchGesture{};
            confirmationCardId[0] = '\0';
            lastInteractionMs = now;
            forceRender = true;
        }
#endif
#if FASTBEE_SCREEN_DESKTOP_EDIT
        auto& editor = renderer.editor;
#endif
        ITouchBackend* touch = device.touch();
        TouchPoint point;
#if SCREEN_HAS_ROBOT_HOLD
        const bool canHold = !sleeping && !touchWakePending && !snapshotRetryPending && !renderRetryPending &&
            !renderedFaultFlags && !confirmationCardId[0] && !renderer.navigationOpen() &&
            shownRevision && shownRevision == snapshot->revision && shownPage == snapshot->activePageIndex &&
            !state.refreshRequested.load(std::memory_order_acquire) && touch && touch->ready() &&
#if FASTBEE_SCREEN_DESKTOP_EDIT
            !editor.active() &&
#endif
            !device.touchError().length();
        if (!canHold && robotTouch.active()) {
            robotTouch.cancel();
            renderer.setPressed(nullptr);
            forceRender = true;
        }
        const uint64_t sampledUs = esp_timer_get_time();
#endif
        if (
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
            ScreenWorkerIsolation::allowTouch(isolationPhase) &&
#endif
            touch && touch->ready() && touch->poll(point)) {
#if FASTBEE_JC_V3_APP
            if (firstTouch && point.pressed && !point.cancelled) {
                firstTouch = false;
                Serial.println("JC_V3_TOUCH_CONTACT");
            }
#endif
            lastInteractionMs = now;
            // During recovery the panel may still show the previous page.
            // Consume the entire contact, including a lift after recovery.
            if (!sleeping && (snapshotRetryPending || renderRetryPending) &&
                (point.pressed || gesture.down)) point.cancelled = true;
#if FASTBEE_JC_V3_GB
            // Consume the whole contact before the editor, microphone, hold
            // controls or an ordinary card behind the stop target can see it.
            if (!sleeping && !gesture.down && !gesture.suppressUntilRelease &&
                point.pressed && !point.cancelled && renderer.gbStopHit(point.x, point.y)) {
                Camera::JcStill::gbCancel();
                gesture.suppressUntilRelease = true;
                renderer.setPressed(nullptr);
                forceRender = true;
            }
#endif
#if SCREEN_HAS_ROBOT_HOLD
            // Only an actual, current physical hit on the rendered action
            // button may request this port. Never route its lift as a tap.
            const bool wasDriving = robotTouch.active();
            const bool freshPress = !robotContactDown && !gesture.down && !gesture.suppressUntilRelease;
            robotContactDown = point.pressed || point.cancelled;
            const int holdHit = canHold && point.pressed && !point.cancelled && (wasDriving || freshPress)
                ? renderer.hitTest(*snapshot, point.x, point.y) : -1;
            const auto* holdCard = holdHit >= 0 ? &snapshot->cards[holdHit] : nullptr;
            const bool holdButton = holdCard && holdCard->kind == ScreenCardKind::CONTROL &&
                holdCard->visualType == ScreenVisualType::ACTION && holdCard->interactive &&
                !strcmp(holdCard->controlRef, "robot.hold");
            if (holdButton || wasDriving) {
                const bool held = holdButton && holdCard->requiresConfirmation && !holdCard->pending &&
                    millis() - point.timestampMs <= TOUCH_POLL_MS &&
                    !holdCard->error[0] && robotTouch.pressed({shownRevision, uint8_t(holdHit + 1),
                        holdCard->pageId, holdCard->id, holdCard->title, holdCard->controlRef},
                        sampledUs, !wasDriving);
                if (!held) robotTouch.cancel();
                gesture = TouchGesture{};
                gesture.suppressUntilRelease = point.pressed || point.cancelled;
                controlSession.reset();
                if (held != wasDriving) {
                    renderer.setPressed(held ? holdCard->id : nullptr, point.x, point.y);
                    forceRender = true;
                }
            } else
#endif
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (editor.active() && !sleeping && !gesture.suppressUntilRelease) {
                // Own the whole contact before mic, repeat, slider, swipe and
                // action dispatch. A cancelled sample can never commit a drop.
                const int hit = renderer.editHit(*snapshot, point.x, point.y);
                if (!editor.pending() && !editor.conflict() &&
                    !editor.current(snapshot->revision, snapshot->activePageIndex)) editor.invalidate();
                const bool cancel = point.cancelled || renderedFaultFlags || renderRetryPending || snapshotRetryPending ||
                    state.refreshRequested.load(std::memory_order_acquire);
                // All backends report the last sampled point on lift. Include
                // that position even when no new preview frame was due.
                const bool redraw = !cancel && (point.pressed || editor.dragging) &&
                    renderer.dragEdit(*snapshot, point.x, point.y, hit, now);
                if (editor.input(point.pressed, hit, cancel, point.x, point.y, now)) {
                    const AppSwap move{editor.revision, static_cast<uint8_t>(editor.page),
                        static_cast<uint8_t>(editor.source), editor.positioned ? AppSwap::PLACE : static_cast<uint8_t>(editor.target),
                        editor.x, editor.y};
                    String reason;
                    if (!ScreenPanelManager::instance().queueSetting("", 0, reason, &move))
                        editor.result = EditResult::Failed;
                }
                if (cancel) gesture.suppressUntilRelease = point.pressed || point.cancelled;
                if (cancel || redraw || !point.pressed) forceRender = true;
            } else
#endif
            {
#if FASTBEE_ENABLE_AUDIO
            // Consume this contact here, before normal taps, swipes and actions.
            // A microphone permission is never granted by a queued system action.
#if FASTBEE_ENABLE_VOICE_CHAT
            // A rejected press stops owning the button immediately. Keep
            // wake listening off until the driver reports an actual lift.
            const bool firstContact = point.pressed && !voiceTouchDown;
            voiceTouchDown = point.pressed || point.cancelled;
            if (point.cancelled || (firstContact && !gesture.down)) {
                if (wakeRevision && point.pressed) gesture.suppressUntilRelease = true;
                const bool stopListening = renderer.handsFreeActive() || wakeRevision;
                wakeRevision = 0;
                localAudio.cancelHandsFree();
                if (stopListening) {
                    handsAt = now;
                    handsNotice = "已取消收音，松开后再按";
                    gesture.suppressUntilRelease = true;
                    forceRender = true;
                }
            }
#endif
            const int audioHit = sleeping || point.cancelled || confirmationCardId[0] ||
                gesture.suppressUntilRelease || renderer.navigationOpen() ? -1 :
                renderer.hitTest(*snapshot, point.x, point.y);
#if FASTBEE_ENABLE_VOICE_CHAT
            if (firstContact && !gesture.down && !renderRetryPending && audioHit >= 0 &&
                !strcmp(snapshot->cards[audioHit].systemActionId, "voice-chat")) {
                const auto bounds = renderer.cardBounds(*snapshot, snapshot->cards[audioHit]);
                const bool stop = renderer.voiceCanStop() &&
                    renderer.actionHitTest(*snapshot, snapshot->cards[audioHit], point.x, point.y);
                if (stop || renderer.voiceAnswerTap(bounds, point.x, point.y)) {
                    if (stop) localAudio.stopPlayback();
                    gesture.suppressUntilRelease = true;
                    forceRender = true;
                }
            }
#endif
            const bool onMic = !gesture.suppressUntilRelease && audioHit >= 0 &&
                snapshot->cards[audioHit].kind == ScreenCardKind::SYSTEM &&
#if FASTBEE_JC_V3_APP
                !localAudio.cameraReserved() &&
#endif
                (!strcmp(snapshot->cards[audioHit].systemActionId, "local-audio")
#if FASTBEE_ENABLE_VOICE_CHAT
                 || !strcmp(snapshot->cards[audioHit].systemActionId, "voice-chat")
#endif
                ) &&
                renderer.actionHitTest(*snapshot, snapshot->cards[audioHit], point.x, point.y);
            const bool startMic = !gesture.down && point.pressed && onMic;
#if FASTBEE_ENABLE_VOICE_CHAT
            // Keep microphone consent separate from both the record gesture
            // and the server's one-shot action ticket. Only a new, continuous
            // hold started after the explanation was displayed may opt in.
            const int handsHit = onMic && !strcmp(snapshot->cards[audioHit].systemActionId, "voice-chat")
                ? renderer.handsFreeChoice(renderer.cardBounds(*snapshot, snapshot->cards[audioHit]), point.x, point.y) : 0;
            if (gesture.handsChoice || (!gesture.down && !gesture.suppressUntilRelease &&
                                        point.pressed && (handsHit || handsRevision))) {
                if (!gesture.down) {
                    gesture.down = true;
                    gesture.handsChoice = handsHit ? handsHit : -1;
                    gesture.lastHandsContact = now;
                    if (handsHit == 2 && (!handsDisplayed || !handsRevision || now - handsAt < 300U))
                        gesture.tapCancelled = true;
                    gesture.tapTarget = audioHit;
                    gesture.startedMs = now;
                    gesture.startX = point.x;
                    gesture.startY = point.y;
                    gesture.revision = snapshot->revision;
                    gesture.pageIndex = snapshot->activePageIndex;
                    if (handsHit) renderer.setPressed(snapshot->cards[audioHit].id, point.x, point.y);
                    forceRender = true;
                }
                if (handsHit != gesture.handsChoice || gesture.tapTarget != audioHit ||
                    gesture.revision != snapshot->revision || gesture.pageIndex != snapshot->activePageIndex ||
                    abs(int(point.x) - gesture.startX) > TAP_MOVE_PX || abs(int(point.y) - gesture.startY) > TAP_MOVE_PX ||
                    now - gesture.startedMs > (gesture.handsChoice == 2 ? 5000U : TAP_MAX_MS) ||
                    (gesture.handsChoice == 2 && now - gesture.lastHandsContact >= 500U) ||
                    renderRetryPending || renderer.voiceChoiceTicket() ||
                    state.refreshRequested.load(std::memory_order_acquire))
                    gesture.tapCancelled = true;
                gesture.lastHandsContact = now;
                if (point.cancelled || !point.pressed) {
                    const uint32_t heldMs = now - gesture.startedMs;
                    const bool confirm = handsRevision && handsDisplayed && handsRevision == snapshot->revision &&
                        handsPage == snapshot->activePageIndex && now - handsAt < 15000U;
                    handsRevision = 0;
                    handsDisplayed = false;
                    handsNotice = nullptr;
                    if (!point.cancelled && !gesture.tapCancelled) {
                        const auto wake = localAudio.wakeStatus();
                        handsAt = now;
                        if (handsHit == 3 && wake.enabled && !wake.handsFree) {
                            handsRevision = snapshot->revision;
                            handsPage = snapshot->activePageIndex;
                        } else if (handsHit == 2 && confirm && heldMs < 2000U) {
                            handsNotice = "未开启，请按住确认键2秒";
                        } else if (wake.enabled && ((handsHit == 2 && confirm && !wake.handsFree && heldMs >= 2000U) ||
                                                   (handsHit == 4 && wake.handsFree))) {
                            const bool enable = handsHit == 2;
                            if (!localAudio.setWakeHandsFree(enable, heldMs)) handsNotice = "设置失败，请刷新状态";
                            else handsNotice = enable ? "免提已开启，请说唤醒词" : "免提已关闭";
                        }
                    }
                    renderer.setPressed(nullptr);
                    gesture = TouchGesture{};
                    gesture.suppressUntilRelease = point.cancelled;
                    forceRender = true;
                }
            } else
#endif
            if (micButton.down() || startMic) {
#if FASTBEE_ENABLE_VOICE_CHAT
                const uint32_t ticket = renderer.voiceChoiceTicket();
                const int choice = ticket && ticket == displayedTicket && onMic &&
                    voiceTurnRevision == snapshot->revision && voiceTurnPage == snapshot->activePageIndex &&
                    !strcmp(snapshot->cards[audioHit].systemActionId, "voice-chat")
                    ? renderer.voiceChoice(renderer.cardBounds(*snapshot, snapshot->cards[audioHit]), point.x, point.y) : 0;
#endif
                if (startMic) {
                    gesture.down = true;
                    gesture.revision = snapshot->revision;
                    gesture.pageIndex = snapshot->activePageIndex;
#if FASTBEE_ENABLE_VOICE_CHAT
                    if (choice) micButton.pressChoice(localAudio, audioHit, now, choice, ticket);
                    else if (!strcmp(snapshot->cards[audioHit].systemActionId, "voice-chat")) {
                        if (!ticket && !renderRetryPending && micButton.pressVoice(localAudio, audioHit, now)) {
                            voiceTurnRevision = snapshot->revision;
                            voiceTurnPage = snapshot->activePageIndex;
                            handsNotice = nullptr;
                        } else if (!ticket) {
                            handsAt = now;
                            handsNotice = "未开始录音，松开后重按";
                        }
                    }
                    else
#endif
                    micButton.press(localAudio, audioHit, now);
                    renderer.setPressed(snapshot->cards[audioHit].id, point.x, point.y);
                    forceRender = true;
                }
                const bool valid = onMic && gesture.revision == snapshot->revision &&
                    gesture.pageIndex == snapshot->activePageIndex &&
                    !state.refreshRequested.load(std::memory_order_acquire);
                const bool handled = micButton.update(localAudio, valid ? audioHit : -1, point.pressed, now
#if FASTBEE_ENABLE_VOICE_CHAT
                    , choice
#endif
                );
                // Dispatch an admitted capture before repainting the pressed
                // card. The codec and network still run only on the worker.
                if (startMic && valid && handled && localAudio.capturing()) localAudio.poll();
#if FASTBEE_ENABLE_VOICE_CHAT
                if (handled && valid && !point.pressed && choice == 2) {
                    if (!point.cancelled && !renderRetryPending && !sleeping && !device.touchError().length() &&
                        device.touch() && device.touch()->ready()) executeVoice(ticket);
                    else localAudio.finishVoiceChoice(ticket, false);
                }
#endif
                if (!handled || !point.pressed) {
                    renderer.setPressed(nullptr);
                    gesture = TouchGesture{};
                    gesture.suppressUntilRelease = point.pressed || point.cancelled;
                    forceRender = true;
                }
            } else
#endif
            if (point.cancelled) {
#if FASTBEE_ENABLE_AUDIO
                micButton.reset(localAudio);
#endif
                gesture = TouchGesture{};
                gesture.suppressUntilRelease = true;
                touchWakeContactDown = false;
                touchWakePending = false;
                renderer.setPressed(nullptr);
                confirmationCardId[0] = '\0';
                controlSession.reset();
                forceRender = true;
            } else if (sleeping) {
                if (point.pressed && !touchWakeContactDown && !touchWakePending) {
                    touchWakePending = true;
                    touchWakeAttempts = 0;
                    touchWakeNextAttemptMs = now;
                    LOGGER.infof("ScreenRuntime: touch wake requested x=%u y=%u", point.x, point.y);
                }
                touchWakeContactDown = point.pressed;
            } else if (gesture.suppressUntilRelease) {
                if (!point.pressed) gesture.suppressUntilRelease = false;
            } else if (point.pressed) {
                if (!gesture.down) {
#if FASTBEE_ENABLE_AUDIO
                    if (localAudio.micPermitRemainingMs()) micButton.reset(localAudio);
#endif
                    gesture.down = true;
                    gesture.startX = point.x;
                    gesture.startY = point.y;
                    gesture.startedMs = now;
                    gesture.revision = snapshot->revision;
                    gesture.pageIndex = snapshot->activePageIndex;
                    gesture.tapTarget = renderer.tapTarget(*snapshot, point.x, point.y, confirmationCardId);
                    gesture.confirmationDisplayed = confirmationDisplayed;
                    const int hit = confirmationCardId[0] ? -1 : renderer.hitTest(*snapshot, point.x, point.y);
                    renderer.setPressed(hit >= 0 ? snapshot->cards[hit].id : nullptr, point.x, point.y);
                    if (hit >= 0) forceRender = true;
                    if (hit >= 0 && snapshot->cards[hit].visualType == ScreenVisualType::SLIDER &&
                        renderer.actionHitTest(*snapshot, snapshot->cards[hit], point.x, point.y)) {
                        const auto& card = snapshot->cards[hit];
                        const auto bounds = renderer.cardBounds(*snapshot, card);
                        if (!strcmp(card.systemActionId, "volume") ||
                            (screenBrightnessAdjustable(device.display()->capabilities()) &&
                             point.y >= bounds.y + bounds.h - 48)) gesture.slider = hit;
                    }
                    // Arm auto-repeat only for the two ± style controls. The
                    // first tick fires REPEAT_START_MS after the press; every
                    // stop path below resets the whole gesture, so an armed
                    // repeat can never outlive its contact.
                    if (hit >= 0 && !confirmationCardId[0] && gesture.slider < 0) {
                        auto& card = snapshot->cards[hit];
                        if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
                            const ScreenMotorLayout motorLayout{renderer.cardBounds(*snapshot, card)};
                            if (card.controlRef[0] && motorLayout.valid()) {
                                for (unsigned row = 0; row < 2 && gesture.repeatCard < 0; ++row) {
                                    for (unsigned col = 0; col < 2; ++col) {
                                        if (!screenRectContains(motorLayout.adjust(row, col), point.x, point.y)) continue;
                                        gesture.repeatCard = hit;
                                        gesture.repeatRow = row;
                                        gesture.repeatCol = col;
                                    }
                                }
                            }
                        } else if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
                            const NumericControlHit numericHit = renderer.numericControlHitTest(
                                *snapshot, card, point.x, point.y);
                            if (numericHit == NumericControlHit::DECREMENT ||
                                numericHit == NumericControlHit::INCREMENT) {
                                gesture.repeatCard = hit;
                                gesture.repeatCol = numericHit == NumericControlHit::INCREMENT ? 1 : 0;
                            }
                        }
                        if (gesture.repeatCard >= 0) gesture.repeatNextMs = now + REPEAT_START_MS;
                    }
                }
                gesture.lastX = point.x;
                gesture.lastY = point.y;
                if (!gesture.tapCancelled &&
                    (abs(static_cast<int>(point.x) - gesture.startX) > TAP_MOVE_PX ||
                     abs(static_cast<int>(point.y) - gesture.startY) > TAP_MOVE_PX ||
                     renderer.tapTarget(*snapshot, point.x, point.y, confirmationCardId) != gesture.tapTarget)) {
                    gesture.tapCancelled = true;
                    renderer.setPressed(nullptr);
                    forceRender = true;
                }
#if FASTBEE_SCREEN_DESKTOP_EDIT
                if (!gesture.tapCancelled && gesture.slider < 0 && gesture.repeatCard < 0 &&
                    !confirmationCardId[0] && !renderRetryPending && !renderedFaultFlags &&
                    gesture.revision == snapshot->revision && gesture.pageIndex == snapshot->activePageIndex &&
                    now - gesture.startedMs >= DesktopEditor::HOLD_MS &&
                    !state.refreshRequested.load(std::memory_order_acquire)) {
                    const int icon = renderer.editHit(*snapshot, gesture.startX, gesture.startY);
                    if (icon >= 0 && renderer.editHit(*snapshot, point.x, point.y) == icon) {
                        editor.begin(snapshot->revision, snapshot->activePageIndex, icon, point.x, point.y);
                        editor.lastDraw = now;
                        renderer.setPressed(nullptr);
                        gesture = TouchGesture{};
                        controlSession.reset();
#if FASTBEE_ENABLE_VOICE_CHAT
                        voiceTouchDown = false;
#endif
                        touchFeedback(now);
                        forceRender = true;
                    }
                }
#endif
                // Auto-repeat ticks mirror the single-tap ± logic. A repeat
                // never fires across a cancelled/invalidated gesture or a
                // pending layout refresh, and one tick per poll keeps the
                // 20ms cadence bounded. Wrap-safe signed deadline compare
                // matches the buzzer deadline pattern above.
                if (gesture.repeatCard >= 0 && !gesture.tapCancelled &&
                    gesture.revision == snapshot->revision &&
                    gesture.pageIndex == snapshot->activePageIndex &&
                    !state.refreshRequested.load(std::memory_order_acquire) &&
                    static_cast<int32_t>(now - gesture.repeatNextMs) >= 0) {
                    gesture.repeatNextMs += REPEAT_INTERVAL_MS;
                    gesture.repeated = true;
                    auto& card = snapshot->cards[gesture.repeatCard];
                    const int multiplier =
                        now - gesture.startedMs > REPEAT_FAST_AFTER_MS ? REPEAT_FAST_MULTIPLIER : 1;
                    if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
                        if (card.controlRef[0] && !card.pending) {
                            uint16_t& value = gesture.repeatRow ? card.motorPulseInput : card.motorSpeedInput;
                            bool& dirty = gesture.repeatRow ? card.motorPulseDirty : card.motorSpeedDirty;
                            const int step = static_cast<int>(gesture.repeatRow ? card.motorPulseStep : card.motorSpeedStep) * multiplier;
                            value = std::max(0, std::min(65535, static_cast<int>(value) + (gesture.repeatCol ? step : -step)));
                            dirty = true; card.error[0] = '\0'; card.motorUiFeedback[0] = '\0';
                            controlSession.used(card.controlRef, now);
                            forceRender = true;
                        }
                    } else if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
                        const double direction = gesture.repeatCol ? 1.0 : -1.0;
                        const double next = std::max<double>(card.rangeMin,
                            std::min<double>(card.rangeMax,
                                static_cast<double>(card.numericValue) +
                                direction * card.numericStep * multiplier));
                        const double scale = std::pow(10.0, card.precision);
                        card.numericValue = static_cast<float>(std::round(next * scale) / scale);
                        forceRender = true;
                    }
                }
                if (gesture.slider >= 0 && now - gesture.sliderUpdatedMs >= 100U) {
                    applySlider(point.x, false);
                    gesture.sliderUpdatedMs = now;
                }
            } else if (gesture.down) {
                const int dx = static_cast<int>(gesture.lastX) - gesture.startX;
                const int dy = static_cast<int>(gesture.lastY) - gesture.startY;
                const uint32_t duration = now - gesture.startedMs;
                const int swipeThreshold = std::max<int>(
                    MIN_SWIPE_PX, renderer.width() / 7);
                if (gesture.slider >= 0) {
                    applySlider(gesture.lastX, true);
#if FASTBEE_SCREEN_DESKTOP_EDIT
                } else if (!confirmationCardId[0] && duration >= DesktopEditor::HOLD_MS &&
                           renderer.editHit(*snapshot, gesture.startX, gesture.startY) >= 0) {
                    // A missed hold sample or movement before the hold was
                    // recognised must not open the app or swipe to another page.
#endif
                } else if (!state.refreshRequested.load(std::memory_order_acquire) &&
                           gesture.revision == snapshot->revision && gesture.pageIndex == snapshot->activePageIndex &&
                           abs(dx) >= swipeThreshold && abs(dx) > abs(dy) * 3 / 2) {
                    renderer.closeNavigation();
                    if (!confirmationCardId[0]) changePage(*snapshot, dx < 0 ? 1 : -1);
                    confirmationCardId[0] = '\0';
                } else if (!gesture.tapCancelled && !gesture.repeated && gesture.tapTarget &&
                           !state.refreshRequested.load(std::memory_order_acquire) &&
                           gesture.revision == snapshot->revision && gesture.pageIndex == snapshot->activePageIndex &&
                           renderer.tapTarget(*snapshot, gesture.lastX, gesture.lastY, confirmationCardId) == gesture.tapTarget &&
                           abs(dx) <= TAP_MOVE_PX && abs(dy) <= TAP_MOVE_PX && duration <= TAP_MAX_MS) {
                    if (confirmationCardId[0] || renderer.feedbackHitTest(*snapshot, gesture.lastX, gesture.lastY)) touchFeedback(now);
                    handleTap(renderer, *snapshot, gesture.lastX, gesture.lastY,
                              confirmationCardId, sizeof(confirmationCardId), &controlSession, now,
                              gesture.confirmationDisplayed && confirmationDisplayed);
                    confirmationDisplayed = false;
                }
                renderer.setPressed(nullptr);
                gesture = TouchGesture{};
                forceRender = true;
                state.refreshRequested.store(true, std::memory_order_release);
            }
            }  // normal contacts outside the desktop editor
        }

#if FASTBEE_SCREEN_DESKTOP_EDIT
        // Poll first. A finger landing on the still-visible Save button
        // during completion must never press the navigation tab behind it.
        if (editor.pending()) {
            const auto result = ScreenPanelManager::instance().editResult();
            if (result == EditResult::Saved) {
                if (snapshot->revision != editor.revision) {
                    gesture.suppressUntilRelease |= editor.down;
                    editor = DesktopEditor{};
                    forceRender = true;
                }
            } else if (result != EditResult::Pending) {
                editor.result = result;
                editor.presented = false;
                forceRender = true;
            }
        }
#endif

        // Retry a touch wake after a short tap has already ended. A held
        // contact cannot restart the bounded budget after a permanent failure.
        if (touchWakePending && sleeping &&
            static_cast<int32_t>(now - touchWakeNextAttemptMs) >= 0) {
            ++touchWakeAttempts;
            const bool brightnessSet = device.display()->setBrightness(
                brightnessOverridden ? appliedBrightness : snapshot->brightnessPercent);
            if (brightnessSet && device.display()->setSleep(false)) {
                sleeping = false;
                touchWakePending = false;
                controlSession.reset();
                confirmationCardId[0] = '\0';
                gesture = TouchGesture{};
                gesture.suppressUntilRelease = touchWakeContactDown;
                lastInteractionMs = now;
                renderer.invalidate();
                updateRuntimeState(true, false,
                                   snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                forceRender = true;
                LOGGER.infof("ScreenRuntime: touch wake applied attempt=%u", touchWakeAttempts);
            } else {
                touchWakePending = touchWakeAttempts < 3;
                touchWakeNextAttemptMs = now + 100U;
                LOG_WARNINGF("ScreenRuntime: touch wake failed stage=%s attempt=%u retry=%u",
                             brightnessSet ? "backlight-on" : "brightness",
                             touchWakeAttempts, touchWakePending ? 1U : 0U);
            }
        }
        if (!sleeping) {
            touchWakePending = false;
            touchWakeContactDown = false;
        }

        const bool requestedRefresh = state.refreshRequested.exchange(
            false, std::memory_order_acq_rel);
#if FASTBEE_ENABLE_AUDIO
        if (requestedRefresh && micButton.down()) micButton.reset(localAudio);
#if FASTBEE_ENABLE_VOICE_CHAT
        // Keep the captured card and its hit area stable while the worker
        // switches from authorizing a turn to actually recording.
        if ((micButton.down() || renderer.handsFreeActive()) && now - lastVoiceCheck >= 20U) {
            lastVoiceCheck = now;
            if (renderer.updateVoice(localAudio)) forceRender = true;
        }
        // Do not make a speaker wait for the next 500 ms panel refresh
        // after the local acknowledgement finishes.
        if (!gesture.down && localAudio.wakePending() && now - lastVoiceCheck >= 40U) {
            lastVoiceCheck = now;
            forceRender = true;
        }
        if (handsRevision && (requestedRefresh || sleeping || now - handsAt >= 15000U ||
            handsRevision != snapshot->revision || handsPage != snapshot->activePageIndex)) {
            handsRevision = 0;
            handsDisplayed = false;
            forceRender = true;
        }
#endif
#endif
        if (requestedRefresh && gesture.down && (gesture.slider < 0 ||
            !strcmp(snapshot->cards[gesture.slider].systemActionId, "volume"))) {
            // Release snapshot ownership immediately after a saved layout.
            // Consuming the remaining contact must never dispatch its old target.
            gesture = TouchGesture{};
            gesture.suppressUntilRelease = true;
            renderer.setPressed(nullptr);
            confirmationCardId[0] = '\0';
            controlSession.reset();
            forceRender = true;
        }
#if FASTBEE_SCREEN_LVGL
        if (renderer.pollDesktop(now, sleeping)) {
            updateRuntimeState(true, sleeping, snapshotBytes + renderer.bufferBytes() + framebufferBytes);
            forceRender = true;
        }
#endif
#if FASTBEE_JC_V3_GB
        if (!sleeping && renderer.updateGbIndicator(now, gesture.down || gesture.suppressUntilRelease))
            forceRender = true;
#endif
        // Keep periodic and requested snapshots alive for revision wakes.
        if (sleeping) forceRender = false;
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
        const bool cached = gesture.down;
        if (isolation.allowSnapshot(isolationPhase) &&
            (isolationPhaseFrame || requestedRefresh || now - lastSnapshotMs >= snapshotIntervalMs(*snapshot))) {
#else
        bool animationDue = false;
#if FASTBEE_SCREEN_LVGL
        animationDue = !sleeping && !gesture.down && !renderRetryPending && renderer.animationDue(now);
#endif
        const auto refresh = nextRefresh(*snapshot, now - lastSnapshotMs, gesture.down,
            requestedRefresh, forceRender, snapshotRetryPending,
            !renderRetryPending || now - lastRenderAttemptMs >= 250U, animationDue, renderer.editing());
        const bool cached = refresh == ScreenRefresh::Cached;
        if (refresh != ScreenRefresh::None) {
            if (animationDue) forceRender = true;
#endif
            // A failed refresh keeps the last good screen and retries at the
            // same bounded interval, rather than parsing at the touch rate.
            if (!cached) lastSnapshotMs = now;
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
            const int64_t snapshotStarted = esp_timer_get_time();
#endif
            // Draw the captured button immediately; background status reads and
            // snapshot replacement must not compete with an ongoing gesture.
            const bool captured = cached || ScreenPanelManager::instance().getActiveSnapshot(
                *snapshot, snapshotCache);
            if (!cached) snapshotRetryPending = !captured;
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
            const uint32_t snapshotElapsed = static_cast<uint32_t>(
                esp_timer_get_time() - snapshotStarted);
            if (!cached) {
                ++snapshotCount;
                snapshotMicros += snapshotElapsed;
                snapshotMaxMicros = std::max(snapshotMaxMicros, snapshotElapsed);
            }
#endif
            if (captured) {
#if FASTBEE_SCREEN_DESKTOP_EDIT
                if (editor.active() && !editor.pending() && !editor.conflict() &&
                    !editor.current(snapshot->revision, snapshot->activePageIndex)) {
                    editor.invalidate();
                    forceRender = true;
                }
#endif
                snapshotBytes = sizeof(ScreenPanelSnapshot) + snapshot->storage.bytes;
                if (controlSessionPage != snapshot->activePageIndex || controlSessionRevision != snapshot->revision) {
                    controlSessionPage = snapshot->activePageIndex;
                    controlSession.reset();
                    confirmationCardId[0] = '\0';
                    confirmationDisplayed = false;
                    renderer.setPressed(nullptr);
                    renderer.closeNavigation();
                    forceRender = true;
                }
                if (controlSessionRevision != snapshot->revision) {
                    controlSessionRevision = snapshot->revision;
                    renderer.invalidate();
                    lastInteractionMs = now;
                    appliedBrightness = 255;
                    forceRender = true;
                    // A saved layout should be visible without a reboot or a
                    // second save; the wake contact may not operate its controls.
                    if (sleeping && device.display()->setBrightness(snapshot->brightnessPercent) &&
                        device.display()->setSleep(false)) {
                        sleeping = false;
                        gesture = TouchGesture{};
                        gesture.suppressUntilRelease = true;
                        updateRuntimeState(true, false,
                            snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                    }
                }
                const auto visible = visibleCards(*snapshot);
                if (!sleeping && !cached && now - lastMotorReadMs >= 5000U) {
                    lastMotorReadMs = now;
                    for (size_t i = visible.first; i < visible.end; ++i) {
                        const auto& card = snapshot->cards[i];
                        if (card.visualType != ScreenVisualType::MOTOR_CONTROL || !card.controlRef[0] || card.pending) continue;
                        uint32_t operation; String readError;
                        MotorControlService::instance().submit(String(card.controlRef), "readStatus", 0, "", operation, readError);
                    }
                }
#if FASTBEE_ENABLE_VOICE_CHAT
                bool voiceVisible = false;
                if (voiceTurnRevision && (voiceTurnRevision != snapshot->revision ||
                    voiceTurnPage != snapshot->activePageIndex || sleeping ||
                    renderer.navigationOpen() || confirmationCardId[0])) invalidateTurn();
#endif
                if (brightnessOverridden && snapshot->revision != brightnessOverrideRevision)
                    brightnessOverridden = false;
                for (size_t cardIndex = visible.first; cardIndex < visible.end; ++cardIndex) {
                    auto& card = snapshot->cards[cardIndex];
                    screenExpireMotorFeedback(card, now);
                    if (card.kind == ScreenCardKind::SYSTEM) {
                        const auto caps = device.display()->capabilities();
                        const bool feedback = !strcmp(card.systemActionId, "touch-beep");
                        bool noBuzzer = feedback && !caps.buzzer;
                        const char* toneError = "当前设备不支持提示音";
#if FASTBEE_ENABLE_AUDIO
                        noBuzzer = noBuzzer && !localAudio.acceptsTones();
                        if (noBuzzer) toneError = !localAudio.enabled() ? "请先启用音频" :
                            localAudio.muted() || !localAudio.volume() ? "请取消静音并调高音量" : "音频暂不可用";
                        if (!strcmp(card.systemActionId, "local-audio")) {
                            strlcpy(card.title, "本地录放，不上传", sizeof(card.title));
                            strlcpy(card.value, LocalAudioButton::label(localAudio), sizeof(card.value));
#if FASTBEE_JC_V3_APP
                            if (localAudio.cameraReserved()) strlcpy(card.value, "请先停止相机", sizeof(card.value));
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                            const auto wake = localAudio.wakeStatus();
                            if (wake.remainingMs)
                                snprintf(card.title, sizeof(card.title), "%s%s %u/3",
                                         !strcmp(wake.state, "retry") ? "重录" : "录入", wake.word, unsigned(wake.count));
#endif
                        }
#if FASTBEE_ENABLE_VOICE_CHAT
                        if (!strcmp(card.systemActionId, "voice-chat") && snapshot->activePageIndex < snapshot->pageCount &&
                            !strcmp(card.pageId, snapshot->pages[snapshot->activePageIndex].id)) {
                            if (!voiceVisible) {
                                if (renderer.updateVoice(localAudio)) forceRender = true;
                                if (!voiceTurnRevision && renderer.voiceChoiceTicket()) {
                                    localAudio.finishVoiceChoice(renderer.voiceChoiceTicket(), false);
                                    renderer.updateVoice(localAudio);
                                    forceRender = true;
                                } else if (const uint32_t ticket = renderer.voiceChoiceTicket()) {
                                    VoiceLocalAction action;
                                    if (voiceTurnRevision == snapshot->revision && voiceTurnPage == snapshot->activePageIndex &&
                                        !sleeping && !gesture.down && !renderRetryPending &&
                                        !state.refreshRequested.load(std::memory_order_acquire) &&
                                        device.touch() && device.touch()->ready() && !device.touchError().length() &&
                                        localAudio.peekVoiceChoice(ticket, action)) {
                                        if (action.control() && ticket != voiceControl.ticket) {
                                            const char* failure = voiceControl.resolve(action, *snapshot);
                                            char prompt[256]{}, question[96]{};
                                            action.describe(question, sizeof(question));
                                            snprintf(prompt, sizeof(prompt), "%s\n%s %u 秒内免确认", question,
                                                     action.motor() ? "正反转和停止" : "同一设备",
                                                     unsigned(snapshot->controlConfirmIdleSeconds));
                                            voiceControl.ticket = ticket;
                                            if (localAudio.prepareVoiceControl(ticket, failure ? nullptr : voiceControl.binding,
                                                    snapshot->revision, voiceControl.epoch, snapshot->controlConfirmIdleSeconds,
                                                    failure ? failure : prompt)) executeVoice(ticket);
                                        } else if (!action.control() && localAudio.takeImmediateVoiceChoice(ticket, action)) {
                                            char response[256]{};
                                            if (action.kind == VoiceLocalAction::Brightness) {
                                                if (appliedBrightness <= 100 && screenBrightnessAdjustable(device.display()->capabilities()))
                                                    snprintf(response, sizeof(response), "当前亮度 %u%%", unsigned(appliedBrightness));
                                                else strlcpy(response, "亮度暂不可用", sizeof(response));
                                            } else if (action.immediate()) applyLocalVoiceChoice(action, *snapshot, localAudio, response);
                                            localAudio.reportVoiceChoice(ticket, response);
                                        }
                                        if (renderer.updateVoice(localAudio)) forceRender = true;
                                    }
                                }
                                if (renderer.needsVoiceAddress()) {
                                    char address[16]{};
                                    if (WiFi.status() == WL_CONNECTED) {
                                        const IPAddress ip = WiFi.localIP();
                                        if (ip[0]) snprintf(address, sizeof(address), "%d.%d.%d.%d",
                                                            ip[0], ip[1], ip[2], ip[3]);
                                    }
                                    if (renderer.updateVoiceAddress(address)) forceRender = true;
                                }
                            }
                            voiceVisible = true;
                            if (!card.title[0]) strlcpy(card.title, "AI 语音", sizeof(card.title));
                            const auto wake = localAudio.wakeStatus();
                            if (!wake.enabled || wake.handsFree || renderer.voiceBusy() || renderer.navigationOpen())
                                handsRevision = 0;
                            if (handsNotice && (renderer.voiceBusy() || now - handsAt >= 3500U)) handsNotice = nullptr;
                            if (renderer.updateHandsFree(wake.enabled, wake.handsFree, handsRevision != 0,
                                                         wake.word, handsNotice)) forceRender = true;
                            if (!strcmp(wake.state, "listening"))
                                snprintf(card.title, sizeof(card.title), "唤醒词 %s", wake.word);
                            else if (!strcmp(wake.state, "awake"))
                                strlcpy(card.title, wake.handsFree ? "正在准备收音" : "已唤醒，可开启免提", sizeof(card.title));
                            localAudio.voiceLabel(card.value, sizeof(card.value));
                        }
#endif
#endif
                        const bool sleepControl = !strcmp(card.systemActionId, "sleep") || !strcmp(card.systemActionId, "sleep-time");
                        const bool noWake = sleepControl && (!caps.sleep || !device.touch() || !device.touch()->ready());
                        // The cached snapshot restores dynamic values but only rebuilds
                        // interactive on a revision change. Refresh availability both ways.
                        if (feedback || sleepControl) card.interactive = !noBuzzer && !noWake;
                        if (noBuzzer || noWake) {
                            strlcpy(card.error, noBuzzer ? toneError : "当前设备不支持触摸唤醒", sizeof(card.error));
                        }
                    }
                    if (card.visualType == ScreenVisualType::SLIDER) {
                        if (!strcmp(card.systemActionId, "brightness")) {
                            card.numericValue = brightnessOverridden ? appliedBrightness : snapshot->brightnessPercent;
                            card.interactive = screenBrightnessAdjustable(device.display()->capabilities());
                            if (!card.interactive) strlcpy(card.error, "仅支持开关背光", sizeof(card.error));
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_AUDIO
                        } else if (!strcmp(card.systemActionId, "volume")) {
                            card.numericValue = localAudio.volume();
                            card.interactive = localAudio.enabled() && strcmp(localAudio.toneState(), "cleanup_pending");
                            if (!card.interactive) strlcpy(card.error, localAudio.enabled() ? "音频暂不可用" : "请先启用音频", sizeof(card.error));
#endif
                        } else {
                            card.interactive = false;
                            strlcpy(card.error, "此功能不可用", sizeof(card.error));
                        }
                    }
                    if (card.visualType == ScreenVisualType::MOTOR_CONTROL && !card.pending && card.motorKnown) {
                        if (card.motorSpeed == card.motorSpeedInput) card.motorSpeedDirty = false;
                        if (card.motorPulse == card.motorPulseInput) card.motorPulseDirty = false;
                        if (card.motorKnown && !card.motorSpeedDirty) card.motorSpeedInput = card.motorSpeed;
                        if (card.motorKnown && !card.motorPulseDirty) card.motorPulseInput = card.motorPulse;
                    }
                }
#if FASTBEE_ENABLE_VOICE_CHAT
                if (!voiceVisible) {
                    if (voiceTurnRevision || renderer.voiceChoiceTicket() || handsRevision || handsNotice) invalidateTurn();
                    renderer.clearVoice();
                }
                if (!gesture.down) localAudio.setVoiceCardVisible(voiceVisible && !sleeping && !renderer.editing() &&
                    !renderer.navigationOpen() && !confirmationCardId[0] && device.touch() && device.touch()->ready() &&
                    !renderRetryPending && !device.touchError().length());
                const int destination = voiceWakePage(*snapshot, renderer);
                const bool wakeEligible = destination >= 0 && !renderer.editing() && !gesture.down && !voiceTouchDown &&
                    !handsRevision && !renderer.navigationOpen() &&
                    !confirmationCardId[0] && !renderRetryPending && device.touch() && device.touch()->ready() &&
                    !device.touchError().length() && !renderer.voiceChoiceTicket() &&
                    !state.refreshRequested.load(std::memory_order_acquire);
                if (wakeRevision && (!wakeEligible || requestedRefresh || !voiceVisible ||
                    wakeRevision != snapshot->revision || wakePage != snapshot->activePageIndex ||
                    destination != wakePage || now - wakeRoutedAt >= 1500U || (sleeping && !touchWakePending))) {
                    localAudio.cancelHandsFree();
                    wakeRevision = 0;
                }
                if (localAudio.serviceWakePage(wakeEligible)) {
                    wakeRevision = snapshot->revision;
                    wakePage = static_cast<uint8_t>(destination);
                    wakeRoutedAt = now;
                    lastInteractionMs = now;
                    if (wakePage != snapshot->activePageIndex) {
                        controlSession.reset();
                        renderer.setPressed(nullptr);
                        if (!ScreenPanelManager::instance().setActivePage(*snapshot, snapshot->pages[wakePage].id)) {
                            wakeRevision = 0;
                            localAudio.cancelHandsFree();
                        } else {
                            renderer.invalidate();
                        }
                    }
                    if (wakeRevision && sleeping && !touchWakePending) {
                        touchWakePending = true;
                        touchWakeContactDown = false;
                        touchWakeNextAttemptMs = now;
                        touchWakeAttempts = 0;
                    }
                    forceRender = true;
                    // Re-read the selected page before painting or accepting speech.
                    if (wakeRevision && wakePage != snapshot->activePageIndex) continue;
                }
                if (renderer.voiceBusy()) lastInteractionMs = now;
#endif
                idleSleepSeconds = snapshot->idleSleepSeconds;
                if (!sleeping && !brightnessOverridden &&
                    appliedBrightness != snapshot->brightnessPercent) {
#if FASTBEE_JC_V3_GB
                    if (!snapshot->brightnessPercent) Camera::JcStill::gbCancel();
#endif
                    if (device.display()->setBrightness(snapshot->brightnessPercent)) {
                        appliedBrightness = snapshot->brightnessPercent;
                    }
                }
#if FASTBEE_BOARD_OSPTEK_4PRO
                // Brightness is global and may change on a page without a slider.
                if (renderer.setPictureBrightness(brightnessOverridden ? appliedBrightness : snapshot->brightnessPercent))
                    forceRender = true;
#endif
                const uint32_t hash = snapshotHash(*snapshot, confirmationCardId);
                // A retry that keeps failing for a while, or a touch stack
                // that lost its controller, is surfaced on screen so the
                // panel cannot be mistaken for "no data".
                const uint8_t faultFlags = static_cast<uint8_t>(
                    (renderRetryPending && now - renderFaultFirstMs > 5000U
                        ? SCREEN_FAULT_RENDER_RETRY : 0) |
                    (device.touchError().length() > 0 ? SCREEN_FAULT_TOUCH : 0));
                if (faultFlags != renderedFaultFlags) forceRender = true;
                // A revision change above can wake us in this same pass. Only
                // submit pixels after wake succeeds, in either worker mode.
                // Leave real transfer failures pending until an awake retry.
                const bool canSubmitFrame = !sleeping &&
                    (!renderRetryPending || now - lastRenderAttemptMs >= 250U);
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
                if (canSubmitFrame && isolation.allowRender(isolationPhase) &&
                    (isolationPhaseFrame || forceRender || hash != previousHash)) {
                    const uint8_t pageIndex = snapshot->pageCount == 0 ? 0 :
                        std::min<uint8_t>(snapshot->activePageIndex, snapshot->pageCount - 1U);
                    ScreenIsolationTitle<sizeof(snapshot->pages[0].title)> isolationTitle(
                        snapshot->pageCount ? snapshot->pages[pageIndex].title : nullptr,
                        ScreenWorkerIsolation::title(isolationPhase));
#else
                if (canSubmitFrame && (forceRender || hash != previousHash)) {
#endif
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
                    const int64_t renderStarted = esp_timer_get_time();
#endif
                    if (!renderer.render(*snapshot, confirmationCardId, error, faultFlags)) {
#if FASTBEE_JC_V3_GB
                        Camera::JcStill::gbCancel();
#endif
                        confirmationDisplayed = false;
#if SCREEN_HAS_ROBOT_HOLD
                        shownRevision = 0;
                        robotTouch.cancel();
#endif
#if FASTBEE_JC_V3_APP
                        Camera::JcStill::presented(snapshot->revision, snapshot->activePageIndex, false);
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                        invalidateTurn();
                        displayedTicket = 0;
                        handsRevision = 0;
                        handsDisplayed = false;
                        wakeRevision = 0;
                        localAudio.serviceWakePage(false);
#endif
                        if (!renderRetryPending) renderFaultFirstMs = now;
                        renderRetryPending = true;
                        lastRenderAttemptMs = millis();
                        LOG_WARNINGF("ScreenRuntime: render failed: %s", error.c_str());
                        updateRuntimeState(true, sleeping,
                            snapshotBytes + renderer.bufferBytes() + framebufferBytes, error);
                    } else {
                        renderRetryPending = false;
#if FASTBEE_SCREEN_DESKTOP_EDIT
                        editor.presented = editor.active() && !faultFlags && !editor.dragging && !editor.pending();
#endif
                        confirmationDisplayed = confirmationCardId[0] && !faultFlags;
#if SCREEN_HAS_ROBOT_HOLD
                        if (shownPage != snapshot->activePageIndex) robotTouch.cancel();
                        shownRevision = faultFlags || confirmationCardId[0] || renderer.navigationOpen()
                            ? 0 : snapshot->revision;
                        shownPage = snapshot->activePageIndex;
#endif
#if FASTBEE_JC_V3_APP
#if FASTBEE_JC_V3_GB
                        if (faultFlags || !touch || !touch->ready() || !appliedBrightness ||
                            appliedBrightness > 100 || state.stopRequested.load(std::memory_order_acquire))
                            Camera::JcStill::gbCancel();
                        else
                            Camera::JcStill::gbPresented(renderer.gbShown());
#endif
                        Camera::JcStill::presented(snapshot->revision, snapshot->activePageIndex,
                            !faultFlags && !renderer.editing() && !renderer.navigationOpen() && !confirmationCardId[0] &&
                            touch && touch->ready() && !state.refreshRequested.load(std::memory_order_acquire) &&
                            !state.stopRequested.load(std::memory_order_acquire));
                        // A completed display transfer can include the touch fault banner.
                        // Preserve the stricter normal-page marker for acceptance.
                        if (!panelDrawn && snapshot->cardCount) {
                            panelDrawn = true;
                            Serial.println("JC_V3_PANEL_DRAWN");
                        }
                        if (firstRender && !faultFlags && snapshot->cardCount) {
                            firstRender = false;
                            Serial.println("JC_V3_RENDERED");
                            if (touch && touch->ready()) {
                                Serial.println("JC_V3_TOUCH_READY");
                                Camera::JcStill::reportIdentity();
                            }
                        }
                        if (firstFrame && !faultFlags && Camera::JcStill::pixels()) {
                            firstFrame = false;
                            Serial.println("JC_V3_FRAME_RENDERED");
                        }
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                        displayedTicket = faultFlags ? 0 : renderer.voiceChoiceTicket();
                        handsDisplayed = !faultFlags && handsRevision && !displayedTicket;
#endif
                        renderFaultFirstMs = 0;
                        renderedFaultFlags = faultFlags;
                        previousHash = hash;
                        ScreenPanelManager::instance().reportRenderedRevision(snapshot->revision);
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
                        isolation.rendered(isolationPhase);
#endif
                        updateRuntimeState(true, sleeping,
                            snapshotBytes + renderer.bufferBytes() + framebufferBytes);
                    }
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
                    const uint32_t renderElapsed = static_cast<uint32_t>(
                        esp_timer_get_time() - renderStarted);
                    ++renderCount;
                    renderMicros += renderElapsed;
                    renderMaxMicros = std::max(renderMaxMicros, renderElapsed);
#endif
                    forceRender = renderRetryPending;
#if FASTBEE_ENABLE_VOICE_CHAT
                    // Only a successful frame on the intended, awake page can
                    // consume this single-use event. AudioService also checks
                    // consent and the original event age under its own lock.
                    if (wakeRevision && !sleeping) {
                        wakeRevision = 0;
                        if (!voiceVisible || faultFlags || renderRetryPending ||
                            state.refreshRequested.load(std::memory_order_acquire) ||
                            state.stopRequested.load(std::memory_order_acquire)) {
                            localAudio.cancelHandsFree();
                        } else if (localAudio.beginHandsFreeCapture()) {
                            handsNotice = nullptr;
                            voiceTurnRevision = snapshot->revision;
                            voiceTurnPage = snapshot->activePageIndex;
                            localAudio.poll();
                            renderer.updateVoice(localAudio);
                            forceRender = true;
                        } else if (!localAudio.wakePending() && localAudio.wakeStatus().handsFree) {
                            handsAt = now;
                            handsNotice = "未开始收音，请重新唤醒";
                            forceRender = true;
                        }
                    }
#endif
                }
            } else {
                // The first successful retry must repaint even if the data hash
                // is unchanged and the optional renderer was just reclaimed.
                forceRender = true;
#if FASTBEE_SCREEN_LVGL
                if (renderer.releaseDesktop(now))
                    updateRuntimeState(true, sleeping, snapshotBytes + renderer.bufferBytes() + framebufferBytes);
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                invalidateTurn();
                localAudio.serviceWakePage(false);
#endif
            }
        }

#if FASTBEE_SCREEN_DESKTOP_EDIT
        if (editor.active() && (snapshotRetryPending || renderRetryPending)) {
            // A failed transfer can fall between press and release without
            // a single touch report during the fault. Disarm the old press.
            gesture.suppressUntilRelease |= editor.down;
            editor.input(false, DesktopEditor::NO_ICON, true);
            editor.presented = false;
        }
#endif

        // A panel without touch has no local wake source. Keep it visible
        // instead of allowing the default idle timeout to black it permanently.
        const bool canWakeLocally = device.touch() && device.touch()->ready();
#if FASTBEE_JC_V3_APP
        // Rate-limited screen task state for a host attached after startup.
        if (now - lastPanelReportMs >= 30000U) {
            lastPanelReportMs = now;
            Serial.printf("JC_V3_PANEL drawn=%u sleep=%u touch=%u retry=%u stack=%u\n",
                          unsigned(panelDrawn), unsigned(sleeping), unsigned(canWakeLocally),
                          unsigned(renderRetryPending), unsigned(uxTaskGetStackHighWaterMark(nullptr)));
        }
#endif
        if (
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
            ScreenWorkerIsolation::allowTouch(isolationPhase) &&
#endif
#if FASTBEE_JC_V3_APP
            // A responding controller alone does not prove the user can
            // wake this panel. Keep the first page visible until a contact.
            !firstTouch &&
#endif
#if FASTBEE_JC_V3_GB
            !Camera::JcStill::gbActive() &&
#endif
            canWakeLocally && !sleeping && idleSleepSeconds > 0 &&
            now - lastInteractionMs >= idleSleepSeconds * 1000UL) {
#if FASTBEE_ENABLE_AUDIO
            micButton.reset(localAudio);
            AudioService::instance().cancel();
#endif
            if (device.display()->setSleep(true)) {
                sleeping = true;
#if FASTBEE_JC_V3_APP
                Camera::JcStill::presented(snapshot->revision, snapshot->activePageIndex, false);
#endif
#if FASTBEE_SCREEN_DESKTOP_EDIT
                renderer.editor.interrupt();
#endif
#if FASTBEE_SCREEN_LVGL
                renderer.pollDesktop(now, true);
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
                localAudio.setVoiceCardVisible(false);
#endif
                controlSession.reset(); confirmationCardId[0] = '\0';
                updateRuntimeState(true, true,
                                   snapshotBytes + renderer.bufferBytes() + framebufferBytes);
            }
        }
#if FASTBEE_SCREEN_PERF_TELEMETRY == 1
        if (millis() - lastPerfReportMs >= 60000U) {
            // Candidate-only counters bypass the file logger. Never emit per
            // frame, which would add storage work to the path being measured.
            // （D5 白名单：性能遥测刻意绕过文件日志，保留 Serial 直出）
            Serial.printf("[SCRPERF] snapshots=%lu avg_us=%lu max_us=%lu renders=%lu avg_us=%lu max_us=%lu layout_builds=%lu cards=%u stack_free=%u internal=%u\n",
                static_cast<unsigned long>(snapshotCount),
                static_cast<unsigned long>(snapshotCount ? snapshotMicros / snapshotCount : 0),
                static_cast<unsigned long>(snapshotMaxMicros),
                static_cast<unsigned long>(renderCount),
                static_cast<unsigned long>(renderCount ? renderMicros / renderCount : 0),
                static_cast<unsigned long>(renderMaxMicros),
                static_cast<unsigned long>(snapshotCache.rebuildCount()),
                static_cast<unsigned>(snapshotCache.refreshedCardCount()),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            FastBeeRgbRecoveryStats rgbStats{};
            if (fastbee_rgb_recovery_get_stats(&rgbStats)) {
                // D5 白名单：同上，性能遥测保留 Serial 直出。
                Serial.printf("[RGBREC] vsync=%lu udf=%lu l1=%lu l3=%lu requested=%lu applied=%lu errors=%lu/%lu/%lu suppressed=%lu startup=%lu pending=%u in_flight=%u reason=%lu\n",
                    static_cast<unsigned long>(rgbStats.vsyncs),
                    static_cast<unsigned long>(rgbStats.udfEvents),
                    static_cast<unsigned long>(rgbStats.l1),
                    static_cast<unsigned long>(rgbStats.l3),
                    static_cast<unsigned long>(rgbStats.requested),
                    static_cast<unsigned long>(rgbStats.applied),
                    static_cast<unsigned long>(rgbStats.requestErrors),
                    static_cast<unsigned long>(rgbStats.resetErrors),
                    static_cast<unsigned long>(rgbStats.startErrors),
                    static_cast<unsigned long>(rgbStats.suppressed),
                    static_cast<unsigned long>(rgbStats.startupRequests),
                    static_cast<unsigned>(rgbStats.pending),
                    static_cast<unsigned>(rgbStats.inFlight),
                    static_cast<unsigned long>(rgbStats.lastReason));
            }
            lastPerfReportMs = millis();
            snapshotCount = renderCount = snapshotMaxMicros = renderMaxMicros = 0;
            snapshotMicros = renderMicros = 0;
        }
#endif
#if SCREEN_HAS_ROBOT_HOLD
        if (robotTouch.active() && (sleeping || !robotTouch.current(snapshot->revision) ||
            !shownRevision || shownPage != snapshot->activePageIndex || renderRetryPending ||
            snapshotRetryPending || confirmationCardId[0] || renderer.navigationOpen())) robotTouch.cancel();
#endif
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TOUCH_POLL_MS));
    }
#if SCREEN_HAS_ROBOT_HOLD
    robotTouch.cancel();
#endif

    // Best-effort repeated shutdown plus backend end() prevents a successful
    // buzzer-on write from being left latched by a stop/reconfigure request.
    for (uint8_t attempt = 0; attempt < 3; ++attempt) {
        if (device.display()->setBuzzer(false)) break;
        if (attempt == 2 && device.display()->capabilities().buzzer)
            LOG_WARNING("ScreenRuntime: buzzer OFF unconfirmed at shutdown; backend cleanup will retry");
        delay(2);
    }
#if FASTBEE_ENABLE_AUDIO
    micButton.reset(localAudio);
#if FASTBEE_ENABLE_VOICE_CHAT
    localAudio.setVoiceCardVisible(false);
    localAudio.serviceWakePage(false);
#endif
    AudioService::instance().cancel();
#endif
    renderer.end();
    snapshot->~ScreenPanelSnapshot();
    heap_caps_free(snapshotMemory);
}

void screenTask(void*) {
    // FreeRTOS task deletion does not unwind C++ stack objects. Return from
    // the worker first so its cached JSON and error strings release memory on
    // startup failure and every stop/reconfigure cycle.
    runScreenTask();
    {
        // Keep the task handle and backend alive until checked cleanup succeeds.
        // stop() can time out truthfully; a busy shared bus never frees a lease
        // owner or its GPIO from underneath an in-flight transaction.
        String cleanupError;
        {
            StateLock lock;
            if (lock.locked()) {
                runtimeState().running = false;
                runtimeState().systemActionCapabilities = {};
            }
        }
#if FASTBEE_JC_V3_APP
        // A failed standby or DMA teardown retains the camera's lease. Keep
        // the bus and task alive until close confirms the last release.
#if FASTBEE_JC_V3_GB
        while (Camera::JcStill::gbActive()) {
            Camera::JcStill::gbCancel();
            vTaskDelay(pdMS_TO_TICKS(20));
        }
#endif
        while (!Camera::JcStill::close()) {
            {
                StateLock lock;
                if (lock.locked()) runtimeState().lastError = "CAMERA_CLEANUP_PENDING";
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
        // A blocked VFS call owns its lease until it returns. Preserve the
        // ordinary stop timeout and keep this task around as the only reaper.
        while (!SdBackground::drained()) vTaskDelay(pdMS_TO_TICKS(20));
#endif
        while (!deactivateScreenDeviceResources(&cleanupError)) {
            {
                StateLock lock;
                if (lock.locked()) runtimeState().lastError = cleanupError;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    } // FreeRTOS deletion does not unwind cleanupError.
    while (!ScreenPanelManager::instance().releaseActiveLayout())
        vTaskDelay(pdMS_TO_TICKS(10));
    finishTask();
}

}  // namespace

#endif

ScreenRuntime& ScreenRuntime::instance() {
    static ScreenRuntime runtime;
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    (void)runtimeState(); // Owner path constructs state, never an observer query.
#endif
    static const FeatureInstanceObserver observer{"screenPanel", [](const void* context) {
        return static_cast<const ScreenRuntime*>(context)->observeFeatureInstance();
    }, &runtime};
    FeatureInstanceRegistry::instance().registerObserver(&observer);
    return runtime;
}

void ScreenRuntime::snapshotBacklightResources(BacklightResourceSnapshot& result) {
    result = {};
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    const auto* state = runtimeObserverState.load(std::memory_order_acquire);
    if (!state) return; // Never construct the runtime or synchronization to observe.
    const auto mutex = state->observationMutex.load(std::memory_order_acquire);
    if (!mutex) return;
    if (xSemaphoreTake(mutex, 0) != pdTRUE) { result.status = ResourceObservation::Busy; return; }
    if (state->backlightChanging.load(std::memory_order_acquire)) result.status = ResourceObservation::Busy;
    else result = state->backlightResources;
    xSemaphoreGive(mutex);
#endif
}

FeatureInstanceSnapshot ScreenRuntime::observeFeatureInstance() const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    auto& state = runtimeState();
    const auto mutex = state.observationMutex.load(std::memory_order_acquire);
    if (!mutex) return FeatureInstanceSnapshot::unavailable(
        FeatureInstanceReason::SynchronizationUnavailable, FeatureInstanceScope::ServiceLifecycle);
    if (xSemaphoreTake(mutex, 0) != pdTRUE)
        return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Busy);
    FeatureInstanceSnapshot snapshot;
    if (state.running && !state.task) snapshot = FeatureInstanceSnapshot::unavailable(
        FeatureInstanceReason::InvalidSnapshot, FeatureInstanceScope::ServiceLifecycle);
    else snapshot = FeatureInstanceSnapshot::lifecycle(
        state.task && state.stopRequested.load(std::memory_order_acquire) ? FeatureInstanceState::Retiring :
        state.running ? FeatureInstanceState::Running :
        (state.task || state.allocated) ? FeatureInstanceState::Allocated : FeatureInstanceState::Stopped);
    xSemaphoreGive(mutex);
    return snapshot;
#else
    return FeatureInstanceSnapshot::unavailable(
        FeatureInstanceReason::BackendUnavailable, FeatureInstanceScope::ServiceLifecycle);
#endif
}

#if FASTBEE_JC_V3_APP
void ScreenRuntime::holdJcBootPage(bool hold) {
    runtimeState().holdBootPage.store(hold, std::memory_order_release);
}
#endif

bool ScreenRuntime::start(String& error) {
#if !FASTBEE_ENABLE_SCREEN_UI || !defined(ARDUINO_ARCH_ESP32)
    error = "SCREEN_UI_NOT_COMPILED";
    return false;
#else
    RuntimeState& state = runtimeState();
    if (!ensureRuntimeSynchronization(state)) {
        error = "SCREEN_RUNTIME_SYNC_ALLOCATION_FAILED";
        return false;
    }
    {
        StateLock lock;
        if (!lock.locked()) {
            error = "SCREEN_RUNTIME_BUSY";
            return false;
        }
        if (state.task && state.stopRequested.load(std::memory_order_acquire)) {
            error = "SCREEN_RUNTIME_STOP_PENDING";
            return false;
        }
        if (state.running) {
            error = "";
            return true;
        }
        if (state.task) {
            error = "SCREEN_RUNTIME_START_IN_PROGRESS";
            return false;
        }
        if (FeatureBudgetRegistry::instance().isDenied("screenPanel")) {
            error = "SCREEN_PANEL_BUDGET_DENIED";
            state.lastError = error;
            return false;
        }
        if (!RuntimeFeatureManager::instance().shouldEnable("screenPanel")) {
            error = "SCREEN_PANEL_DISABLED";
            state.lastError = error;
            return false;
        }
        if (!screenMemoryAvailable(ScreenDevice::instance().config(), error)) {
            state.lastError = error;
            LOG_WARNINGF("ScreenRuntime: admission rejected: %s internal=%u largest=%u",
                error.c_str(),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            return false;
        }
        while (xSemaphoreTake(state.started, 0) == pdTRUE) {}
        state.stopRequested.store(false, std::memory_order_release);
        state.refreshRequested.store(true, std::memory_order_release);
        state.pendingSystemAction = ScreenSystemAction::NONE;
        state.pendingSystemValue = 0;
        state.startSucceeded = false;
        state.lastError = "";
        if (xTaskCreate(screenTask, "screen-ui", TASK_STACK_BYTES, nullptr,
                        TASK_PRIORITY, &state.task) != pdPASS) {
            state.task = nullptr;
            error = "SCREEN_RUNTIME_TASK_ALLOCATION_FAILED";
            state.lastError = error;
            return false;
        }
    }
    if (xSemaphoreTake(state.started, pdMS_TO_TICKS(START_TIMEOUT_MS)) != pdTRUE) {
        error = "SCREEN_RUNTIME_START_TIMEOUT";
        stop();
        return false;
    }
    {
        StateLock lock;
        if (!lock.locked()) {
            error = "SCREEN_RUNTIME_BUSY";
            return false;
        }
        error = state.lastError;
        return state.startSucceeded;
    }
#endif
}

bool ScreenRuntime::stop(String* error) {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    RuntimeState& state = runtimeState();
    if (!state.mutex) {
        if (error) *error = "";
        return true;
    }
    TaskHandle_t task = nullptr;
    {
        StateLock lock;
        if (!lock.locked()) {
            if (error) *error = "SCREEN_RUNTIME_BUSY";
            return false;
        }
        state.stopRequested.store(true, std::memory_order_release);
        state.pendingSystemAction = ScreenSystemAction::NONE;
        state.pendingSystemValue = 0;
        state.systemActionCapabilities = {};
        task = state.task;
        if (task) xTaskNotifyGive(task);
    }
    const uint32_t startedAt = millis();
    while (task && millis() - startedAt < STOP_TIMEOUT_MS) {
        vTaskDelay(pdMS_TO_TICKS(10));
        StateLock lock;
        if (lock.locked()) task = state.task;
    }
    if (task) {
        StateLock lock;
        if (lock.locked()) state.lastError = "SCREEN_RUNTIME_STOP_TIMEOUT";
        if (error) *error = "SCREEN_RUNTIME_STOP_TIMEOUT";
        return false;
    }
    if (error) *error = "";
    return true;
#else
    if (error) *error = "";
    return true;
#endif
}

void ScreenRuntime::requestRefresh() {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    RuntimeState& state = runtimeState();
    state.refreshRequested.store(true, std::memory_order_release);
    StateLock lock;
    TaskHandle_t task = lock.locked() ? state.task : nullptr;
    if (task) xTaskNotifyGive(task);
#endif
}

bool ScreenRuntime::requestSystemAction(ScreenSystemAction action, uint8_t value,
                                        String& error) {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    if (action == ScreenSystemAction::NONE ||
        (action == ScreenSystemAction::SET_BRIGHTNESS && value > 100)) {
        error = "SCREEN_SYSTEM_ACTION_INVALID";
        return false;
    }
    RuntimeState& state = runtimeState();
    StateLock lock;
    if (!lock.locked()) {
        error = "SCREEN_RUNTIME_BUSY";
        return false;
    }
    if (!state.running || !state.task || state.stopRequested.load(std::memory_order_acquire)) {
        error = "SCREEN_RUNTIME_NOT_RUNNING";
        return false;
    }
    // Backends can be replaced by the screen worker during recovery.
    // Readers must only touch the capabilities published under this lock.
    const auto& caps = state.displayCapabilities;
    if (action == ScreenSystemAction::SLEEP && !state.systemActionCapabilities.touchReady) {
        error = "SCREEN_SLEEP_REQUIRES_TOUCH_WAKE";
        return false;
    }
    if ((action == ScreenSystemAction::SET_BRIGHTNESS && !caps.brightness) ||
        (action == ScreenSystemAction::SLEEP && !caps.sleep) ||
        (action == ScreenSystemAction::BUZZER && !caps.buzzer)) {
        error = "SCREEN_SYSTEM_ACTION_UNSUPPORTED";
        return false;
    }
    if (state.pendingSystemAction != ScreenSystemAction::NONE) {
        error = "SCREEN_SYSTEM_ACTION_BUSY";
        return false;
    }
    state.pendingSystemValue = value;
    state.pendingSystemAction = action;
    xTaskNotifyGive(state.task);
    error = "";
    return true;
#else
    (void)action;
    (void)value;
    error = "SCREEN_UI_NOT_COMPILED";
    return false;
#endif
}

ScreenSystemActionCapabilities ScreenRuntime::systemActionCapabilities() const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    StateLock lock;
    const RuntimeState& state = runtimeState();
    return lock.locked() && state.running && state.task
        ? state.systemActionCapabilities
        : ScreenSystemActionCapabilities{};
#else
    return {};
#endif
}

bool ScreenRuntime::running() const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    StateLock lock;
    return lock.locked() && runtimeState().running;
#else
    return false;
#endif
}

bool ScreenRuntime::sleeping() const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    StateLock lock;
    return lock.locked() && runtimeState().sleeping;
#else
    return false;
#endif
}

size_t ScreenRuntime::allocatedBytes() const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    StateLock lock;
    return lock.locked() ? runtimeState().allocated : 0;
#else
    return 0;
#endif
}

void ScreenRuntime::getLastError(String& out) const {
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    StateLock lock;
    out = lock.locked() ? runtimeState().lastError : "SCREEN_RUNTIME_BUSY";
#else
    out = "SCREEN_UI_NOT_COMPILED";
#endif
}

}  // namespace Screen
}  // namespace FastBee
