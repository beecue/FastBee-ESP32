#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include "screen/DesktopEditor.h"
#include <array>
#include <atomic>
#include <memory>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// Non-owning slices of one allocation. Only the snapshot owns the arena.
// Page/card references are valid until a successful layout rebuild.
template <typename T, size_t Max>
struct ScreenPanelSlice {
    T* values = nullptr;
    size_t count = 0;
    T& operator[](size_t i) { return values[i]; }
    const T& operator[](size_t i) const { return values[i]; }
    size_t size() const { return count; }
    const T* data() const { return values; }
};

struct ScreenPanelStorage {
    struct Free {
        void operator()(void* memory) const;
    };
    std::unique_ptr<void, Free> arena;
    size_t bytes = 0;
};

enum class ScreenCardKind : uint8_t {
    DATA = 0,
    CHART,
    CONTROL,
    SYSTEM,
    CLOCK,
    WEATHER,
    PAGE_LINK
};

enum class ScreenVisualType : uint8_t {
    VALUE = 0,
    STATUS,
    GAUGE,
    BAR,
    LINE,
    WEATHER,
    CLOCK,
    NAVIGATION,
    SWITCH,
    ACTION,
    NUMBER_CONTROL,
    MOTOR_CONTROL,
    SLIDER,
    SELECT
};

enum class ScreenValueQuality : uint8_t {
    UNKNOWN = 0,
    GOOD,
    STALE,
    OFFLINE,
    ERROR
};

enum class ScreenActionKind : uint8_t {
    SET_BOOLEAN = 0,
    SET_NUMBER,
    TRIGGER,
    SYSTEM_RESTART,
    SYSTEM_ACTION,
    MOTOR_COMMAND
};

struct ScreenPanelRect {
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t w = 0;
    uint16_t h = 0;
};

struct ScreenPanelHistoryPoint {
    double value = 0.0;
    uint32_t sequence = 0;
    uint32_t uptimeMs = 0;
    uint64_t epochMs = 0;
    char bootId[32]{};
    bool restored = false;
};

struct ScreenPanelBarValue {
    char sourceRef[97]{};
    char label[33]{};
    char unit[17]{};
    char value[33]{};
    ScreenValueQuality quality = ScreenValueQuality::UNKNOWN;
    uint32_t updatedMs = 0;
};

// Resolved only when the layout revision changes. A separate mask keeps black
// and white available as ordinary colors without allocating any strings.
struct ScreenPanelPalette {
    enum : uint8_t { BACKGROUND = 1, CARD = 2, TEXT = 4, ACCENT = 8 };
    uint16_t background = 0, card = 0, text = 0, accent = 0;
    uint8_t mask = 0;
};

struct ScreenPanelPixelArt {
    uint16_t rows[16]{};
    bool visible = false;
};

struct ScreenPanelPageSnapshot {
    ScreenPanelPalette palette{};
    ScreenPanelPixelArt pixelArt{};
    char id[41]{};
    char title[65]{};
    char layoutId[25]{};
    char themeId[17]{};
    char backgroundPresetId[17]{};
    uint16_t logicalWidth = 480;
    uint16_t logicalHeight = 480;
    uint16_t firstCard = 0;
    uint8_t cardCount = 0;
    bool canvas = false;
    uint16_t rotation = 0;
};

struct ScreenPanelCardSnapshot {
    ScreenPanelPalette palette{};
    ScreenPanelPixelArt pixelArt{};
    uint16_t highColor = 0;
    float highAt = 0;
    bool hasHighColor = false;
    char id[41]{};
    char pageId[41]{};
    char targetPageId[41]{};
    char title[65]{};
    char unit[17]{};
    char sourceRef[97]{};
    char controlRef[97]{};
    char iconId[25]{};
    char value[65]{};
    char systemActionId[17]{};
    uint16_t motorSpeed = 0, motorPulse = 0;
    uint8_t motorPrecision = 0;
    uint16_t motorSpeedInput = 10, motorPulseInput = 100;
    uint16_t motorSpeedStep = 1, motorPulseStep = 100;
    uint8_t motorConfirmAction = 0;
    uint16_t motorConfirmValue = 0;
    uint32_t selectedHistorySequence = 0;
    bool motorKnown = false, motorSpeedDirty = false, motorPulseDirty = false;
    bool motorCommandKnown = false, motorCommandSuccess = false, motorSoftLimitEnabled = false;
    bool motorReferenceKnown = false, motorStationaryConfirmed = false;
    bool motorForwardReady = false, motorReverseReady = false;
    uint32_t motorCommandUpdatedMs = 0;
    char motorReadError[128]{};
    // Screen-worker feedback survives backend refresh; never authoritative state.
    char motorUiFeedback[97]{};
    uint32_t motorUiFeedbackAt = 0;
    char error[97]{};
    char historyError[97]{};
    char weatherCondition[25]{};
    char weatherDescription[32]{};
    char weatherReason[32]{};
    char weatherCity[49]{};
    ScreenCardKind kind = ScreenCardKind::DATA;
    ScreenVisualType visualType = ScreenVisualType::VALUE;
    ScreenValueQuality quality = ScreenValueQuality::UNKNOWN;
    ScreenPanelRect rect;
    float rangeMin = 0.0f;
    float rangeMax = 0.0f;
    float numericStep = 1.0f;
    float numericValue = 0.0f;
    float weatherTemperature = 0.0f;
    bool hasRange = false;
    bool hasWeatherTemperature = false;
    bool pending = false;
    bool historyStale = false;
    bool interactive = false;
    bool requiresConfirmation = false;
    uint32_t updatedMs = 0;
    uint32_t operationId = 0;
    uint8_t historyCount = 0;
    uint8_t seriesCount = 0;
    uint8_t precision = 1;
    ScreenPanelSlice<ScreenPanelHistoryPoint, 10> history{};
    ScreenPanelSlice<ScreenPanelBarValue, 4> series{};
};

struct ScreenPanelSnapshot {
    static constexpr size_t MAX_PAGES = 8;
    static constexpr size_t MAX_CARDS = 24;
    static constexpr size_t MAX_HISTORY = 10;
    static constexpr size_t MAX_BOTTOM_NAV_PAGES = 5;

    uint32_t revision = 1;
    uint32_t idleSleepSeconds = 120;
    uint32_t controlConfirmIdleSeconds = 60;
    bool touchBeepEnabled = true;
    uint8_t activePageIndex = 0;
    uint8_t pageCount = 0;
    uint8_t cardCount = 0;
    uint8_t bottomNavCount = 0;
    bool compactNavigation = false;
    uint8_t brightnessPercent = 70;
    char homePageId[41]{};
    char themeId[17]{};
    char backgroundPresetId[17]{};
    ScreenPanelSlice<ScreenPanelPageSnapshot, MAX_PAGES> pages{};
    std::array<std::array<char, 41>, MAX_BOTTOM_NAV_PAGES> bottomNavPageIds{};
    ScreenPanelSlice<ScreenPanelCardSnapshot, MAX_CARDS> cards{};
    uint8_t photoPage = UINT8_MAX;
    uint8_t photoWidth = 48;
    const uint16_t* photo = nullptr;  // Owned by storage, only allocated for a configured page.
    ScreenPanelStorage storage;
};

struct ScreenPanelSnapshotCache;

class ScreenPanelManager {
public:
    static constexpr const char* CONFIG_FILE = "/config/screen_panel.json";
    static constexpr size_t MAX_CONFIG_BYTES = 20 * 1024;

    enum class SaveResult : uint8_t {
        SAVED = 0,
        REVISION_CONFLICT,
        INVALID_CONFIG,
        STORAGE_ERROR,
        BUSY
    };

    static ScreenPanelManager& instance();

    ScreenPanelManager(const ScreenPanelManager&) = delete;
    ScreenPanelManager& operator=(const ScreenPanelManager&) = delete;

    static void makeDefaultConfig(JsonDocument& out);
    bool initialize();
    bool copyConfig(JsonDocument& out, uint32_t& revision,
                    bool& persisted) const;
    SaveResult saveConfig(JsonVariantConst submitted, uint32_t expectedRevision,
                          String& error);
    static bool validateConfig(JsonVariantConst submitted, JsonDocument& normalized,
                               String& error);

    bool validateCandidate(JsonVariantConst submitted, JsonDocument& normalized, String& error) const;
    void appendCapabilities(JsonObject out) const;
    void appendChoices(JsonArray out) const;
    void appendApplication(JsonObject out) const;
    void appendState(JsonObject out) const;
    void reportApplication(bool applied, bool restartRequired,
                           const String& error = "");

    // Called by the screen task before publishing a completed shutdown.
    bool releaseActiveLayout();
    void reportRenderedRevision(uint32_t revision);
    size_t snapshotPayloadBytes() const { return _snapshotPayloadBytes.load(); }
    bool getSnapshot(ScreenPanelSnapshot& out) const;
    // One cache and snapshot per screen worker. Web callers continue using the
    // full getSnapshot() above; these instances must not be shared by tasks.
    bool getActiveSnapshot(ScreenPanelSnapshot& out,
                           ScreenPanelSnapshotCache& cache) const;
    bool dispatchAction(const char* cardId, ScreenActionKind kind, bool target,
                        uint32_t& operationId, String& error);
    bool dispatchAction(const char* cardId, ScreenActionKind kind,
                        const String& value, uint32_t& operationId,
                        String& error, const char* expectedControlRef = nullptr,
                        uint32_t expectedRevision = 0, bool voiceConfirmed = false, uint32_t voiceEpoch = 0,
                        const char* voiceTarget = nullptr);
#if FASTBEE_ENABLE_VOICE_CHAT
    bool voiceRuleTarget(const char* ref, char (&binding)[97]) const;
#endif
    bool queueSetting(const String& key, uint32_t value, String& error,
                      const FastBee::Screen::AppSwap* move = nullptr);
    FastBee::Screen::EditResult editResult() const { return _editResult.load(); }
    void notifyRestartSaveFailure();
    bool consumeRestartWithoutHistorySave();
    bool setActivePage(const String& pageId);
    // Screen worker only. Use the displayed, validated layout and reject stale input.
    bool setActivePage(const ScreenPanelSnapshot& displayed, const char* pageId);
#if FASTBEE_JC_V3_APP
    bool isDefaultSleepTarget(uint32_t revision, const char* pageId, const char* cardId) const;
#endif

    uint32_t revision() const { return _revision; }
    bool hasPersistedConfig() const { return _persisted; }

    static bool validateMigrationControl(const struct PeriphExecRule& rule,
                                         JsonObjectConst card, String& error);

private:
    ScreenPanelManager() = default;

    enum class LayoutRead : uint8_t { MISSING, CORRUPT, UNAVAILABLE, VALID };
    LayoutRead loadConfigFile(const String& path, String& configJson,
                              uint32_t& revision, bool* needsMigration = nullptr) const;
    bool loadInitialLayout(String& text, uint32_t& revision, bool& persisted,
                           bool& recovered, bool& needsMigration) const;
    bool validateAndBindReferences(JsonDocument& normalized, String& error) const;
    bool writeEnvelope(JsonVariantConst config, uint32_t revision) const;
    static String ruleFingerprint(const struct PeriphExecRule& rule);
    struct SnapshotInput;
    bool captureSnapshot(ScreenPanelSnapshot& out, ScreenPanelSnapshotCache& cache,
                         bool activeOnly) const;
    bool getSnapshotImpl(ScreenPanelSnapshot& out, ScreenPanelSnapshotCache& cache,
                         bool activeOnly, const SnapshotInput& input) const;

    mutable SemaphoreHandle_t _mutex = nullptr;
    bool _initialized = false;
    bool _persisted = false;
    bool _recoveredFromBackup = false;
    bool _applied = false;
    bool _restartRequired = false;
    std::atomic<FastBee::Screen::EditResult> _editResult{FastBee::Screen::EditResult::Idle};
    uint32_t _revision = 1;
    bool readLayoutLocked(String& text) const;
    mutable String _configJson;  // Only cached while the screen worker is live.
    std::atomic<size_t> _snapshotPayloadBytes{0};
    String _displayRef;
    String _applicationError;
    char _activePageId[41]{};
    bool _restartSaveFailed = false;
    bool _restartWithoutHistorySave = false;
    std::array<uint32_t, ScreenPanelSnapshot::MAX_CARDS> _operationIds{};
    std::array<String, ScreenPanelSnapshot::MAX_CARDS> _operationCardIds{};
};

struct ScreenPanelSnapshotCache {
    explicit ScreenPanelSnapshotCache(bool persistent = true);
    ScreenPanelSnapshotCache(const ScreenPanelSnapshotCache&) = delete;
    ScreenPanelSnapshotCache& operator=(const ScreenPanelSnapshotCache&) = delete;

    // Call this if the caller resets/reuses the bound snapshot in place.
    void invalidate() {
        _snapshot = nullptr;
        _revision = 0;
        _refreshedCardCount = 0;
        _layout.clear();
    }
    uint32_t rebuildCount() const { return _rebuildCount; }
    uint8_t refreshedCardCount() const { return _refreshedCardCount; }

private:
    friend class ScreenPanelManager;
    struct TerminalOperation {
        uint32_t id = 0;
        // Both PM control reasons and the fallback error names are static literals.
        const char* error = nullptr;
    };
    // On ESP32 PSRAM builds this document has a strict PSRAM allocator; a
    // failed allocation never silently retains the layout in internal DRAM.
    JsonDocument _layout;
    const ScreenPanelSnapshot* _snapshot = nullptr;
    uint32_t _revision = 0;
    uint32_t _rebuildCount = 0;
    uint8_t _refreshedCardCount = 0;
    std::array<TerminalOperation, ScreenPanelSnapshot::MAX_CARDS> _terminalOperations{};
};

bool getScreenPanelSnapshot(ScreenPanelSnapshot& out);
bool dispatchScreenPanelAction(const char* cardId, ScreenActionKind kind,
                               bool target, uint32_t& operationId,
                               String& error);
bool dispatchScreenPanelAction(const char* cardId, ScreenActionKind kind,
                               const String& value, uint32_t& operationId,
                               String& error);
