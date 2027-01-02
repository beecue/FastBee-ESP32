#include <Arduino.h>
#include <ArduinoJson.h>
#include "network/FixedJsonField.h"
#include "systems/ConfigTransaction.h"
#include <cassert>
#include <cstring>
#include <new>
#include <type_traits>
#include "core/FeatureInstanceRegistry.h"
#include "core/MemoryBudget.h"
#include "core/ManagedConfigApplyService.h"
#define private public
#include "core/RuntimeFeatureManager.h"
#undef private
#include "network/FeatureStatusCatalog.h"

#ifndef FASTBEE_ENABLE_ROBOT_CONSOLE
#define FASTBEE_ENABLE_ROBOT_CONSOLE 0
#endif
#ifndef FASTBEE_ENABLE_MICRO_ROS
#define FASTBEE_ENABLE_MICRO_ROS 0
#endif

// Registration order stays stable even though the target layout groups aligned
// fields. In particular, a display buffer can exceed the 16-bit Flash estimate.
constexpr FastBee::RuntimeFeatureManager::FeatureMeta wideBudget{
    "display", "Display", "peripheral", 80, 69632, true, false, "SPI", "parent", 20, false, true};
static_assert(wideBudget.ramB == 69632 && wideBudget.flashKB == 80 && wideBudget.minDramKB == 20);
static_assert(wideBudget.compiled && !wideBudget.defaultEnabled &&
              !wideBudget.requiresNetwork && wideBudget.requiresRestart);
static_assert(wideBudget.hwDep[0] == 'S' && wideBudget.dependsOn[0] == 'p');
constexpr FastBee::RuntimeFeatureManager::FeatureMeta legacyBudget{
    "legacy", "Legacy", "system", 1, 100, true, true, nullptr, nullptr, 0};
static_assert(!legacyBudget.requiresNetwork && !legacyBudget.requiresRestart);

static constexpr const char* kConfigPath = "/config/features.json";
struct FeatureBundle { const char* primary; const char* member; };
static constexpr FeatureBundle kFeatureBundles[] = {
    {"ruleScript", "commandScript"}, {"logViewer", "fileLogging"}
};
struct TestLogger {
    void info(const char*) {}
    void warning(const char*) {}
    void error(const char*) {}
} LOGGER;
struct ConfigStorage {
    enum class JsonLoad : uint8_t { Ok, Missing, Invalid, Unavailable };
    JsonDocument stored;
    bool readable = true, exists = true, writable = true;
    bool unavailable = false;
    void (*duringWrite)() = nullptr;
    static ConfigStorage& getInstance() { static ConfigStorage storage; return storage; }
    JsonLoad loadJSONConfigChecked(const char*, JsonDocument& output) {
        if (unavailable) return JsonLoad::Unavailable;
        if (!exists) return JsonLoad::Missing;
        if (!readable) return JsonLoad::Invalid;
        output.set(stored.as<JsonVariantConst>()); return JsonLoad::Ok;
    }
};
struct TestFileSystem {
    bool exists(const String& path) {
        return path == kConfigPath && ConfigStorage::getInstance().exists;
    }
    bool remove(const String&) { return true; }
} LittleFS;

namespace FastBee {
#if FASTBEE_ENABLE_WIFI_CSI
namespace WifiCsiService {
static unsigned cancellations;
void cancel() { ++cancellations; }
}
#elif FASTBEE_ENABLE_ESP_NOW
namespace EspNowService {
static unsigned cancellations;
void cancel() { ++cancellations; }
}
#endif
struct LoggerSystem {
    static size_t recentLogOptionalBytes() { return 0; }
    static size_t fileLoggingBudgetBytes() { return 0; }
};
class FeatureBudgetRegistry {
public:
    static FeatureBudgetRegistry& instance() { static FeatureBudgetRegistry budget; return budget; }
    const char* denied = nullptr;
    unsigned queries = 0, limit = 0;
    bool isDenied(const char* key) {
        ++queries;
        assert(!limit || queries <= limit);
        return denied && !strcmp(key, denied);
    }
};
#if FASTBEE_ENABLE_SD_AUDIO
struct AudioService {
    unsigned stops = 0;
    bool playing = false;
    static AudioService& instance() { static AudioService service; return service; }
    void stopSdPlayback() { ++stops; playing = false; }
    const char* sdPlaybackState() const { return playing ? "playing" : "idle"; }
    bool sdPlaybackActive() const { return playing; }
};
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
namespace Screen::SdBackground {
static unsigned stops;
void requestStop() { ++stops; }
const char* status() { return "unmounted"; }
}
#endif
static bool useProductionRegistry;
void RuntimeFeatureManager::generateDefaults() {
    if (useProductionRegistry) {
#include "feature_registry.inc"
        return;
    }
    count_ = 0;
    registerFeature({"ioExpander", "IO", "peripheral", 6, 1024,
                     true, false, nullptr, nullptr, 12, false, true});
    registerFeature({"i2cSensors", "Sensors", "peripheral", 15, 500,
                     true, false, nullptr, nullptr, 23, true, true});
    registerFeature({"mdns", "mDNS", "network", 3, 100,
                     true, true, nullptr, nullptr, 0, false});
}
bool RuntimeFeatureManager::mergeLegacyFeatureBundles() { return false; }
bool RuntimeFeatureManager::saveConfig(const JsonDocument& doc) {
    auto& storage = ConfigStorage::getInstance();
    if (storage.duringWrite) storage.duringWrite();
    if (!storage.writable) return false;
    storage.stored.set(doc.as<JsonVariantConst>());
    storage.exists = storage.readable = true;
    return true;
}
#include "feature_boot_methods.inc"
struct SampleBudget : MemoryBudget {
    static inline uint32_t available, largest;
    static uint32_t dram8Free() { return available; }
    static uint32_t dram8Largest() { return largest; }
};
#define MemoryBudget SampleBudget
#include "feature_preflight.inc"
#undef MemoryBudget
}
using Manager = FastBee::RuntimeFeatureManager;
// Recreate the test singleton between simulated boots. Admission flags can be
// atomics, so copying the manager or clearing its representation is invalid.
static Manager& freshManager() {
    auto& manager = Manager::instance();
    manager.~Manager();
    return *::new (static_cast<void*>(&manager)) Manager{};
}
static void saved(bool enabled) {
    auto& storage = ConfigStorage::getInstance();
    storage.unavailable = false;
    storage.readable = storage.exists = storage.writable = true;
    storage.stored.clear(); storage.stored["version"] = 1;
    storage.stored["features"]["ioExpander"]["enabled"] = enabled;
    storage.stored["features"]["i2cSensors"]["enabled"] = enabled;
    storage.stored["features"]["mdns"]["enabled"] = true;
}
static void status(Manager& manager, bool intent, bool boot) {
    assert(manager.hasPendingRestart() == (intent != boot));
    for (size_t index = 0; index < 2; ++index) {
        JsonDocument doc;
        assert(manager.getFeatureStatusJson(index, doc.to<JsonObject>()));
        assert(doc["requiresRestart"].as<bool>() && doc["onDemand"].as<bool>());
        assert(doc["userEnabled"].as<bool>() == intent);
        assert(doc["bootEnabled"].as<bool>() == boot);
        assert(doc["pendingRestart"].as<bool>() == (intent != boot));
        assert(doc["active"].as<bool>() == boot);
        assert(doc["activeMeaning"].as<std::string>() == "admission_only");
        assert(doc["instanceState"].as<std::string>() == "unobserved");
        assert(doc["admissionState"].as<std::string>() ==
               (boot ? "admitted" : intent ? "restart_required" : "user_disabled"));
    }
}
static Manager::ConfigUpdateResult toggle(Manager& manager, bool enabled) {
    JsonDocument request;
    request["features"]["ioExpander"]["enabled"] = enabled;
    request["features"]["i2cSensors"]["enabled"] = enabled;
    return manager.updateAndSave(request);
}
static void enabledBootSurvivesDisableAndReload() {
    saved(true); Manager manager;
    // A pre-load default query must not prevent the first real load from latching.
    assert(!manager.shouldEnable("ioExpander"));
    assert(manager.loadConfig());
    assert(manager.shouldEnable("ioExpander") && !manager.shouldEnable("i2cSensors"));
    assert(!manager.isUserEnabled("aiAssistant"));
    manager.setNetworkReady(true); status(manager, true, true);
    assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVED);
    status(manager, false, true);
    assert(manager.loadConfig()); status(manager, false, true);
    assert(manager.resetToDefaults()); status(manager, false, true);
    // A damaged file repaired in the same boot changes saved intent only.
    ConfigStorage::getInstance().readable = false;
    assert(!manager.loadConfig()); status(manager, false, true);
    manager.setRuntimeDisabled("i2cSensors", "memory pressure");
    assert(!manager.shouldEnable("i2cSensors"));
    manager.clearRuntimeDisabled("i2cSensors");
    assert(manager.shouldEnable("i2cSensors"));
    manager.features_[1].budgetPassed = false;
    assert(!manager.shouldEnable("i2cSensors"));
    manager.features_[1].budgetPassed = true;
    assert(manager.setUserEnabled("mdns", false) && !manager.shouldEnable("mdns"));
    // A new boot finally adopts the disabled saved snapshot.
    Manager rebooted; rebooted.setNetworkReady(true);
    assert(rebooted.loadConfig()); status(rebooted, false, false);
}
static void disabledBootStagesEnableAndRollsBackSaveFailure() {
    saved(false); Manager manager; manager.setNetworkReady(true);
    assert(manager.loadConfig()); status(manager, false, false);
    ConfigStorage::getInstance().writable = false;
    assert(toggle(manager, true) == Manager::ConfigUpdateResult::SAVE_FAILED);
    status(manager, false, false);
    ConfigStorage::getInstance().writable = true;
    assert(toggle(manager, true) == Manager::ConfigUpdateResult::SAVED);
    status(manager, true, false);
    assert(manager.loadConfig()); status(manager, true, false);
    const auto before = manager.captureUserConfig();
    assert(manager.setUserEnabled("i2cSensors", false));
    assert(manager.restoreUserConfig(before)); status(manager, true, false);
    Manager rebooted; rebooted.setNetworkReady(true);
    assert(rebooted.loadConfig()); status(rebooted, true, true);
}
static void missingAndInvalidInitialConfigLatchSafeDefaults() {
    for (bool fileExists : {false, true}) {
        saved(true);
        auto& storage = ConfigStorage::getInstance();
        storage.exists = fileExists; storage.readable = false;
        Manager manager; manager.setNetworkReady(true);
        assert(manager.loadConfig() == !fileExists); status(manager, false, false);
        assert(!manager.isUserEnabled("aiAssistant"));
        assert(manager.hasExplicitSetting("mdns") == fileExists);
        if (!fileExists) {
            assert(storage.stored["features"]["mdns"].isNull());
            // Simulate a reset between feature initialization and network
            // migration. The old network-only value must still win.
            Manager interrupted;
            assert(interrupted.loadConfig() && !interrupted.hasExplicitSetting("mdns"));
            assert(interrupted.migrateLegacyMDNS(false) && interrupted.saveCurrentConfig());
            assert(storage.stored["features"]["mdns"]["enabled"] == false);
            assert(manager.loadConfig() && !manager.shouldEnable("mdns"));
            assert(manager.resetToDefaults() && manager.hasExplicitSetting("mdns"));
            assert(!manager.migrateLegacyMDNS(false) && manager.shouldEnable("mdns"));
            assert(storage.stored["features"]["mdns"]["enabled"] == true);
        }
        assert(toggle(manager, true) == Manager::ConfigUpdateResult::SAVED);
        assert(manager.loadConfig()); status(manager, true, false);
    }
}
static void unavailableConfigPreservesBootIntentAndBlocksWritesUntilReload() {
    auto& storage = ConfigStorage::getInstance();
    for (bool cold : {true, false}) {
        saved(true);
        Manager manager;
        manager.setNetworkReady(true);
        if (!cold) assert(manager.loadConfig());
        storage.unavailable = true;
        assert(!manager.loadConfig() && manager.configReadBlocked());
        status(manager, !cold, !cold);
        assert(!manager.migrateLegacyMDNS(false));
        assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVE_FAILED);
        status(manager, !cold, !cold);
        assert(storage.stored["features"]["ioExpander"]["enabled"] == true);
        storage.unavailable = false;
        assert(manager.loadConfig() && !manager.configReadBlocked());
        status(manager, true, !cold);
        assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVED);
    }
}
static void legacyMdnsPersistsWithoutActivatingAnUncompiledFeature() {
    auto& storage = ConfigStorage::getInstance();
    for (bool enabled : {false, true}) {
        saved(true);
        storage.stored["features"].remove("mdns");
        Manager manager;
        assert(manager.loadConfig() && !manager.hasExplicitSetting("mdns"));
        manager.features_[2].meta.compiled = false;
        manager.features_[2].userEnabled = false;
        assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVED);
        assert(storage.stored["features"]["mdns"].isNull());
        assert(manager.migrateLegacyMDNS(enabled));
        assert(!manager.migrateLegacyMDNS(!enabled) && !manager.setUserEnabled("mdns", true));
        assert(manager.isUserEnabled("mdns") == enabled && !manager.shouldEnable("mdns"));
        assert(manager.saveCurrentConfig());
        assert(storage.stored["features"]["mdns"]["enabled"] == enabled);
        Manager full;
        assert(full.loadConfig() && full.hasExplicitSetting("mdns"));
        assert(full.shouldEnable("mdns") == enabled);
    }
}
static void dependencyAdmissionIsBoundedAndPreservesIntent() {
    saved(true); Manager manager;
    assert(manager.loadConfig());
    manager.setNetworkReady(true);
    manager.registerFeature({"parent", "Parent", "system", 1, 64,
                             true, true, nullptr, nullptr, 0, true});
    manager.registerFeature({"child", "Child", "system", 1, 64,
                             true, true, nullptr, "parent", 0, false});
    manager.registerFeature({"grandchild", "Grandchild", "system", 1, 64,
                             true, true, nullptr, "child", 0, false});
    const auto before = manager.captureUserConfig();
    auto* parent = manager.findFeature("parent");
    auto* child = manager.findFeature("child");
    const auto* grandchild = manager.findFeature("grandchild");
    assert(manager.shouldEnable("grandchild"));
    manager.setRuntimeDisabled("parent", "memory pressure");
    assert(!manager.shouldEnable("child") && !manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*grandchild)) == "dependency_blocked");
    assert(std::string(manager.admissionState(*parent)) == "runtime_disabled");
    manager.clearRuntimeDisabled("parent");
    assert(manager.shouldEnable("grandchild"));
    manager.setNetworkReady(false);
    assert(!manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*parent)) == "waiting_for_network");
    manager.setNetworkReady(true);
    parent->budgetPassed = false;
    assert(!manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*parent)) == "budget_denied");
    parent->budgetPassed = true;
    parent->meta.compiled = false;
    assert(!manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*parent)) == "not_compiled");
    parent->meta.compiled = true;
    child->meta.dependsOn = "missing";
    assert(!manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*grandchild)) == "dependency_missing");
    child->meta.dependsOn = "grandchild";
    assert(!manager.shouldEnable("grandchild"));
    assert(std::string(manager.admissionState(*grandchild)) == "dependency_cycle");
    child->meta.dependsOn = "child";
    assert(!manager.shouldEnable("child"));
    child->meta.dependsOn = "parent";
    assert(manager.shouldEnable("grandchild"));
    assert(manager.captureUserConfig().enabledMask == before.enabledMask);
    assert(manager.captureUserConfig().explicitMask == before.explicitMask);
    assert(!manager.shouldEnable("unknown"));
    // Restart-only dependency uses the running boot snapshot, not newly saved intent.
    assert(manager.setUserEnabled("ioExpander", false));
    // Isolate boot-gate lookup from normalization, which would also clear
    // the visible child's saved selection when the parent is disabled.
    child->meta.dependsOn = "ioExpander";
    assert(manager.shouldEnable("child"));
    manager.bootEnabledMask_ &= ~uint32_t{1};
    assert(manager.setUserEnabled("ioExpander", true));
    assert(!manager.shouldEnable("child"));
    JsonDocument summary;
    manager.getStatusSummaryJson(summary.to<JsonObject>());
    assert(summary["resourceAccounting"].as<std::string>() == "static_estimate");
    assert(summary["instanceMemoryMeasured"].is<bool>());
    assert(!summary["instanceMemoryMeasured"].as<bool>());
}

static void instanceStatusDoesNotChangeAdmissionOrRetainOldCounts() {
    saved(true); Manager manager; manager.setNetworkReady(true); assert(manager.loadConfig());
    static FastBee::FeatureInstanceSnapshot observation{FastBee::FeatureInstanceState::Initialized, 3};
    static const FastBee::FeatureInstanceObserver observer{"i2cSensors", [](const void*) { return observation; }, nullptr};
    assert(FastBee::FeatureInstanceRegistry::instance().registerObserver(&observer));
    JsonDocument doc; auto object = doc.to<JsonObject>();
    const auto before = manager.captureUserConfig();
    assert(manager.getFeatureStatusJson(1, object));
    assert(doc["instanceObserved"].as<bool>());
    assert(doc["instanceScope"].as<std::string>() == "driver_initialization");
    assert(doc["initializedInstances"].as<unsigned>() == 3);
    assert(doc["instanceReason"].as<std::string>().empty());
    manager.setRuntimeDisabled("i2cSensors", "pressure");
    assert(manager.getFeatureStatusJson(1, object));
    assert(!doc["active"].as<bool>() && doc["userEnabled"].as<bool>());
    assert(doc["initializedInstances"].as<unsigned>() == 3);
    assert(doc["instanceState"].as<std::string>() == "initialized");
    for (auto state : {FastBee::FeatureInstanceState::Busy, FastBee::FeatureInstanceState::CleanupPending}) {
        observation = {state, 25};
        assert(manager.getFeatureStatusJson(1, object));
        assert(doc["initializedInstances"].isNull());
        assert(doc["instanceObserved"].as<bool>() == (state == FastBee::FeatureInstanceState::CleanupPending));
    }
    observation = {FastBee::FeatureInstanceState::NotInitialized, 0};
    assert(manager.getFeatureStatusJson(1, object));
    assert(doc["initializedInstances"].is<unsigned>() && doc["initializedInstances"].as<unsigned>() == 0);
    // Reuse the same JSON object across driver, service, busy, and unknown.
    // This deliberately tests transport semantics, not a particular owner's
    // lifecycle: admission remains independent even for retained resources.
    for (auto state : {FastBee::FeatureInstanceState::Allocated, FastBee::FeatureInstanceState::Running,
                       FastBee::FeatureInstanceState::Stopped, FastBee::FeatureInstanceState::Retiring}) {
        observation = FastBee::FeatureInstanceSnapshot::lifecycle(state);
        assert(manager.getFeatureStatusJson(1, object));
        assert(doc["instanceObserved"].as<bool>() && doc["initializedInstances"].isNull());
        assert(doc["instanceScope"].as<std::string>() == "service_lifecycle");
        assert(doc["instanceState"].as<std::string>() == observation.name());
        assert(doc["instanceReason"].as<std::string>().empty());
        assert(!doc["active"].as<bool>() && doc["userEnabled"].as<bool>());
    }
    observation = FastBee::FeatureInstanceSnapshot::lifecycle(FastBee::FeatureInstanceState::Busy);
    assert(manager.getFeatureStatusJson(1, object));
    assert(!doc["instanceObserved"].as<bool>() && doc["initializedInstances"].isNull());
    assert(doc["instanceReason"].as<std::string>() == "observation_busy");
    observation = FastBee::FeatureInstanceSnapshot::unavailable(
        FastBee::FeatureInstanceReason::SynchronizationUnavailable, FastBee::FeatureInstanceScope::ServiceLifecycle);
    assert(manager.getFeatureStatusJson(1, object));
    assert(doc["instanceReason"].as<std::string>() == "synchronization_unavailable");
    assert(doc["instanceScope"].as<std::string>() == "service_lifecycle");
    assert(manager.getFeatureStatusJson(0, object));
    assert(!doc["instanceObserved"].as<bool>() && doc["initializedInstances"].isNull());
    assert(doc["instanceState"].as<std::string>() == "unobserved");
    assert(doc["instanceReason"].as<std::string>() == "observer_not_registered");
    assert(doc["instanceScope"].as<std::string>() == "driver_initialization");
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceReason"].as<std::string>() == "observer_not_registered");
    manager.features_[2].meta.compiled = false;
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceReason"].as<std::string>() == "not_compiled");
    assert(manager.captureUserConfig().enabledMask == before.enabledMask);
    assert(manager.captureUserConfig().explicitMask == before.explicitMask);
    manager.features_[2].meta.key = "deviceControl";
    manager.features_[2].meta.compiled = true;
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceScope"].as<std::string>() == "static_resource");
    assert(doc["instanceReason"].as<std::string>() == "no_dedicated_instance");
    assert(!doc["instanceObserved"].as<bool>() && doc["initializedInstances"].isNull());
    manager.features_[2].meta.key = "commandScript";
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceScope"].as<std::string>() == "execution_activity");
    assert(doc["bundleRequired"].as<bool>());
    for (const auto* key : {"webServer", "modbus", "ota", "logViewer", "ble", "cellular"}) {
        manager.features_[2].meta.key = key;
        assert(manager.getFeatureStatusJson(2, object));
        assert(doc["instanceScope"].as<std::string>() == "owner_lifetime");
        assert(doc["instanceReason"].as<std::string>() == "observer_not_registered");
        assert(!doc["instanceObserved"].as<bool>() && doc["initializedInstances"].isNull());
    }
    manager.features_[2].meta.key = "mqtts";
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceScope"].as<std::string>() == "transport_allocation");
    assert(doc["instanceReason"].as<std::string>() == "observer_not_registered");
    manager.features_[2].meta.key = "otaFs";
    manager.features_[2].meta.compiled = false;
    assert(manager.getFeatureStatusJson(2, object));
    assert(doc["instanceReason"].as<std::string>() == "implementation_missing");
    assert(!doc["bundleRequired"].as<bool>());
}

static void compiledFlashIsConstantAndRestartChangesIntentOnly() {
    saved(true);
    Manager manager;
    manager.setNetworkReady(true);
    assert(manager.loadConfig());
    auto& storage = ConfigStorage::getInstance();
    assert(manager.estimateFlashKB() == 24 && manager.estimateRamB() == 1624);
    JsonDocument request;
    request["features"]["ioExpander"]["enabled"] = false;
    request["features"]["i2cSensors"]["enabled"] = false;
    uint32_t flash = 0, ram = 0;
    manager.estimateFromJson(request, flash, ram);
    assert(flash == 24 && ram == 100);
    assert(manager.estimateRamB() == 1624 && !manager.hasPendingRestart());
    assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVED);
    assert(manager.estimateFlashKB() == flash && manager.estimateRamB() == ram);
    JsonDocument summary;
    manager.getStatusSummaryJson(summary.to<JsonObject>());
    assert(summary["totalFlashKB"] == flash && summary["activeRamB"] == 1624);
    assert(manager.hasPendingRestart());
    assert(toggle(manager, true) == Manager::ConfigUpdateResult::SAVED);
    assert(!manager.hasPendingRestart());
    // Uncompiled camera intent survives unrelated writes and cannot be toggled by this firmware.
    storage.stored["features"]["camera"]["enabled"] = true;
    storage.stored["features"]["unknown"]["enabled"] = true;
    assert(manager.loadConfig());
    assert(!manager.isUserEnabled("camera") && !manager.shouldEnable("camera"));
    assert(!manager.setUserEnabled("camera", true));
    assert(!storage.stored["features"]["unknown"].is<JsonObject>());
    assert(storage.stored["features"]["camera"]["enabled"] == true);
    assert(toggle(manager, false) == Manager::ConfigUpdateResult::SAVED);
    assert(storage.stored["features"]["camera"]["enabled"] == true);
    storage.writable = false;
    assert(!manager.resetToDefaults());
    storage.writable = true;
    assert(manager.saveCurrentConfig() && storage.stored["features"]["camera"]["enabled"] == true);
    assert(manager.resetToDefaults());
    assert(manager.saveCurrentConfig() && storage.stored["features"]["camera"].isNull());
}

static void retainedDriverReinitAndStatusReuse() {
    saved(false);
    Manager manager;
    assert(manager.loadConfig());
    manager.registerFeature({"modbus", "Modbus", "protocol", 20, 1024,
                             true, false, nullptr, nullptr, 20, true, true});
    manager.registerFeature({"ble", "BLE", "network", 80, 10240,
                             false, false, nullptr, nullptr, 35, false, true});
    assert(manager.setUserEnabled("modbus", true));
    assert(manager.hasPendingRestart() && !manager.shouldEnable("modbus"));
    manager.setNetworkReady(true);
    assert(manager.shouldEnable("modbus"));
    JsonDocument status;
    const auto obj = status.to<JsonObject>();
    assert(manager.getFeatureStatusJson(3, obj));
    assert(obj["requiresRestart"] == true && obj["pendingRestart"] == true);
    assert(obj["bootEnabled"] == false && obj["onDemand"] == false);
    assert(manager.getFeatureStatusJson(2, obj));
    assert(obj["requiresRestart"].isNull() && obj["pendingRestart"].isNull());
    assert(obj["bootEnabled"].isNull() && obj["onDemand"].isNull());
    assert(manager.setUserEnabled("modbus", false));
    manager.features_[4].userEnabled = true;
    assert(!manager.shouldEnable("modbus") && !manager.hasPendingRestart());
    assert(manager.estimateFlashKB() == 44 && manager.estimateRamB() == 100);
}

static void highestBitRoundTrip() {
    saved(false);
    Manager manager;
    FastBee::useProductionRegistry = true;
    manager.generateDefaults();
    FastBee::useProductionRegistry = false;
    const char* order[] = {"webServer", "mdns", "lcd", "neopixel", "sevenSegment", "ds18b20",
        "modbus", "ruleScript", "lcdGb2312", "irRemote", "rfid", "ioExpander", "i2cSensors",
        "rfLearn", "ds1302", "lcd1602", "commandScript", "mqtts", "deviceControl", "screenPanel",
        "ota", "otaFs", "logViewer", "fileLogging", "userAdmin", "ble", "ethernet", "cellular",
        "audio", "voiceChat"
#if FASTBEE_ENABLE_WIFI_CSI
        , "wifiCsi"
#elif FASTBEE_ENABLE_ESP_NOW
        , "espNow"
#elif FASTBEE_ENABLE_SD_AUDIO && FASTBEE_ENABLE_SD_BACKGROUND
        , "sdBackground", "sdAudio"
#elif FASTBEE_MODBUS_SLAVE_ENABLE
        , "modbusSlave", "uartFrames"
#elif FASTBEE_ENABLE_LORA_UART
        , "uartFrames", "loraUart"
#elif FASTBEE_ENABLE_ROBOT_CONSOLE
        , "robot"
#if FASTBEE_ENABLE_MICRO_ROS
        , "microRos"
#endif
#endif
    };
    assert(manager.featureCount() == sizeof(order) / sizeof(*order));
    for (size_t i = 0; i < manager.featureCount(); ++i) {
        assert(strcmp(manager.getFeatureAt(i)->key, order[i]) == 0);
    }
    char keys[Manager::kMaxFeatures][12]{};
    for (size_t i = manager.featureCount(); i < Manager::kMaxFeatures; ++i) {
        snprintf(keys[i], sizeof(keys[i]), "extra%u", unsigned(i));
        manager.registerFeature({keys[i], "Extra", "test", 0, 0, true, false, nullptr, nullptr, 0});
    }
    assert(manager.featureCount() == 32);
    const char* high = manager.getFeatureAt(31)->key;
#if FASTBEE_ENABLE_LORA_UART
    assert(manager.setUserEnabled("uartFrames", true));
#elif FASTBEE_ENABLE_MICRO_ROS
    assert(manager.setUserEnabled("robot", true));
#endif
    assert(manager.setUserEnabled(high, true));
    const auto savedState = manager.captureUserConfig();
    assert((savedState.enabledMask & savedState.explicitMask & (uint32_t{1} << 31)) != 0);
    assert(manager.saveCurrentConfig());
    assert(ConfigStorage::getInstance().stored["features"][high]["enabled"] == true);
    assert(manager.setUserEnabled(high, false) && manager.restoreUserConfig(savedState));
    assert(manager.isUserEnabled(high) && manager.isUserEnabled(manager.getFeatureAt(30)->key) ==
           bool(FASTBEE_ENABLE_LORA_UART || FASTBEE_ENABLE_MICRO_ROS));
    manager.bootFeaturesLatched_ = false;
    manager.latchBootFeatures();
    assert(manager.bootEnabled(31) &&
           manager.bootEnabled(30) == bool(FASTBEE_ENABLE_LORA_UART || FASTBEE_ENABLE_MICRO_ROS));
}

static JsonDocument streamedStatus(Manager& manager) {
    FastBee::FeatureStatusCatalog catalog(manager);
    const size_t length = catalog.measureLength();
    std::string response;
    uint8_t chunk[17];
    while (size_t count = catalog.read(chunk, sizeof(chunk))) {
        response.append(reinterpret_cast<const char*>(chunk), count);
    }
    JsonDocument output;
    assert(length && response.size() == length && !deserializeJson(output, response));
    return output;
}

static bool streamedModbusSelection(Manager& manager) {
    auto output = streamedStatus(manager);
    auto row = output["data"]["features"][3];
    assert(row["key"] == "modbus" && row["userEnabled"].is<bool>());
    assert(row["userEnabled"] == row["active"]);
    return row["userEnabled"];
}

// Deterministic interleaving at the storage boundary, including the retry.
static void failedWriteNeverGrantsAdmission() {
    saved(false);
    static Manager manager;
    assert(manager.loadConfig());
    manager.registerFeature({"modbus", "Modbus", "protocol", 20, 1024,
                             true, false, nullptr, nullptr, 20});
    auto& storage = ConfigStorage::getInstance();
    static unsigned observations = 0;
    storage.duringWrite = [] {
        ++observations;
        if (manager.shouldEnable("modbus") || streamedModbusSelection(manager) || !manager.shouldEnable("mdns")) {
            std::fprintf(stderr, "uncommitted feature visible during storage write\n");
            std::exit(2);
        }
    };
    JsonDocument patch;
    patch["features"]["modbus"]["enabled"] = true;
    patch["features"]["mdns"]["enabled"] = false;
    storage.writable = false;
    assert(manager.updateAndSave(patch) == Manager::ConfigUpdateResult::SAVE_FAILED);
    assert(observations == 2 && !manager.shouldEnable("modbus") && manager.shouldEnable("mdns"));
    assert(!streamedModbusSelection(manager));
    storage.writable = true;
    {
        std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
        Manager::UserConfigSnapshot candidate;
        bool newMDNS = true;
        assert(manager.savePendingUpdate(patch, candidate, &newMDNS) == Manager::ConfigUpdateResult::SAVED);
        assert(!newMDNS && storage.stored["features"]["modbus"]["enabled"] == true);
        // Mirror I/O can still fail here. Unlocked admission and the status
        // serializer must not see a candidate that will be rolled back.
        assert(!manager.shouldEnable("modbus") && !streamedModbusSelection(manager));
        assert(manager.shouldEnable("mdns"));
        assert(manager.saveCurrentConfig());
        assert(storage.stored["features"]["modbus"]["enabled"] == false);
        assert(storage.stored["features"]["mdns"]["enabled"] == true);
    }
    assert(manager.updateAndSave(patch) == Manager::ConfigUpdateResult::SAVED);
    storage.duringWrite = nullptr;
    assert(observations == 5 && manager.shouldEnable("modbus") && !manager.shouldEnable("mdns"));
    assert(streamedModbusSelection(manager));
}

static void transactionAdmission() {
    using Budget = FastBee::SampleBudget;
    auto& manager = Manager::instance();
    saved(true);
    assert(manager.loadConfig());
    auto screen = wideBudget;
    screen.key = "screenPanel";
    screen.dependsOn = nullptr;
    manager.registerFeature(screen);
    JsonDocument candidate;
    candidate["version"] = 1;
    candidate["features"]["screenPanel"]["enabled"] = true;
    uint32_t flash, ram;
    manager.estimateFromJson(candidate, flash, ram);
    assert(ram == manager.estimateRamB() + 69632);
    struct FailedAllocation : ArduinoJson::Allocator {
        void* allocate(size_t) override { return nullptr; }
        void* reallocate(void*, size_t) override { return nullptr; }
        void deallocate(void*) override {}
    } unavailable;
    JsonDocument failedCopy(&unavailable);
    Budget::available = Budget::largest = 65536;
    assert(!FastBee::prepareFeatureWrite(candidate.as<JsonVariantConst>(), failedCopy));
    auto verify = [&](uint32_t available, uint32_t largest, bool expected) {
        Budget::available = available;
        Budget::largest = largest;
        FastBee::ManagedPreflightResult result;
        String error;
        bool ok = FastBee::preflightSection(candidate.as<JsonVariantConst>(), result, error);
        if (ok != expected || result.allowed != expected || result.pendingRestart != expected ||
            (!ok && (error != "CONFIG_MEMORY_PRESSURE" || result.error != error))) {
            std::fprintf(stderr, "unexpected feature admission at %u/%u: %s\n", available, largest, error.c_str());
            std::exit(3);
        }
        assert(!manager.isUserEnabled("screenPanel") && manager.shouldEnable("ioExpander"));
    };
    for (int delta : {-1, 0, 1}) {
        verify(77824 + delta, 16384, true);
        verify(Budget::GUARD8_SEVERE_DRAM_FREE + delta, 4096, delta >= 0);
        verify(65536, Budget::GUARD8_SEVERE_LARGEST_BLOCK + delta, delta >= 0);
    }
    candidate["features"]["ioExpander"]["enabled"] = false;
    verify(65536, 3071, false);
    verify(65536, 16384, true);

    // Heap may fragment between an allowed preflight and the actual write.
    auto& stored = ConfigStorage::getInstance().stored;
    String error;
    Budget::largest = 3071;
    auto rejected = FastBee::applySection(candidate.as<JsonVariantConst>(), error);
    assert(rejected.status == FastBee::ManagedAdapterApplyStatus::SaveFailed);
    assert(rejected.error == "CONFIG_MEMORY_PRESSURE" && !rejected.pendingRestart);
    assert(stored["features"]["screenPanel"].isNull() && manager.shouldEnable("ioExpander"));
    Budget::largest = 16384;
    auto applied = FastBee::applySection(candidate.as<JsonVariantConst>(), error);
    assert(applied.status == FastBee::ManagedAdapterApplyStatus::PendingRestart && applied.pendingRestart);
    assert(manager.isUserEnabled("screenPanel") && !manager.isUserEnabled("ioExpander"));
    // Only the I2C owners retain their boot gate. Admission is not proof of a running display.
    assert(manager.shouldEnable("ioExpander") && manager.hasPendingRestart());
    JsonDocument controlled;
    assert(controlled.set(stored.as<JsonVariantConst>()));

    // The ordinary entry uses the same manager without the controlled restart response.
    saved(true);
    assert(manager.loadConfig());
    manager.registerFeature(screen);
    assert(manager.updateAndSave(candidate) == Manager::ConfigUpdateResult::SAVED);
    assert(stored["features"] == controlled["features"]);
}

static void managedFeatureRoundTrip() {
    auto& manager = Manager::instance();
    saved(false);
    assert(manager.loadConfig());
    auto& storage = ConfigStorage::getInstance();
    FastBee::SampleBudget::available = FastBee::SampleBudget::largest = 65536;
    for (const auto& bundle : kFeatureBundles) {
        manager.registerFeature({bundle.primary, "Parent", "system", 1, 64, true, false});
        manager.registerFeature({bundle.member, nullptr, "system", 1, 64, true, false, nullptr, bundle.primary});
    }
    manager.registerFeature({"modbus", "Modbus", "protocol", 1, 64, false, false});
    manager.registerFeature({"voiceChat", "Voice", "system", 1, 64, false, false, nullptr, "audio"});
    for (const char* key : {"modbus", "voiceChat"}) {
        manager.findFeature(key)->userEnabled = true;  // choice from the previous larger build
        assert(!manager.shouldEnable(key));
    }
    assert(manager.saveCurrentConfig());
    String error;
    for (bool enable : {true, false}) {
        JsonDocument candidate;
        assert(candidate.set(storage.stored.as<JsonVariantConst>()));
        for (const auto& bundle : kFeatureBundles) candidate["features"][bundle.primary]["enabled"] = enable;
        assert(FastBee::validateSection(candidate.as<JsonVariantConst>(), error));
        assert(FastBee::normalizeCandidate(candidate, error));
        FastBee::Graph graph;
        assert(graph.features.set(candidate.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, false)); // imports remain strict
        assert(FastBee::validateFeatures(graph, error, true));
        assert(!graph.feature("modbus") && !graph.feature("voiceChat"));
        for (const auto& bundle : kFeatureBundles) {
            assert(candidate["features"][bundle.member]["enabled"] == enable);
            assert(graph.feature(bundle.member) == enable);
            assert(manager.isUserEnabled(bundle.primary) != enable);
            assert(storage.stored["features"][bundle.member]["enabled"] != enable);
        }
        auto result = FastBee::applySection(candidate.as<JsonVariantConst>(), error);
        assert(result.status == FastBee::ManagedAdapterApplyStatus::PendingRestart);
        FastBee::stripFeatureGenerationMetadata(candidate.as<JsonVariant>());
        assert(FastBee::jsonSubset(candidate.as<JsonVariantConst>(), storage.stored.as<JsonVariantConst>()));
        for (const char* key : {"modbus", "voiceChat"}) {
            assert(storage.stored["features"][key]["enabled"] == true);
            assert(manager.isUserEnabled(key) && !manager.shouldEnable(key));
        }
        candidate["features"]["commandScript"]["enabled"] = !enable;
        assert(!FastBee::jsonSubset(candidate.as<JsonVariantConst>(), storage.stored.as<JsonVariantConst>()));
    }
    for (const char* key : {"commandScript", "modbus", "notAFeature", "camera"}) {
        JsonDocument rejected;
        assert(rejected.set(storage.stored.as<JsonVariantConst>()));
        rejected["features"][key]["enabled"] = !manager.isUserEnabled(key);
        auto result = FastBee::applySection(rejected.as<JsonVariantConst>(), error);
        assert(result.status == FastBee::ManagedAdapterApplyStatus::Rejected);
        assert(!manager.isUserEnabled("commandScript") && manager.isUserEnabled("modbus"));
    }

    // A full replacement may carry the previous voice setting when the
    // caller changes only audio. An actual request to enable voice with
    // audio disabled must still fail, including at the direct save entry.
    saved(false);
    assert(manager.loadConfig());
    manager.registerFeature({"audio", "Audio", "system", 1, 64, true, false});
    manager.registerFeature({"voiceChat", "Voice", "system", 1, 64, true, false, nullptr, "audio"});
    JsonDocument audio;
    audio["features"]["audio"]["enabled"] = true;
    audio["features"]["voiceChat"]["enabled"] = true;
    assert(manager.updateAndSave(audio) == Manager::ConfigUpdateResult::SAVED);
    assert(audio.set(storage.stored.as<JsonVariantConst>()));
    audio["features"]["audio"]["enabled"] = false;
    assert(manager.updateAndSave(audio) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    assert(FastBee::validateSection(audio.as<JsonVariantConst>(), error));
    assert(FastBee::normalizeCandidate(audio, error));
    assert(audio["features"]["voiceChat"]["enabled"] == false);
    assert(manager.isUserEnabled("voiceChat") && manager.isUserEnabled("audio"));
    assert(FastBee::applySection(audio.as<JsonVariantConst>(), error).status ==
           FastBee::ManagedAdapterApplyStatus::PendingRestart);
    assert(!manager.isUserEnabled("voiceChat") && !manager.isUserEnabled("audio"));
    audio["features"]["voiceChat"]["enabled"] = true;
    assert(!FastBee::normalizeCandidate(audio, error));
    assert(FastBee::applySection(audio.as<JsonVariantConst>(), error).status ==
           FastBee::ManagedAdapterApplyStatus::Rejected);
    assert(storage.stored["features"]["voiceChat"]["enabled"] == false);

    for (bool previous : {false, true}) {
        saved(false);
        storage.stored["features"]["camera"]["enabled"] = previous;
        assert(manager.loadConfig());
        JsonDocument replacement;
        assert(replacement.set(storage.stored.as<JsonVariantConst>()));
        replacement["features"]["ioExpander"]["enabled"] = true;
        FastBee::Graph graph;
        assert(graph.features.set(replacement.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, false));
        assert(FastBee::validateFeatures(graph, error, true) && !graph.feature("camera"));
        assert(FastBee::applySection(replacement.as<JsonVariantConst>(), error).status ==
               FastBee::ManagedAdapterApplyStatus::PendingRestart);
        assert(!manager.shouldEnable("camera") && !manager.isUserEnabled("camera"));
        replacement["features"]["camera"]["enabled"] = !previous;
        assert(graph.features.set(replacement.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, true));
        assert(FastBee::applySection(replacement.as<JsonVariantConst>(), error).status ==
               FastBee::ManagedAdapterApplyStatus::Rejected);
        assert(storage.stored["features"]["camera"]["enabled"] == previous);
    }
}

static void radioFeature(const char* key) {
    auto& manager = freshManager();
    auto& storage = ConfigStorage::getInstance();
    FastBee::useProductionRegistry = true;
    saved(false);
    const char* other = !strcmp(key, "wifiCsi") ? "espNow" : "wifiCsi";
    storage.stored["features"][other]["enabled"] = true;
    assert(manager.loadConfig());
    assert(!manager.shouldEnable(other) && manager.matchesDormantRadioChoice(other, true));
    assert(!manager.shouldEnable(key) && !manager.isUserEnabled(key));
    storage.stored["features"][key]["enabled"] = true;
    storage.stored["features"][key]["start"] = true;
    assert(manager.loadConfig() && !manager.isUserEnabled(key));
    assert(!manager.matchesDormantRadioChoice(key, true));
    String error;
    JsonDocument request;
    request["features"]["mdns"]["enabled"] = false;
    request["features"][key]["enabled"] = "true";
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    assert(manager.isUserEnabled("mdns"));
    request["features"][key]["enabled"] = true;
    request["version"] = 1;
    FastBee::Graph graph;
    assert(graph.features.set(request.as<JsonVariantConst>()));
    assert(!FastBee::validateFeatures(graph, error, true));
    assert(!FastBee::validateSection(request.as<JsonVariantConst>(), error));
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
#if FASTBEE_ENABLE_WIFI_CSI
    using FastBee::WifiCsiService::cancellations;
#else
    using FastBee::EspNowService::cancellations;
#endif
    assert(manager.featureCount() == 31 && storage.stored["features"][key]["enabled"] == false);
    auto* slot = manager.findFeature(key);
    assert(slot && slot->meta.compiled && slot->meta.minDramKB == 48 && !slot->meta.requiresRestart);
    assert(slot->meta.flashKB == (FASTBEE_ENABLE_ESP_NOW ? 32 : 96));
    assert(slot->meta.ramB == (FASTBEE_ENABLE_ESP_NOW ? 8192 : 16384));
    Manager::UserConfigSnapshot pending;
    assert(!manager.previewUserConfig(request, pending)); // managed preview cannot authorize a session
    request["features"]["webServer"]["enabled"] = false;
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    request["features"]["webServer"]["enabled"] = true;
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::SAVED);
    assert(manager.isUserEnabled(key) && !manager.shouldEnable(key));
    manager.setNetworkReady(true);
    slot->budgetPassed = false;
    assert(!manager.shouldEnable(key) && manager.isUserEnabled(key));
    slot->budgetPassed = true;
    assert(manager.shouldEnable(key));
    JsonDocument status;
    assert(manager.getFeatureStatusJson(30, status.to<JsonObject>()));
    assert(status["key"] == key && status["onDemand"] == true);
    assert(status["activeMeaning"] == "admission_only" && status["instanceObserved"] == false);
    FastBee::FeatureStatusCatalog catalog(manager);
    const auto length = catalog.measureLength();
    std::string response;
    uint8_t bytes[47];
    while (size_t count = catalog.read(bytes, sizeof(bytes))) {
        response.append(reinterpret_cast<const char*>(bytes), count);
    }
    assert(length && length == response.size() && !deserializeJson(status, response));
    const auto row = status["data"]["features"][30].as<JsonObjectConst>();
    assert(row["key"] == key && row["active"] == true && row["onDemand"] == true);
    request["features"][other]["enabled"] = true;
    assert(FastBee::validateSection(request.as<JsonVariantConst>(), error));
    request["features"][other]["enabled"] = false;
    assert(!FastBee::validateSection(request.as<JsonVariantConst>(), error));
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    request["features"][other]["enabled"] = true;
    assert(storage.stored["features"][other]["enabled"] == true && !manager.shouldEnable(other));
    const auto before = cancellations;
    manager.setRuntimeDisabled(key, "pressure");
    assert(cancellations == before + 1 && !manager.shouldEnable(key));
    manager.clearRuntimeDisabled(key);
    request["features"][key]["enabled"] = false;
    assert(!FastBee::validateSection(request.as<JsonVariantConst>(), error));
    storage.writable = false;
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::SAVE_FAILED);
    storage.writable = true;
    assert(manager.savePendingUpdate(request, pending) == Manager::ConfigUpdateResult::SAVED);
    assert(cancellations == before + 1 && manager.shouldEnable(key));
    assert(manager.restoreUserConfig(pending));
    assert(cancellations == before + 2 && !manager.shouldEnable(key));
    assert(manager.setUserEnabled(key, true));
    assert(manager.setUserEnabled("webServer", false));
    assert(cancellations == before + 3 && !manager.shouldEnable(key));
#else
    assert(manager.featureCount() == 30 + FASTBEE_ENABLE_SD_AUDIO + FASTBEE_ENABLE_SD_BACKGROUND +
           FASTBEE_MODBUS_SLAVE_ENABLE + FASTBEE_ENABLE_UART_FRAMES + FASTBEE_ENABLE_LORA_UART +
           FASTBEE_ENABLE_ROBOT_CONSOLE + FASTBEE_ENABLE_MICRO_ROS);
    assert(!manager.setUserEnabled(key, true));
    assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    for (bool prior : {true, false}) {
        saved(false);
        storage.stored["features"][key]["enabled"] = prior;
        assert(manager.loadConfig());
        assert(!manager.isUserEnabled(key) && !manager.shouldEnable(key));
        assert(manager.matchesDormantRadioChoice(key, prior));
        request["features"][key]["enabled"] = prior;
        assert(graph.features.set(request.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, false));
        assert(FastBee::validateFeatures(graph, error, true) && !graph.feature(key));
        assert(FastBee::validateSection(request.as<JsonVariantConst>(), error));
        assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::SAVED);
        request["features"][key]["enabled"] = !prior;
        assert(!FastBee::validateSection(request.as<JsonVariantConst>(), error));
        assert(manager.updateAndSave(request) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
        assert(storage.stored["features"][key]["enabled"] == prior);
        assert(manager.resetToDefaults() && manager.saveCurrentConfig());
        assert(storage.stored["features"][key].isNull());
    }
#endif
    FastBee::useProductionRegistry = false;
}

#if !FASTBEE_ENABLE_WIFI_CSI && !FASTBEE_ENABLE_ESP_NOW
static void rejectManagedChange(Manager& manager, const char* key, bool enabled) {
    JsonDocument request;
    request["version"] = 1;
    request["features"]["mdns"]["enabled"] = !manager.isUserEnabled("mdns");
    request["features"][key]["enabled"] = enabled;
    const auto before = manager.captureUserConfig();
    auto& stored = ConfigStorage::getInstance().stored;
    JsonDocument original;
    assert(original.set(stored.as<JsonVariantConst>()));
    String error;
    Manager::UserConfigSnapshot pending;
    assert(!manager.previewUserConfig(request, pending));
    assert(!FastBee::validateSection(request.as<JsonVariantConst>(), error));
    if (manager.findFeature(key)) assert(error == "LOCAL_CONFIG_REQUIRED");
    for (const bool preserve : {false, true}) {
        FastBee::Graph graph;
        assert(graph.features.set(request.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, preserve));
    }
    assert(FastBee::applySection(request.as<JsonVariantConst>(), error).status ==
           FastBee::ManagedAdapterApplyStatus::Rejected);
    assert(stored.as<JsonVariantConst>() == original.as<JsonVariantConst>());
    assert(manager.captureUserConfig().enabledMask == before.enabledMask);
    assert(manager.captureUserConfig().explicitMask == before.explicitMask);
}

#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
static void restartExtension(const char* key, const char* parent) {
    FastBee::useProductionRegistry = true;
    auto& storage = ConfigStorage::getInstance();
    auto& budget = FastBee::FeatureBudgetRegistry::instance();
    saved(false);
    auto boot = []() -> Manager& {
        auto& mgr = freshManager();
        mgr.setNetworkReady(true);
        assert(mgr.loadConfig());
        return mgr;
    };
    auto verify = [key](Manager& mgr, bool booted, bool selected, bool pending, const char* admission) {
        auto* slot = mgr.findFeature(key);
        assert(slot && slot->meta.compiled && slot->meta.requiresRestart);
        JsonDocument row;
        assert(mgr.getFeatureStatusJson(slot - mgr.features_, row.to<JsonObject>()));
        assert(row["bootEnabled"] == booted && row["userEnabled"] == selected);
        assert(row["pendingRestart"] == pending && row["admissionState"] == admission);
        assert(mgr.hasPendingRestart() == pending);
        const bool active = !strcmp(admission, "admitted");
        assert(row["active"] == active && mgr.shouldEnable(key) == active);
    };
    JsonDocument on, off;
    on["features"][key]["enabled"] = true;
    off["features"][key]["enabled"] = false;
    if (parent) on["features"][parent]["enabled"] = true;
    auto& first = boot();
    verify(first, false, false, false, "user_disabled");
    rejectManagedChange(first, key, true);
    assert(first.updateAndSave(on) == Manager::ConfigUpdateResult::SAVED);
    verify(first, false, true, true, "restart_required");
    assert(first.loadConfig());
    verify(first, false, true, true, "restart_required");

    auto& live = boot();
    verify(live, true, true, false, "admitted");
    rejectManagedChange(live, key, false);
    budget.denied = key;
    live.syncBudgetState();
    verify(live, true, true, false, "budget_denied");
    budget.denied = nullptr;
    live.syncBudgetState();
    live.setRuntimeDisabled(key, "pressure");
    verify(live, true, true, false, "runtime_disabled");
    live.clearRuntimeDisabled(key);
    storage.writable = false;
    assert(live.updateAndSave(off) == Manager::ConfigUpdateResult::SAVE_FAILED);
    assert(!live.resetToDefaults());
    storage.writable = true;
    verify(live, true, true, false, "admitted");
    // No driver poll occurs between the two acknowledged saves.
    assert(live.updateAndSave(off) == Manager::ConfigUpdateResult::SAVED);
    assert(live.updateAndSave(on) == Manager::ConfigUpdateResult::SAVED);
    verify(live, true, true, true, "restart_required");
    assert(storage.stored["features"][key]["enabled"] == true && live.loadConfig());
    verify(live, true, true, true, "restart_required");

    auto& direct = boot();
    verify(direct, true, true, false, "admitted");
    const auto previous = direct.captureUserConfig();
    assert(direct.setUserEnabled(key, false));
    verify(direct, true, false, true, "user_disabled");
    assert(direct.restoreUserConfig(previous));
    verify(direct, true, true, true, "restart_required");

    auto& reloaded = boot();
    storage.stored["features"][key]["enabled"] = false;
    assert(reloaded.loadConfig());
    storage.stored["features"][key]["enabled"] = true;
    assert(reloaded.loadConfig());
    verify(reloaded, true, true, true, "restart_required");
    if (parent) {
        auto& dependent = boot();
        assert(dependent.setUserEnabled(parent, false));
        assert(!dependent.isUserEnabled(key));
        assert(dependent.restoreUserConfig(previous));
        verify(dependent, true, true, true, "restart_required");
    }
    auto& reset = boot();
    assert(reset.resetToDefaults() && reset.restoreUserConfig(previous));
    verify(reset, true, true, true, "restart_required");
    FastBee::useProductionRegistry = false;
}
#elif !FASTBEE_ENABLE_SD_AUDIO
static void trimmedExtensions() {
    FastBee::useProductionRegistry = true;
    FastBee::SampleBudget::available = FastBee::SampleBudget::largest = 65536;
    auto& manager = freshManager();
    auto& storage = ConfigStorage::getInstance();
    saved(false);
    assert(manager.loadConfig() && manager.featureCount() == 30);
    assert(!Manager::isLocalExtension(nullptr) && !Manager::isLocalExtension("mdns"));
    assert(!manager.matchesDormantExtensionChoice(nullptr, false));
    assert(Manager::isLocalExtension("ble") && !manager.findFeature("ble")->meta.compiled);
    assert(!manager.shouldEnable("ble") && !manager.isUserEnabled("ble"));
    rejectManagedChange(manager, "ble", true);
    const char* const trimmed[] = {"modbusSlave", "uartFrames", "loraUart", "sdBackground", "sdAudio"
#if defined(CONFIG_IDF_TARGET_ESP32S3)
        , "robot", "microRos"
#endif
    };
    // Complementary patterns exercise every dormant bit in both directions,
    // including the transition from true to false on a reload of the same manager.
    for (unsigned mask : {0x55U, 0x2aU}) {
        saved(false);
        storage.stored["features"]["ble"]["enabled"] = true;
        unsigned bit = 1;
        for (const char* key : trimmed) {
            storage.stored["features"][key]["enabled"] = bool(mask & bit);
            bit <<= 1;
        }
        assert(manager.loadConfig() && manager.featureCount() == 30);
        assert(manager.isUserEnabled("ble") && !manager.shouldEnable("ble"));
        rejectManagedChange(manager, "ble", false);
        JsonDocument patch;
        patch["version"] = 1;
        patch["features"]["mdns"]["enabled"] = false;
        bit = 1;
        for (const char* key : trimmed) {
            const bool prior = mask & bit;
            bit <<= 1;
            assert(Manager::isLocalExtension(key) && !manager.findFeature(key));
            assert(!manager.setUserEnabled(key, true) && !manager.isUserEnabled(key));
            assert(!manager.shouldEnable(key) && !manager.hasExplicitSetting(key));
            assert(manager.matchesDormantExtensionChoice(key, prior));
            assert(!manager.matchesDormantExtensionChoice(key, !prior));
            rejectManagedChange(manager, key, !prior);
            patch["features"][key]["enabled"] = !prior;
            assert(manager.updateAndSave(patch) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
            patch["features"][key]["enabled"] = prior;
            patch["features"][key]["start"] = true;
            assert(manager.updateAndSave(patch) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
            patch["features"][key].remove("start");
        }
        assert(manager.isUserEnabled("mdns"));
        String error;
        FastBee::Graph graph;
        assert(graph.features.set(patch.as<JsonVariantConst>()));
        assert(!FastBee::validateFeatures(graph, error, false));
        assert(FastBee::validateFeatures(graph, error, true));
        assert(FastBee::applySection(patch.as<JsonVariantConst>(), error).status ==
               FastBee::ManagedAdapterApplyStatus::PendingRestart);
        Manager reboot;
        assert(reboot.loadConfig() && !reboot.isUserEnabled("mdns"));
        assert(reboot.isUserEnabled("ble") && !reboot.shouldEnable("ble"));
        for (const char* key : trimmed) {
            const bool prior = patch["features"][key]["enabled"].as<bool>();
            assert(storage.stored["features"][key]["enabled"].is<bool>());
            assert(storage.stored["features"][key]["enabled"] == prior);
            assert(reboot.matchesDormantExtensionChoice(key, prior));
            assert(!reboot.shouldEnable(key) && !graph.feature(key));
        }
    }
    saved(false);
    storage.stored["features"]["sdAudio"]["enabled"] = "true";
    storage.stored["features"]["uartFrames"]["enabled"] = true;
    storage.stored["features"]["uartFrames"]["start"] = true;
    assert(manager.loadConfig() && manager.saveCurrentConfig());
    for (const char* key : trimmed) {
        assert(!manager.matchesDormantExtensionChoice(key, true));
        assert(!manager.matchesDormantExtensionChoice(key, false));
        assert(storage.stored["features"][key].isNull());
    }
    storage.stored["features"]["sdAudio"]["enabled"] = true;
    assert(manager.loadConfig() && manager.matchesDormantExtensionChoice("sdAudio", true));
    assert(manager.resetToDefaults() && manager.saveCurrentConfig());
    assert(!manager.matchesDormantExtensionChoice("sdAudio", true));
    assert(storage.stored["features"]["sdAudio"].isNull());
    FastBee::useProductionRegistry = false;
}
#else
static void mediaExtensions() {
    static_assert(std::is_same_v<Manager::AdmissionFlag, std::atomic<bool>>);
    FastBee::useProductionRegistry = true;
    FastBee::SampleBudget::available = FastBee::SampleBudget::largest = 65536;
    auto& manager = freshManager();
    auto& budget = FastBee::FeatureBudgetRegistry::instance();
    auto& audio = FastBee::AudioService::instance();
    auto& storage = ConfigStorage::getInstance();
    saved(false);
    budget.queries = 0;
    budget.limit = Manager::kMaxFeatures;  // Reentry during syncBudgetState fails immediately.
    const auto audioStops = audio.stops;
    assert(!manager.shouldEnable("sdAudio"));
    assert(budget.queries == Manager::kMaxFeatures && audio.stops > audioStops);
    assert(!manager.shouldEnable("sdBackground"));
    budget.limit = 0;
    assert(manager.loadConfig() && manager.featureCount() == 32);
    for (const char* key : {"sdAudio", "sdBackground"}) {
        assert(manager.findFeature(key)->meta.compiled && !manager.isUserEnabled(key));
        assert(!manager.shouldEnable(key) && storage.stored["features"][key]["enabled"] == false);
        rejectManagedChange(manager, key, true);
    }
    assert(!manager.setUserEnabled("sdBackground", true));
    JsonDocument local;
    local["features"]["sdAudio"]["enabled"] = true;
    local["features"]["sdBackground"]["enabled"] = true;
    local["features"]["screenPanel"]["enabled"] = true;
    storage.writable = false;
    assert(manager.updateAndSave(local) == Manager::ConfigUpdateResult::SAVE_FAILED);
    assert(!manager.shouldEnable("sdAudio") && !manager.shouldEnable("sdBackground"));
    storage.writable = true;
    assert(manager.updateAndSave(local) == Manager::ConfigUpdateResult::SAVED);
    assert(manager.loadConfig() && manager.shouldEnable("sdAudio") && manager.shouldEnable("sdBackground"));
    rejectManagedChange(manager, "sdAudio", false);
    rejectManagedChange(manager, "sdBackground", false);
    JsonDocument status;
    audio.playing = true;
    assert(manager.getFeatureStatusJson(31, status.to<JsonObject>()));
    assert(status["sdPlaybackActive"] == true && status["sdMediaState"] == "playing");
    assert(manager.getFeatureStatusJson(30, status.as<JsonObject>()));
    assert(status["sdPlaybackActive"].isNull() && status["sdMediaState"] == "unmounted");
    budget.denied = "sdAudio";
    manager.syncBudgetState();
    assert(!audio.playing && !manager.shouldEnable("sdAudio") && manager.isUserEnabled("sdAudio"));
    budget.denied = nullptr;
    manager.syncBudgetState();
    assert(manager.shouldEnable("sdAudio") && !audio.playing);
    audio.playing = true;
    manager.setRuntimeDisabled("sdAudio", "pressure");
    assert(!audio.playing && !manager.shouldEnable("sdAudio"));
    manager.clearRuntimeDisabled("sdAudio");
    assert(!audio.playing && manager.shouldEnable("sdAudio"));
    audio.playing = true;
    assert(manager.setUserEnabled("sdAudio", false) && !audio.playing);
    auto stops = FastBee::Screen::SdBackground::stops;
    manager.setRuntimeDisabled("sdBackground", "pressure");
    manager.clearRuntimeDisabled("sdBackground");
    assert(manager.shouldEnable("sdBackground") && FastBee::Screen::SdBackground::stops > stops);
    stops = FastBee::Screen::SdBackground::stops;
    assert(manager.setUserEnabled("screenPanel", false) && !manager.shouldEnable("sdBackground"));
    assert(FastBee::Screen::SdBackground::stops > stops);
    assert(manager.saveCurrentConfig());
    Manager reboot;
    assert(reboot.loadConfig() && !reboot.shouldEnable("sdAudio") && !reboot.shouldEnable("sdBackground"));
    FastBee::useProductionRegistry = false;
}
#endif
#endif

#if FASTBEE_ENABLE_ROBOT_CONSOLE
static void robotAdmission() {
    FastBee::useProductionRegistry = true;
    auto& stored = ConfigStorage::getInstance().stored;
    saved(false);
    stored["features"]["robot"]["enabled"] = true;
    stored["features"]["robot"]["start"] = true;
    stored["features"]["microRos"]["enabled"] = true;
    auto& first = freshManager();
    assert(first.loadConfig() && !first.isUserEnabled("robot") && !first.isUserEnabled("microRos"));
    const auto& robot = *first.getFeatureAt(30);
    assert(!robot.defaultEnabled && !robot.dependsOn && !robot.requiresNetwork && robot.requiresRestart);
    assert(robot.ramB == 20480 && robot.minDramKB == 45);
    JsonDocument patch;
    patch["features"]["mdns"]["enabled"] = false;
#if FASTBEE_ENABLE_MICRO_ROS
    const auto& ros = *first.getFeatureAt(31);
    assert(!ros.defaultEnabled && !strcmp(ros.dependsOn, "robot") && ros.requiresRestart);
    assert(ros.requiresNetwork == bool(FASTBEE_ENABLE_MICRO_ROS_UDP));
    assert(ros.ramB == 65536 && ros.minDramKB == 109);
    assert(!first.setUserEnabled("microRos", true));
    patch["features"]["microRos"]["enabled"] = true;
    assert(first.updateAndSave(patch) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    assert(first.isUserEnabled("mdns") && stored["features"]["mdns"]["enabled"] == true);
    patch["features"]["robot"]["enabled"] = false;
    assert(first.updateAndSave(patch) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
#else
    assert(!first.findFeature("microRos") && !first.setUserEnabled("microRos", true));
    assert(first.matchesDormantExtensionChoice("microRos", true));
    patch["features"]["microRos"]["enabled"] = false;
    assert(first.updateAndSave(patch) == Manager::ConfigUpdateResult::NO_VALID_ENTRIES);
    patch["features"].remove("microRos");
#endif
    patch["features"]["robot"]["enabled"] = true;
    assert(first.updateAndSave(patch) == Manager::ConfigUpdateResult::SAVED);
    assert(first.hasPendingRestart() && !first.shouldEnable("robot") && !first.shouldEnable("microRos"));
    assert(stored["features"]["microRos"]["enabled"] == true);
    auto& live = freshManager();
    assert(live.loadConfig() && live.shouldEnable("robot") && !live.networkReady());
#if FASTBEE_ENABLE_MICRO_ROS
    assert(live.shouldEnable("microRos") == bool(FASTBEE_ENABLE_MICRO_ROS_SERIAL));
#endif
    live.setNetworkReady(true);
    assert(live.shouldEnable("microRos") == bool(FASTBEE_ENABLE_MICRO_ROS));
    const auto status = streamedStatus(live);
    const auto rows = status["data"]["features"].as<JsonArrayConst>();
    assert(rows.size() == 31 + FASTBEE_ENABLE_MICRO_ROS);
    assert(rows[30]["key"] == "robot" && rows[30]["active"] == true);
    assert(rows[30]["activeMeaning"] == "admission_only" && rows[30]["instanceObserved"] == false);
#if FASTBEE_ENABLE_MICRO_ROS
    assert(rows[31]["key"] == "microRos" && rows[31]["dependsOn"] == "robot");
    assert(rows[31]["ramB"] == 65536 && rows[31]["active"] == true);
#endif
    auto& budget = FastBee::FeatureBudgetRegistry::instance();
    budget.denied = "robot";
    live.syncBudgetState();
    assert(live.isUserEnabled("robot") && !live.shouldEnable("robot") && !live.shouldEnable("microRos"));
    budget.denied = "microRos";
    live.syncBudgetState();
    assert(live.shouldEnable("robot") && !live.shouldEnable("microRos"));
    budget.denied = nullptr;
    live.syncBudgetState();
#if FASTBEE_ENABLE_MICRO_ROS
    assert(live.shouldEnable("microRos"));
    live.setNetworkReady(false);
    assert(live.shouldEnable("robot") && live.shouldEnable("microRos") == bool(FASTBEE_ENABLE_MICRO_ROS_SERIAL));
    live.setNetworkReady(true);
    patch.clear();
    patch["features"]["microRos"]["enabled"] = false;
    assert(live.updateAndSave(patch) == Manager::ConfigUpdateResult::SAVED);
    assert(!live.shouldEnable("microRos") && live.shouldEnable("robot"));
    assert(stored["features"]["microRos"]["enabled"] == false && stored["features"]["robot"]["enabled"] == true);
#endif
    FastBee::useProductionRegistry = false;
}
#endif

int main() {
#if FASTBEE_CUSTOM_FEATURES
#if !FASTBEE_ENABLE_ROBOT_PREVIEW
    static_assert(Manager::kReasonSlots < 16);
#endif
    FastBee::useProductionRegistry = true;
    Manager first, second;
    first.generateDefaults();
    second.generateDefaults();
    assert(first.count_ == 30 + FASTBEE_ENABLE_ROBOT_CONSOLE + FASTBEE_ENABLE_MICRO_ROS);
    assert(second.count_ == first.count_);
    for (size_t i = 0; i < first.count_; ++i) {
        const auto& feature = first.features_[i];
        assert(bool(feature.runtimeReason) == feature.meta.compiled);
        std::string reason = std::string(feature.meta.key) + std::string(120, 'x');
        first.setRuntimeDisabled(feature.meta.key, reason.c_str());
        assert(bool(feature.runtimeDisabled) == feature.meta.compiled);
    }
    for (size_t i = 0; i < first.count_; ++i) {
        const auto& feature = first.features_[i];
        if (!feature.meta.compiled) continue;
        assert(std::strlen(feature.runtimeReason) == 95);
        assert(std::string(feature.runtimeReason).find(feature.meta.key) == 0);
        assert(second.features_[i].runtimeReason[0] == '\0');
        first.clearRuntimeDisabled(feature.meta.key);
        assert(feature.runtimeReason[0] == '\0');
    }
#if !FASTBEE_ENABLE_ROBOT_PREVIEW
    assert(!first.setUserEnabled("modbus", true));
    JsonDocument mixed;
    mixed["features"]["ds18b20"]["enabled"] = true;
    mixed["features"]["modbus"]["enabled"] = true;
    assert(!first.updateFromJson(mixed) && !first.isUserEnabled("ds18b20"));
    first.findFeature("modbus")->userEnabled = true; // an existing dormant choice
    assert(first.updateFromJson(mixed) && first.isUserEnabled("ds18b20"));
    assert(first.isUserEnabled("modbus") && !first.shouldEnable("modbus"));
#endif
    FastBee::useProductionRegistry = false;
#endif
    transactionAdmission();
    managedFeatureRoundTrip();
    highestBitRoundTrip();
    failedWriteNeverGrantsAdmission();
    enabledBootSurvivesDisableAndReload();
    disabledBootStagesEnableAndRollsBackSaveFailure();
    missingAndInvalidInitialConfigLatchSafeDefaults();
    unavailableConfigPreservesBootIntentAndBlocksWritesUntilReload();
    legacyMdnsPersistsWithoutActivatingAnUncompiledFeature();
    dependencyAdmissionIsBoundedAndPreservesIntent();
    instanceStatusDoesNotChangeAdmissionOrRetainOldCounts();
    compiledFlashIsConstantAndRestartChangesIntentOnly();
    retainedDriverReinitAndStatusReuse();
#if !FASTBEE_ENABLE_ESP_NOW
    radioFeature("wifiCsi");
#endif
#if !FASTBEE_ENABLE_WIFI_CSI
    radioFeature("espNow");
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    mediaExtensions();
#elif FASTBEE_ENABLE_BLE
    restartExtension("ble", "webServer");
#elif FASTBEE_MODBUS_SLAVE_ENABLE
    restartExtension("modbusSlave", "modbus");
    restartExtension("uartFrames", nullptr);
#elif FASTBEE_ENABLE_LORA_UART
    restartExtension("uartFrames", nullptr);
    restartExtension("loraUart", "uartFrames");
#elif FASTBEE_ENABLE_ROBOT_CONSOLE
    restartExtension("robot", nullptr);
#if FASTBEE_ENABLE_MICRO_ROS
    restartExtension("microRos", "robot");
#endif
    robotAdmission();
#elif !FASTBEE_ENABLE_WIFI_CSI && !FASTBEE_ENABLE_ESP_NOW
    trimmedExtensions();
#endif
}
