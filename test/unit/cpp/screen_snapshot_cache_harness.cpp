#include <Arduino.h>
#include <ArduinoJson.h>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "core/AsyncExecTypes.h"
#include "core/PointHistory.h"
#define private public
#include "core/ScreenPanelManager.h"
#undef private
#if FASTBEE_ENABLE_CAMERA
#include "screen/ScreenCameraSources.h"
namespace FastBee {
static BoardProfile cameraBoard{};
const BoardProfile& getCompiledBoardProfile() { return cameraBoard; }
const BoardPinProfile* findBoardPin(const BoardProfile&, uint8_t) { return nullptr; }
bool boardPinHasCapabilities(const BoardPinProfile&, uint16_t) { return false; }
}
#endif

inline void convertFromJson(JsonVariantConst value, String& output) {
    output = value.as<std::string>();
}
#include "snapshot_observation_types.inc"
#include "snapshot_motor_types.inc"
struct MotorControlService {
    bool available = false;
    MotorControlState live;
    static MotorControlService& instance() { static MotorControlService s; return s; }
    bool state(const String&, MotorControlState& out) { out = live; return available; }
};


static unsigned poolAllocations = 0;
static size_t freeBytes = 1024U * 1024U, largestBlock = freeBytes;
static bool failPoolAllocation = false;
static std::map<void*, size_t> pools;
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4 };
[[maybe_unused]] static void* heap_caps_malloc(size_t bytes, uint32_t caps) {
    assert(caps == ((FASTBEE_USE_PSRAM ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT));
    ++poolAllocations;
    if (failPoolAllocation) return nullptr;
    void* result = malloc(bytes);
    if (result) pools[result] = bytes;
    return result;
}
[[maybe_unused]] static void* heap_caps_realloc(void* memory, size_t bytes, uint32_t caps) {
    assert(caps == ((FASTBEE_USE_PSRAM ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT));
    ++poolAllocations;
    if (failPoolAllocation) return nullptr;
    void* result = realloc(memory, bytes);
    if (result) { pools.erase(memory); pools[result] = bytes; }
    return result;
}
[[maybe_unused]] static void heap_caps_free(void* memory) { pools.erase(memory); free(memory); }
static size_t heap_caps_get_free_size(uint32_t) { return freeBytes; }
static size_t heap_caps_get_largest_free_block(uint32_t) { return largestBlock; }
static int64_t esp_timer_get_time() { return 60000000; }
enum class NetworkStatus { CONNECTED, DISCONNECTED, CONNECTING, AP_MODE, CONNECTION_FAILED };
struct NetworkInfo { NetworkStatus status = NetworkStatus::CONNECTED; };
struct FBNetworkManager { NetworkInfo getStatusInfo() const { return {}; } };
struct FastBeeFramework {
    static FastBeeFramework* getInstance() { static FastBeeFramework value; return &value; }
    FBNetworkManager* getNetworkManager() { static FBNetworkManager value; return &value; }
};
constexpr int WL_CONNECTED = 3;
struct SnapshotWifi {
    bool online = true;
    int signal = -42;
    int status() const { return online ? WL_CONNECTED : WL_CONNECTED + 1; }
    int RSSI() const { return signal; }
} WiFi;
struct SystemRebooter {
    static bool scheduled;
    static bool isScheduled() { return scheduled; }
};
bool SystemRebooter::scheduled = false;

struct PeriphExecManager {
    std::map<std::string, ObservationSnapshot> observations;
    std::vector<AsyncExecResult> results;
    unsigned observationReads = 0, resultReads = 0;
    bool failResultRead = false;
    ScreenPanelManager* reviseOnRead = nullptr;
    static PeriphExecManager& getInstance() { static PeriphExecManager value; return value; }
    bool getObservation(const String& ref, ObservationSnapshot& out) {
        ++observationReads;
        const auto found = observations.find(ref.c_str());
        if (found == observations.end()) return false;
        out = found->second;
        return true;
    }
    std::vector<ObservationSnapshot> getObservationSnapshots(const std::vector<const char*>& sources) {
        ++observationReads;
        if (reviseOnRead) {
            ++reviseOnRead->_revision;
            reviseOnRead = nullptr;
        }
        std::vector<ObservationSnapshot> copied;
        for (const char* source : sources) {
            const auto found = observations.find(source);
            if (found == observations.end()) continue;
            copied.push_back(found->second);
            copied.back().sourceRef = source;
        }
        return copied;
    }
    std::vector<AsyncExecResult> getRecentResults() {
        ++resultReads;
        if (failResultRead) throw std::bad_alloc();
        return results;
    }
};
namespace FastBee {
struct RemoteResourceManager {
    std::map<std::string, JsonDocument> values;
    unsigned reads = 0;
    bool changeSensorPairOnRead = false;
    static RemoteResourceManager& instance() { static RemoteResourceManager value; return value; }
    bool getValue(const String& ref, JsonObject out) {
        ++reads;
        if (changeSensorPairOnRead) {
            changeSensorPairOnRead = false;
            for (const char* source : {"sensor.temp", "sensor.humidity"}) {
                auto& sample = PeriphExecManager::getInstance().observations[source];
                sample.value = "new"; sample.sampleTimestamp = 456;
            }
        }
        const auto found = values.find(ref.c_str());
        if (found == values.end()) return false;
        out.set(found->second.as<JsonObjectConst>());
        return true;
    }
};
static std::map<std::string, PointHistorySeriesSnapshot> histories;
static unsigned historyReads = 0;
PointHistory& PointHistory::instance() { static PointHistory value; return value; }
bool PointHistory::getSeries(const String& ref, PointHistorySeriesSnapshot& out) const {
    ++historyReads;
    const auto found = histories.find(ref.c_str());
    if (found == histories.end()) return false;
    out = found->second;
    return true;
}
}

static String committed;
static uint32_t committedRevision;
static unsigned loads;
ScreenPanelManager::LayoutRead ScreenPanelManager::loadConfigFile(const String& path, String& json, uint32_t& revision, bool*) const {
    ++loads;
    if (path != CONFIG_FILE || committed.isEmpty()) return LayoutRead::MISSING;
    json = committed; revision = committedRevision;
    return LayoutRead::VALID;
}
void ScreenPanelManager::makeDefaultConfig(JsonDocument& out) { out["factory"] = true; }
#include "screen_snapshot_production.inc"

struct Fixture {
    ScreenPanelManager manager;
    JsonDocument layout;
    std::unique_ptr<ScreenPanelSnapshot> out{new ScreenPanelSnapshot};
    ScreenPanelSnapshotCache cache;
    Fixture() {
        manager._initialized = true;
        manager._mutex = reinterpret_cast<void*>(1);
        strcpy(manager._activePageId, "home");
        assert(!deserializeJson(layout, R"json({"settings":{"brightnessPercent":70,"idleSleepSeconds":0,"themeId":"dark","background":{"presetId":"solid"}},"pages":[
          {"id":"home","title":"Home","logicalWidth":480,"logicalHeight":480,"cards":[
            {"id":"temp","title":"Temperature","kind":"data","visualType":"value","sourceRef":"sensor.temp","unit":"override","rect":{"x":10,"y":20,"w":120,"h":80}},
            {"id":"link","kind":"page-link","visualType":"navigation","pageId":"hidden"}]},
          {"id":"hidden","title":"Hidden","cards":[
            {"id":"weather","kind":"weather","visualType":"weather","sourceRef":"weather.city"},
            {"id":"trend","kind":"chart","visualType":"line","sourceRef":"sensor.temp","historyMode":"recent10","sourceRefs":["sensor.temp","remote.lamp"]},
            {"id":"switch","kind":"control","visualType":"switch","sourceRef":"remote.lamp","controlRef":"rule.lamp"},
            {"id":"restart","kind":"system","visualType":"action","requireConfirmation":true}]}]})json"));
        publish();
        auto& observation = PeriphExecManager::getInstance().observations["sensor.temp"];
        observation.value = "23.5"; observation.unit = "C";
        observation.label = "Temperature"; observation.quality = ObservationQuality::GOOD;
        observation.sampleTimestamp = 123;
        auto& remote = FastBee::RemoteResourceManager::instance().values["remote.lamp"];
        remote["quality"] = "good"; remote["value"] = true; remote["pending"] = false;
        auto& weather = FastBee::RemoteResourceManager::instance().values["weather.city"];
        assert(!deserializeJson(weather, R"json({"quality":"good","updatedMs":123,"unit":"C","weather":{"condition":"sunny","city":"Shanghai","temperature":23.5,"forecast":[{"date":"2026-09-20","condition":"rain","low":19.0,"high":25.0}]}})json"));
        auto& history = FastBee::histories["sensor.temp"];
        history.count = 2; history.samples[0].value = 21; history.samples[1].value = 22;
        history.samples[0].sequence = 1; history.samples[1].sequence = 2;
    }
    void publish() {
        manager._configJson = "";
        serializeJson(layout, manager._configJson);
        ++manager._revision;
    }
    void refresh() { assert(manager.getActiveSnapshot(*out, cache)); }
    void hidden() { strcpy(manager._activePageId, "hidden"); refresh(); }
};

static void reuse() {
    Fixture f;
    f.layout["settings"]["palette"]["text"] = "#ffffff";
    f.layout["settings"]["palette"]["background"] = "#123456";
    f.layout["pages"][0]["palette"]["text"] = "#000000";
    auto temp = f.layout["pages"][0]["cards"][0].as<JsonObject>();
    temp["palette"]["accent"] = "#00fF00";
    temp["highAt"] = 23.5;
    temp["pixelArt"] = "80010000000000000000000000000000000000000000000000000000000000FF";
    temp["highColor"] = "#ff0000";
    f.publish();
    f.refresh();
    assert(f.out->pages[0].palette.mask == (ScreenPanelPalette::TEXT | ScreenPanelPalette::BACKGROUND));
    assert(f.out->pages[0].palette.background == 0x11aa && f.out->pages[0].palette.text == 0);
    assert(f.out->pages[1].palette.text == 0xffff);
    assert(f.cache.rebuildCount() == 1 && f.cache.refreshedCardCount() == 2);
    const auto allocations = poolAllocations;
    const auto hiddenBefore = f.out->cards[2];
    // Same revision must not parse/copy this source again.
    f.manager._configJson = "this would fail deserialization";
    for (unsigned i = 0; i < 100; ++i) f.refresh();
    assert(f.cache.rebuildCount() == 1 && poolAllocations == allocations);
    assert(FastBee::historyReads == 0 && FastBee::RemoteResourceManager::instance().reads == 0);
    assert(PeriphExecManager::getInstance().resultReads == 0);
    assert(memcmp(&hiddenBefore, &f.out->cards[2], sizeof(hiddenBefore)) == 0);
    assert(strcmp(f.out->cards[0].value, "23.5") == 0);
    assert(f.out->cards[0].palette.accent == 0x07e0 && f.out->cards[0].hasHighColor);
    assert(f.out->cards[0].highAt == 23.5f && f.out->cards[0].highColor == 0xf800);
    assert(f.out->cards[0].pixelArt.visible && f.out->cards[0].pixelArt.rows[0] == 0x8001);
    assert(f.out->cards[0].pixelArt.rows[15] == 0x00ff);
    assert(f.out->pageCount == 2 && f.out->cardCount == 6);
}

static void pages() {
    Fixture f;
    for (int i = 2; i < 8; ++i) {
        auto page = f.layout["pages"].add<JsonObject>();
        page["id"] = std::string("page") + std::to_string(i); page["title"] = "Next";
        auto card = page["cards"].add<JsonObject>(); card["id"] = std::string("clock") + std::to_string(i);
        card["kind"] = "clock"; card["visualType"] = "clock";
    }
    const std::string longestId(40, 'x');
    f.layout["pages"][7]["id"] = longestId;
    f.publish(); f.refresh();
    const auto previous = f.out->storage.arena.get();
    const auto allocations = poolAllocations;
    for (int step = 1; step <= 1000; ++step) {
        const int i = step % 8;
        assert(f.manager.setActivePage(*f.out, f.layout["pages"][i]["id"].as<const char*>()));
        f.refresh();
        assert(f.out->activePageIndex == i && f.out->pageCount == 8 && f.out->cardCount == 12);
        assert(f.out->pages[i].firstCard == (i == 0 ? 0 : i == 1 ? 2 : i + 4));
        assert(f.out->pages[i].cardCount == (i == 0 ? 2 : i == 1 ? 4 : 1));
        assert(f.cache.refreshedCardCount() == f.out->pages[i].cardCount);
        assert(strcmp(f.out->pages[i].id, f.manager._activePageId) == 0);
    }
    assert(f.cache.rebuildCount() == 1 && f.out->storage.arena.get() == previous);
    assert(poolAllocations == allocations && PeriphExecManager::getInstance().observationReads == 251);
    assert(strcmp(f.out->pages[7].id, longestId.c_str()) == 0);
    assert(strcmp(f.out->cards[1].targetPageId, "hidden") == 0);
}

static void roundtrips() {
    Fixture f;
    auto back = f.layout["pages"][1]["cards"].add<JsonObject>();
    back["id"] = "back"; back["kind"] = "page-link"; back["visualType"] = "navigation"; back["pageId"] = "home";
    f.publish(); f.refresh();
    auto& lamp = FastBee::RemoteResourceManager::instance().values["remote.lamp"];
    const auto resident = pools.size();
    const auto frameBytes = f.out->storage.bytes;
    unsigned transitions = 0, recoveries = 0;
    auto follow = [&](unsigned index, unsigned target) {
        const auto& link = f.out->cards[index];
        assert(link.kind == ScreenCardKind::PAGE_LINK && !link.controlRef[0] && !link.systemActionId[0]);
        assert(!strcmp(link.pageId, f.out->pages[f.out->activePageIndex].id));
        const auto* arena = f.out->storage.arena.get();
        const auto allocations = poolAllocations;
        assert(!f.manager.setActivePage(*f.out, "deleted"));
        assert(f.manager.setActivePage(*f.out, link.targetPageId));
        // A second tap from the outgoing frame must not undo the first.
        assert(!f.manager.setActivePage(*f.out, link.pageId));
        f.refresh();
        assert(f.out->activePageIndex == target && f.out->revision == f.manager._revision);
        assert(f.cache.refreshedCardCount() == (target ? 5 : 2));
        assert(f.cache.rebuildCount() == 1 + recoveries && f.out->storage.arena.get() == arena);
        assert(poolAllocations == allocations && pools.size() == resident);
        ++transitions;
    };
    for (unsigned cycle = 1; cycle <= 1000; ++cycle) {
        const bool pending = cycle % 2 != 0;
        lamp["pending"] = pending;
        follow(1, 1);
        assert(f.out->cards[4].pending == pending);
        if (cycle % 100 == 0) {
            // The page ID survives this edit but its displayed revision is stale.
            const auto revision = f.out->revision;
            auto* arena = f.out->storage.arena.get();
            f.layout["settings"]["brightnessPercent"] = 40 + recoveries;
            f.publish();
            failPoolAllocation = recoveries % 2 == 0;
            largestBlock = failPoolAllocation ? freeBytes : frameBytes - 1;
            assert(!f.manager.getActiveSnapshot(*f.out, f.cache));
            assert(!f.manager.setActivePage(*f.out, "home"));
            assert(f.out->revision == revision && f.out->activePageIndex == 1);
            assert(f.out->storage.arena.get() == arena && pools.size() == 1 && pools.count(arena));
            assert(!f.cache._snapshot && f.cache.refreshedCardCount() == 0);
            failPoolAllocation = false; largestBlock = freeBytes;
            f.refresh();
            assert(f.out->revision == f.manager._revision && f.out->activePageIndex == 1);
            assert(f.out->brightnessPercent == 40 + recoveries && pools.size() == resident);
            ++recoveries;
        }
        follow(6, 0);
        assert(!strcmp(f.out->cards[0].value, "23.5") && !f.out->cards[1].pending);
    }
    assert(transitions == 2000 && recoveries == 10 && f.cache.rebuildCount() == 11);
    assert(PeriphExecManager::getInstance().observationReads == 1 + transitions + recoveries);
    printf("transitions=%u recoveries=%u rebuilds=%u frameBytes=%zu ", transitions, recoveries,
           unsigned(f.cache.rebuildCount()), size_t(frameBytes));
}

static void sensor() {
    Fixture f; f.refresh(); auto& data = PeriphExecManager::getInstance().observations["sensor.temp"];
    data.quality = ObservationQuality::STALE; data.error = "long old error"; data.value = "100.55"; f.refresh();
    assert(f.out->cards[0].quality == ScreenValueQuality::STALE);
    data.quality = ObservationQuality::ERROR; data.error = "E"; data.value = "1"; f.refresh();
    assert(strcmp(f.out->cards[0].error, "E") == 0 && f.out->cards[0].error[2] == 0);
    assert(f.out->cards[0].quality == ScreenValueQuality::ERROR);
    assert(strcmp(f.out->cards[0].unit, "override") == 0);
    PeriphExecManager::getInstance().observations.clear(); f.refresh();
    assert(f.out->cards[0].quality == ScreenValueQuality::UNKNOWN && !f.out->cards[0].value[0]);
    assert(!f.out->cards[0].error[0] && f.out->cards[0].updatedMs == 0);
    assert(strcmp(f.out->cards[0].title, "Temperature") == 0 && f.out->cards[0].rect.x == 10);
    f.layout["pages"][0]["cards"][0]["unit"] = ""; f.publish();
    auto& restored = PeriphExecManager::getInstance().observations["sensor.temp"];
    restored.value = "4"; restored.unit = "F"; f.refresh();
    assert(strcmp(f.out->cards[0].unit, "F") == 0);
}

static void weather() {
    Fixture f; f.hidden(); auto& manager = FastBee::RemoteResourceManager::instance();
    assert(f.out->cards[2].hasWeatherTemperature);
    assert(strcmp(f.out->cards[2].weatherCity, "Shanghai") == 0);
    manager.values["weather.city"]["weather"]["description"] = "sunny"; f.refresh();
    assert(strcmp(f.out->cards[2].weatherDescription, "sunny") == 0);
    manager.values["weather.city"]["weather"]["description"] = u8"大致晴朗"; f.refresh();
    assert(strcmp(f.out->cards[2].weatherDescription, u8"大致晴朗") == 0);
    manager.values["weather.city"]["reason"] = "memory_unavailable"; f.refresh();
    assert(strcmp(f.out->cards[2].weatherReason, "memory_unavailable") == 0);
    assert(f.out->cards[2].hasWeatherTemperature);
    manager.values["weather.city"]["reason"] = "none"; f.refresh();
    assert(strcmp(f.out->cards[2].weatherReason, "none") == 0);
    manager.values["remote.lamp"]["pending"] = true; manager.values["remote.lamp"]["quality"] = "stale"; f.refresh();
    assert(f.out->cards[4].pending && f.out->cards[4].quality == ScreenValueQuality::STALE);
    manager.values["weather.city"].clear(); manager.values["weather.city"]["quality"] = "error";
    manager.values["weather.city"]["error"] = "timeout";
    manager.values["weather.city"]["reason"] = "transport_failed";
    manager.values["remote.lamp"]["pending"] = false; f.refresh();
    const auto& out = f.out->cards[2];
    assert(!out.hasWeatherTemperature && !out.weatherCity[0] && !out.weatherDescription[0] && !out.value[0]);
    assert(strcmp(out.weatherReason, "transport_failed") == 0);
    assert(out.quality == ScreenValueQuality::ERROR);
    assert(!f.out->cards[4].pending);
    manager.values.erase("weather.city"); f.refresh();
    assert(f.out->cards[2].quality == ScreenValueQuality::UNKNOWN && !f.out->cards[2].error[0]);
    assert(strcmp(f.out->cards[2].weatherReason, "disabled") == 0);
}

static void history() {
    Fixture f; f.hidden(); assert(f.out->cards[3].historyCount == 2 && f.out->cards[3].seriesCount == 2);
    auto& value = FastBee::histories["sensor.temp"];
    value.count = 1; value.stale = true; value.staleReason = "remapped"; value.samples[0].restored = true; f.refresh();
    const auto& output = f.out->cards[3];
    assert(output.historyCount == 1 && output.history[0].restored && output.history[1].value == 0);
    assert(output.historyStale && strcmp(output.historyError, "remapped") == 0);
    assert(strcmp(output.series[0].label, "Temperature") == 0 && strcmp(output.series[1].value, "true") == 0);
    FastBee::histories.clear(); PeriphExecManager::getInstance().observations.clear(); f.refresh();
    assert(!output.historyCount && !output.historyStale && !output.historyError[0]);
    assert(!output.series[0].value[0] && output.series[0].quality == ScreenValueQuality::UNKNOWN);

    auto trend = f.layout["pages"][1]["cards"][1];
    trend["sourceRef"] = "system.wifiRssi";
    trend.remove("sourceRefs");
    f.publish();
    const auto reads = FastBee::historyReads;
    f.refresh(); f.refresh();
    assert(f.out->cards[3].historyCount == 1 && f.out->cards[3].history[0].value == -42);
    for (int n = 1; n <= 12; ++n) {
        __fastbeeMockStartTime -= std::chrono::milliseconds(2100);
        WiFi.signal = -42 - n;
        f.refresh();
    }
    assert(f.out->cards[3].historyCount == 10 && f.out->cards[3].history[0].value == -45);
    assert(f.out->cards[3].history[9].value == -54 && f.out->cards[3].history[9].sequence == 13);
    __fastbeeMockStartTime -= std::chrono::seconds(12);
    f.refresh();
    assert(f.out->cards[3].historyCount == 1 && f.out->cards[3].history[0].value == -54);
    WiFi.online = false; f.refresh();
    assert(!f.out->cards[3].historyCount && f.out->cards[3].quality == ScreenValueQuality::OFFLINE);
    WiFi.online = true; WiFi.signal = -61; f.refresh();
    assert(f.out->cards[3].historyCount == 1 && f.out->cards[3].history[0].value == -61);
    assert(FastBee::historyReads == reads);
}

static void operations() {
    Fixture f; auto& exec = PeriphExecManager::getInstance();
    f.manager._operationIds[0] = 42; f.manager._operationCardIds[0] = "switch";
    f.refresh(); assert(exec.resultReads == 0);
    AsyncExecResult result; result.operationId = 42; result.status = AsyncExecStatus::RUNNING;
    exec.results.push_back(result); f.hidden(); assert(f.out->cards[4].pending && exec.resultReads == 1);
    exec.results[0].status = AsyncExecStatus::FAILED; exec.results[0].errorCode = AsyncExecError::ACTION_FAILED; f.refresh();
    assert(!f.out->cards[4].pending && strcmp(f.out->cards[4].error, "action_failed") == 0);
    const auto readCount = exec.resultReads; exec.results.clear(); f.refresh();
    assert(exec.resultReads == readCount && strcmp(f.out->cards[4].error, "action_failed") == 0);
    // A native arbitration rejection survives the terminal cache unchanged.
    f.manager._operationIds[0] = 44;result.operationId=44;result.status=AsyncExecStatus::FAILED;
    result.ordinaryControlResult.evaluated=true;result.ordinaryControlResult.reason="CONTROL_CONFLICT";
    exec.results.push_back(result);f.refresh();
    assert(strcmp(f.out->cards[4].error,"CONTROL_CONFLICT")==0);
    const auto conflictReads=exec.resultReads;exec.results.clear();f.refresh();
    assert(exec.resultReads==conflictReads && strcmp(f.out->cards[4].error,"CONTROL_CONFLICT")==0);
    f.manager._operationIds[0] = 43; f.refresh(); assert(f.out->cards[4].pending && !f.out->cards[4].error[0]);
    f.manager._operationIds[0] = 0;
    f.manager._operationIds[1] = 0x80000001UL; f.manager._operationCardIds[1] = "restart";
    SystemRebooter::scheduled = true; f.refresh(); assert(f.out->cards[5].pending);
    const auto beforeRestart = exec.resultReads;
    SystemRebooter::scheduled = false; f.manager._restartSaveFailed = true; f.refresh();
    assert(exec.resultReads == beforeRestart && !f.out->cards[5].pending);
    assert(strcmp(f.out->cards[5].error, "history_save_failed") == 0);

    // A sparse final slot is still visible. A new success must replace the
    // previous failure even if the service later evicts the operation.
    f.manager._operationIds.back() = 45;
    f.manager._operationCardIds.back() = "switch";
    result.operationId = 45; exec.results.push_back(result); f.refresh();
    assert(!f.out->cards[4].pending && !strcmp(f.out->cards[4].error, "CONTROL_CONFLICT"));
    f.manager._operationIds.back() = 46;
    exec.results[0].operationId = 46;
    exec.results[0].status = AsyncExecStatus::COMPLETED;
    exec.failResultRead = true; f.refresh();
    assert(f.out->cards[4].pending && f.out->cards[4].operationId == 46 && !f.out->cards[4].error[0]);
    exec.failResultRead = false;
    f.refresh();
    assert(!f.out->cards[4].pending && !f.out->cards[4].error[0]);
    exec.results.clear();
    const auto afterSuccess = exec.resultReads;
    f.refresh();
    assert(exec.resultReads == afterSuccess && f.out->cards[4].operationId == 46);
    assert(!f.out->cards[4].pending && !f.out->cards[4].error[0]);
}

static void motor() {
    Fixture f;
    auto card = f.layout["pages"][0]["cards"][0];
    card["kind"] = "control"; card["visualType"] = "motor";
    card["controlRef"] = "motor.8.fixture"; card["sourceRef"] = "";
    f.publish();
    auto& service = MotorControlService::instance(); service.available = true;
    auto& state = service.live;
    state.known = true; state.speed = 50; state.pulse = 1600;
    state.operationId = 17; state.pending = true;
    strcpy(state.lastAction, "stop");
    f.refresh();
    assert(f.out->cards[0].operationId == 17 && f.out->cards[0].pending);
    state.pending = false; state.commandKnown = true; state.commandSuccess = true;
    state.commandUpdatedMs = 100; state.known = false;
    strcpy(state.readError, "speed s247 FC04 r65535 EXCEPTION(0x02); pulse s247 FC04 r65534 EXCEPTION(0x02)"); f.refresh();
    const auto& out = f.out->cards[0];
    assert(out.operationId == 17 && out.motorCommandKnown && out.motorCommandSuccess);
    assert(out.motorCommandUpdatedMs == 100 && !out.pending && !out.motorKnown);
    assert(!out.error[0] && strcmp(out.value, "stop") == 0 && !strcmp(out.motorReadError, state.readError));
    state.operationId = 18; state.commandSuccess = false;
    strcpy(state.lastAction, "reverse"); strcpy(state.error, "Motor parameters unconfirmed; start blocked");
    state.known = true; state.readError[0] = 0; state.softLimitEnabled = true; f.refresh();
    assert(out.operationId == 18 && out.motorCommandKnown && !out.motorCommandSuccess);
    assert(out.motorKnown && out.motorSoftLimitEnabled && !out.motorReadError[0]);
    assert(strcmp(out.value, "reverse") == 0 && out.error[0]);
    std::unique_ptr<ScreenPanelSnapshot> full(new ScreenPanelSnapshot);
    assert(f.manager.getSnapshot(*full));
    assert(memcmp(&full->cards[0], &out, sizeof(out)) == 0);
    assert(f.cache.rebuildCount() == 1);
    service.available = false; f.refresh();
    assert(!out.operationId && !out.motorCommandKnown && !out.motorReadError[0]);
    auto& local = f.out->cards[0];
    strcpy(local.error, "TRAVEL_CALIBRATION_REQUIRED");
    strcpy(local.motorUiFeedback, local.error); local.motorUiFeedbackAt = 123;
    f.refresh();
    assert(!out.error[0] && !strcmp(out.motorUiFeedback, "TRAVEL_CALIBRATION_REQUIRED"));
    assert(out.motorUiFeedbackAt == 123);
    assert(f.manager.getSnapshot(*full) && !full->cards[0].motorUiFeedback[0]);
    f.layout["pages"][0]["cards"][0]["controlRef"] = "motor.19.changed";
    f.publish(); f.refresh();
    assert(!f.out->cards[0].motorUiFeedback[0] && f.out->cards[0].motorUiFeedbackAt == 0);
    service.available = true;
    f.layout["pages"][0]["cards"][0]["controlRef"] = "";
    f.publish(); f.refresh();
    assert(!f.out->cards[0].interactive && !f.out->cards[0].motorKnown && !f.out->cards[0].operationId && !f.out->cards[0].pending);
    assert(!strcmp(f.out->cards[0].error, "binding_unconfigured"));
}

static void revision() {
    Fixture f; f.hidden(); f.layout["pages"].as<JsonArray>().remove(1);
    f.layout["settings"]["brightnessPercent"] = 35; f.layout["pages"][0]["title"] = "Changed"; f.publish(); f.refresh();
    assert(f.cache.rebuildCount() == 2 && f.out->pageCount == 1 && f.out->cardCount == 2);
    assert(f.out->activePageIndex == 0 && f.out->brightnessPercent == 35 && f.out->cards.size() == 2);
    assert(f.out->pages.size() == 1 && strcmp(f.out->pages[0].title, "Changed") == 0);
    auto other = std::make_unique<ScreenPanelSnapshot>();
    assert(f.manager.getActiveSnapshot(*other, f.cache) && f.cache.rebuildCount() == 3);
    assert(other->cardCount == 2 && strcmp(other->cards[0].value, "23.5") == 0);
    f.cache.invalidate(); assert(f.manager.getActiveSnapshot(*other, f.cache) && f.cache.rebuildCount() == 4);
}

static void failure() {
    Fixture f; f.refresh();
    const auto previous = f.out->storage.arena.get();
    const auto revision = f.out->revision;
    const auto* start = static_cast<uint8_t*>(previous);
    const std::vector<uint8_t> before(start, start + f.out->storage.bytes);
    f.manager._configJson = "{"; ++f.manager._revision;
    assert(!f.manager.getActiveSnapshot(*f.out, f.cache));
    assert(f.out->revision == revision && f.out->storage.arena.get() == previous);
    assert(memcmp(previous, before.data(), before.size()) == 0);
    f.publish();
    failPoolAllocation = true;
    assert(!f.manager.getActiveSnapshot(*f.out, f.cache));
    assert(f.out->revision == revision && f.out->storage.arena.get() == previous);
    assert(memcmp(previous, before.data(), before.size()) == 0);
    failPoolAllocation = false;
    largestBlock = before.size() - 1;
    assert(!f.manager.getActiveSnapshot(*f.out, f.cache));
    assert(f.out->storage.arena.get() == previous && !memcmp(previous, before.data(), before.size()));
    largestBlock = freeBytes;
    f.refresh(); assert(f.cache.rebuildCount() == 2);
}

static void pressure() {
    Fixture f; f.refresh();
    const auto previous = f.out->storage.arena.get();
    const auto revision = f.out->revision;
    const auto* start = static_cast<uint8_t*>(previous);
    const std::vector<uint8_t> frame(start, start + f.out->storage.bytes);
    strcpy(f.manager._activePageId, "hidden");
    auto rejected = [&] {
        assert(!f.manager.getActiveSnapshot(*f.out, f.cache));
        assert(f.cache.refreshedCardCount() == 0 && f.cache.rebuildCount() == 1);
        assert(f.cache._layout.isNull() && !f.cache._snapshot);
        assert(pools.size() == 1 && pools.count(previous) == 1);
        assert(f.out->activePageIndex == 0 && f.out->revision == revision);
        assert(f.out->storage.arena.get() == previous && !memcmp(previous, frame.data(), frame.size()));
        assert(PeriphExecManager::getInstance().observationReads == 1);
    };
    f.manager._configJson = R"json({"pages":[{"id":"partially-parsed-page"}],)json";
    ++f.manager._revision;
    rejected();
    f.publish();
    largestBlock = frame.size() - 1;
    for (int retry = 0; retry < 4; ++retry) rejected();
    largestBlock = freeBytes;
    f.refresh();
    assert(f.out->activePageIndex == 1 && f.out->revision == f.manager._revision);
    assert(f.cache.rebuildCount() == 2 && f.cache.refreshedCardCount() == 4);
    assert(f.out->cards[3].historyCount == 2 && f.out->cards[3].history[1].value == 22);
    f.cache.invalidate();
    assert(f.cache.refreshedCardCount() == 0 && f.cache._layout.isNull());
    assert(pools.size() == 1 && pools.count(f.out->storage.arena.get()) == 1);
}

static void coldLayout() {
    Fixture f;
    auto& m = f.manager;
    auto& exec = PeriphExecManager::getInstance();
    m._persisted = true;
    committed = m._configJson;
    committedRevision = m._revision;
    assert(m.releaseActiveLayout());

    // A failed lock or mismatched file must stop before observations or cache publication.
    const auto mutex = m._mutex;
    m._mutex = nullptr;
    assert(!m.getActiveSnapshot(*f.out, f.cache) && loads == 0);
    m._mutex = mutex;
    ++committedRevision;
    assert(!m.getActiveSnapshot(*f.out, f.cache) && loads == 1);
    assert(exec.observationReads == 0 && f.cache.rebuildCount() == 0 && m._configJson.isEmpty());

    // A commit between the locked read and the end of refresh must not warm
    // the manager with the old JSON or label the old snapshot as current.
    committedRevision = m._revision;
    exec.reviseOnRead = &m;
    f.refresh();
    assert(loads == 2 && f.cache.rebuildCount() == 1 && m._configJson.isEmpty());
    assert(f.out->revision == committedRevision && m._revision == committedRevision + 1);
    assert(f.out->brightnessPercent == 70 && !strcmp(f.out->cards[0].value, "23.5"));

    committedRevision = m._revision;
    f.layout["settings"]["brightnessPercent"] = 35;
    committed = "";
    serializeJson(f.layout, committed);
    f.refresh();
    assert(f.out->revision == committedRevision && f.out->brightnessPercent == 35);
    assert(m._configJson == committed && f.cache.rebuildCount() == 2);
    f.refresh();
    assert(loads == 3 && f.cache.rebuildCount() == 2);
}

static void idle() {
    Fixture f;
    auto& m = f.manager;
    m._persisted = true;
    committedRevision = m._revision;
    committed = m._configJson;
    assert(m.releaseActiveLayout() && m._configJson.isEmpty());
    uint32_t revision; bool persisted;
    JsonDocument out;
    assert(m.copyConfig(out, revision, persisted) && persisted && revision == committedRevision);
    assert(m._configJson.isEmpty() && loads == 1 && out["pages"].size() == 2);
    assert(m.getSnapshot(*f.out) && m._configJson.isEmpty() && loads == 2);
    f.refresh(); f.refresh();
    assert(m._configJson == committed && loads == 3);
    m.reportRenderedRevision(revision - 1); assert(!m._applied);
    m.reportRenderedRevision(revision); assert(m._applied);
    assert(m.releaseActiveLayout() && m._configJson.isEmpty() && !m._applied);
    ++committedRevision;
    assert(!m.copyConfig(out, revision, persisted));
    committed = "";
    assert(!m.getSnapshot(*f.out));
    assert(f.out->revision == m._revision && m._configJson.isEmpty());
}

static void capacity() {
    Fixture f;
    f.layout["pages"].as<JsonArray>().remove(1);
    f.publish(); f.refresh();
    auto& panel = *f.out;
    const size_t expected = sizeof(ScreenPanelPageSnapshot) + 2 * sizeof(ScreenPanelCardSnapshot);
    assert(panel.storage.bytes == expected);
    assert(!panel.cards[0].history.size() && !panel.cards[0].series.size());
    assert(panel.pages.size() == 1 && panel.cards.size() == 2);
    const size_t legacy = sizeof(ScreenPanelSnapshot) - sizeof(ScreenPanelStorage) -
        sizeof(panel.pages) - sizeof(panel.cards) + 8 * sizeof(ScreenPanelPageSnapshot) +
        24 * (sizeof(ScreenPanelCardSnapshot) - sizeof(panel.cards[0].history) -
              sizeof(panel.cards[0].series) + 10 * sizeof(ScreenPanelHistoryPoint) + 4 * sizeof(ScreenPanelBarValue));
    printf("estimated previous=%zu two=%zu ", legacy, expected + sizeof(panel));
    auto pages = f.layout["pages"].to<JsonArray>();
    for (int i = 0; i < 8; ++i) {
        auto page = pages.add<JsonObject>(); page["id"] = std::to_string(i);
        for (int j = 0; j < 3; ++j) {
            auto card = page["cards"].add<JsonObject>(); card["id"] = std::to_string(3*i+j);
            card["historyMode"] = "recent10";
            for (int k = 0; k < 4; ++k) card["sourceRefs"].add(std::to_string(k));
        }
    }
    f.publish(); f.refresh();
    assert(panel.pages.size() == 8 && panel.cards.size() == 24);
    assert(panel.cards[23].history.size() == 10 && panel.cards[23].series.size() == 4);
    assert(panel.storage.bytes == 8 * sizeof(ScreenPanelPageSnapshot) +
           24 * (sizeof(ScreenPanelCardSnapshot) + 10 * sizeof(ScreenPanelHistoryPoint) + 4 * sizeof(ScreenPanelBarValue)));
    printf("maximum=%zu ", sizeof(panel) + panel.storage.bytes);
    const auto valid = panel.storage.arena.get();
    const auto revision = panel.revision;
    pages[0]["cards"].add<JsonObject>()["id"] = "excess";
    f.publish(); assert(!f.manager.getActiveSnapshot(panel, f.cache));
    assert(panel.revision == revision && panel.storage.arena.get() == valid);
    pages[0]["cards"].as<JsonArray>().remove(3);
    pages.add<JsonObject>()["id"] = "excess-page";
    f.publish(); assert(!f.manager.getActiveSnapshot(panel, f.cache));
    assert(panel.storage.arena.get() == valid);
}

static void sleepTimeSwitch() {
    Fixture f;
    auto card = f.layout["pages"][0]["cards"].as<JsonArray>().add<JsonObject>();
    card["id"] = "keep-awake"; card["kind"] = "system";
    card["visualType"] = "switch"; card["systemActionId"] = "sleep-time";
    f.layout["settings"]["idleSleepSeconds"] = 0; f.publish(); f.refresh();
    assert(f.out->cards[2].visualType == ScreenVisualType::SWITCH);
    assert(strcmp(f.out->cards[2].value, "true") == 0);
    f.layout["settings"]["idleSleepSeconds"] = 30; f.publish(); f.refresh();
    assert(strcmp(f.out->cards[2].value, "false") == 0);
    card["visualType"] = "select"; f.publish(); f.refresh();
    assert(strcmp(f.out->cards[2].value, "30") == 0);
}

static void consistent() {
    Fixture f;
    auto cards = f.layout["pages"][0]["cards"].to<JsonArray>();
    for (const char* source : {"sensor.temp", "remote.lamp", "sensor.humidity"}) {
        auto card = cards.add<JsonObject>();
        card["id"] = source; card["kind"] = "data"; card["sourceRef"] = source;
    }
    auto chart = cards.add<JsonObject>();
    chart["id"] = "pair_chart"; chart["kind"] = "chart"; chart["sourceRef"] = "sensor.temp";
    chart["sourceRefs"].to<JsonArray>().add("sensor.temp");
    chart["sourceRefs"].as<JsonArray>().add("sensor.humidity");
    for (const char* source : {"sensor.temp", "sensor.humidity"}) {
        auto& sample = PeriphExecManager::getInstance().observations[source];
        sample.value = "old"; sample.sampleTimestamp = 123;
    }
    f.publish();
    FastBee::RemoteResourceManager::instance().changeSensorPairOnRead = true;
    f.refresh(); // Atomic publisher advances between the first and third card.
    assert(strcmp(f.out->cards[0].value, "old") == 0);
    assert(strcmp(f.out->cards[2].value, "old") == 0);
    assert(f.out->cards[0].updatedMs == 123 && f.out->cards[2].updatedMs == 123);
    assert(f.out->cards[3].series[0].updatedMs == 123 && f.out->cards[3].series[1].updatedMs == 123);
    f.refresh();
    assert(strcmp(f.out->cards[0].value, "new") == 0 && strcmp(f.out->cards[2].value, "new") == 0);
    assert(f.out->cards[3].series[0].updatedMs == 456 && f.out->cards[3].series[1].updatedMs == 456);
}

static void web() {
    Fixture f; f.refresh(); const auto hiddenBefore = f.out->cards[2];
    auto all = std::make_unique<ScreenPanelSnapshot>(); const auto allocations = poolAllocations;
    assert(f.manager.getSnapshot(*all));
    assert(all->cards[2].hasWeatherTemperature && all->cards[3].historyCount == 2);
    assert(all->pageCount == 2 && all->cardCount == 6 && all->activePageIndex == 0);
    assert(memcmp(&all->cards[0], &f.out->cards[0], sizeof(ScreenPanelCardSnapshot)) == 0);
    assert(memcmp(&hiddenBefore, &f.out->cards[2], sizeof(hiddenBefore)) == 0);
    assert(poolAllocations == allocations + 1 && f.cache.rebuildCount() == 1);
    f.hidden(); assert(memcmp(&all->cards[2], &f.out->cards[2], sizeof(ScreenPanelCardSnapshot)) == 0);
}

#if FASTBEE_ENABLE_CAMERA
static void cameraSources() {
    using namespace FastBee;
    using Sources = Screen::CameraSources;
    using Quality = ScreenValueQuality;
    struct Owner final : Camera::SlotOwner {
        mutable unsigned reads = 0;
        Camera::ChannelStatus status{};
        bool busy = false;
        bool attach(const char*) override { std::abort(); }
        bool detach(const char*) override { std::abort(); }
        bool canRemove(const char*) const override { std::abort(); }
        bool snapshot(Camera::ChannelStatus& out) const override {
            ++reads;
            if (busy) return false;
            out = status;
            return true;
        }
    } owner;
    Camera::Slot slot{"fixture/front", nullptr, 0, false, &owner};
    cameraBoard.key = "fixture";
    cameraBoard.camera = &slot;
    Fixture f;
    auto cards = f.layout["pages"][0]["cards"].to<JsonArray>();
    for (const auto& source : Sources::sources) {
        auto card = cards.add<JsonObject>();
        card["id"] = source.ref;
        card["kind"] = "data";
        card["visualType"] = source.unit ? "value" : "status";
        card["sourceRef"] = source.ref;
    }
#if FASTBEE_ENABLE_CAMERA_PERSON
    cards[6]["visualType"] = "bar";
    cards[6]["sourceRefs"].add("system.cameraCount");
#else
    assert(!Sources::find("system.cameraPresence"));
    assert(!Sources::find("system.cameraDetecting"));
#endif
    assert(!Sources::find("system.cameraActive.extra"));
    f.publish();
    f.refresh();
    const auto& active = f.out->cards[0];
    assert(!owner.reads && active.quality == Quality::OFFLINE && !active.value[0]);
    slot.verified = true;
    f.refresh();
    assert(owner.reads == 1 && active.quality == Quality::OFFLINE);
    auto& s = owner.status;
    s.active = true;
    s.eventRevision = 3;
    s.networkGeneration = 7;
    s.registered = true;
    s.streaming = true;
    s.session = 9;
    s.detecting = true;
    s.presence = 0;
    s.presenceSeconds = 14;
    s.presenceValidUntil = 60001;
    s.countValidUntil = 60001;
    s.count = 3;
    f.refresh();
    assert(owner.reads == 2 && !strcmp(active.value, "1"));
    assert(!strcmp(f.out->cards[1].value, "1") && !strcmp(f.out->cards[2].value, "1"));
    s.networkStale = true;
    f.refresh();
    assert(owner.reads == 3 && !f.out->cards[1].value[0] && !f.out->cards[2].value[0]);
    assert(f.out->cards[2].quality == Quality::STALE);
#if FASTBEE_ENABLE_CAMERA_PERSON
    const auto& presence = f.out->cards[4];
    const auto& count = f.out->cards[6];
    const auto& series = count.series[0];
    assert(!strcmp(f.out->cards[3].value, "1") && !strcmp(presence.value, "0"));
    assert(!strcmp(f.out->cards[5].value, "14") && !strcmp(f.out->cards[5].unit, "s"));
    assert(!strcmp(count.value, "3") && !strcmp(series.value, "3"));
    s.countValidUntil = 60000;
    s.count = 0;
    f.refresh();
    assert(count.quality == Quality::STALE && !count.value[0] && !series.value[0]);
    s.countValidUntil = 0;
    f.refresh();
    assert(count.quality == Quality::GOOD && !strcmp(count.value, "0"));
    s.presenceValidUntil = 60000;
    f.refresh();
    assert(presence.quality == Quality::STALE && !presence.value[0] && !count.value[0]);
    s.presenceValidUntil = 60001;
    s.presence = -1;
    f.refresh();
    assert(presence.quality == Quality::UNKNOWN && !count.value[0]);
    s.presence = 1;
    s.detecting = false;
    f.refresh();
    assert(!presence.value[0] && !series.value[0]);
    s.detecting = true;
    Sources fresh;
    ScreenPanelBarValue value{};
    assert(fresh.fill("system.cameraPresence", value, 0x100000000ULL + 1));
    assert(value.quality == Quality::STALE);
#endif
    owner.busy = true;
    const auto before = owner.reads;
    f.refresh();
    assert(owner.reads == before + 1 && active.quality == Quality::UNKNOWN && !active.value[0]);
    owner.busy = false;
    s.reason = "CAMERA_RESTART_REQUIRED";
    f.refresh();
    assert(active.quality == Quality::OFFLINE && !active.value[0]);
    s.reason = nullptr;
    f.refresh();
    assert(active.quality == Quality::GOOD && !strcmp(active.value, "1"));
    const auto reads = owner.reads;
    f.hidden();
    assert(reads == owner.reads);
    cameraBoard.camera = nullptr;
}
#endif

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::map<std::string, void(*)()> scenarios = {
#if FASTBEE_ENABLE_CAMERA
        {"camera", cameraSources},
#endif
        {"reuse", reuse}, {"pages", pages}, {"roundtrips", roundtrips}, {"sensor", sensor}, {"weather", weather},
        {"history", history}, {"operations", operations}, {"motor", motor}, {"revision", revision},
        {"failure", failure}, {"pressure", pressure}, {"capacity", capacity}, {"idle", idle}, {"web", web}, {"consistent", consistent},
        {"sleep-time-switch", sleepTimeSwitch}, {"cold-layout", coldLayout}
    };
    scenarios.at(argv[1])();
    assert(pools.empty());
    printf("%s passed; cache=%zu card=%zu snapshot=%zu\n", argv[1],
           sizeof(ScreenPanelSnapshotCache), sizeof(ScreenPanelCardSnapshot), sizeof(ScreenPanelSnapshot));
}
