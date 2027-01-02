#include <ArduinoJson.h>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include "systems/ConfigTransaction.h"
#include <new>
#include <string>
#include <vector>

using String = std::string;
static std::vector<std::string> events;

static bool competingWriterCanEnter() {
    bool acquired = false;
    std::thread writer([&] {
        std::unique_lock<std::recursive_mutex> lock(FastBee::ConfigTransaction::mutex(), std::try_to_lock);
        acquired = lock.owns_lock();
    });
    writer.join();
    return acquired;
}

namespace FastBee {
JsonDocument makeJsonDocument() { return JsonDocument{}; }
#if FASTBEE_ENABLE_CAMERA
namespace Camera {
struct Owner {
    bool held = false, complete = false, stuck = false;
    void holdForDisable(bool pending) {
        events.emplace_back(pending ? "camera:pending" : "camera:blocked");
        held = true;
    }
    void featureSaved(bool enabled) {
        events.emplace_back(enabled ? "camera:on" : "camera:off");
        held = !enabled;
    }
    bool disableComplete() const { return complete; }
    bool releaseStuck() const { return stuck; }
} camera;
struct Slot { Owner* owner; };
const Slot* compiledSlot() { static Slot slot{&camera}; return &slot; }
}
#endif
struct RuntimeFeatureManager {
    enum class ConfigUpdateResult { SAVED, NO_VALID_ENTRIES, SAVE_FAILED };
    struct UserConfigSnapshot { bool logging, mdns, screen; };
    bool logging = false, mdns = true, screen = true;
    UserConfigSnapshot beforeWrite{};
    unsigned publishes = 0;
    bool pendingRestart = false;
    bool hasPendingRestart() const { return pendingRestart; }
    void estimateFromJson(const JsonDocument&, uint32_t&, uint32_t&) const {}
    bool compiled = true, budget = true, runtimeDisabled = false;
    bool rollbackSucceeds = true;
    ConfigUpdateResult nextResult = ConfigUpdateResult::SAVED;
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager m; return m; }
    bool isUserEnabled(const char* key) const {
        if (std::string(key) == "camera") return false;
        return std::string(key) == "fileLogging" ? logging :
               std::string(key) == "mdns" ? mdns : screen;
    }
    bool shouldEnable(const char* key) const {
        assert(std::string(key) == "fileLogging" || std::string(key) == "logViewer");
        return logging && compiled && budget && !runtimeDisabled;
    }
    ConfigUpdateResult savePendingUpdate(const JsonDocument& doc, UserConfigSnapshot& pending,
                                         bool* pendingMDNS) {
        assert(!competingWriterCanEnter());
        pending = beforeWrite = {logging, mdns, screen};
        if (nextResult != ConfigUpdateResult::SAVED) return nextResult;
        events.emplace_back("save");
        auto feature = doc["features"].as<JsonObjectConst>();
        if (feature["fileLogging"]["enabled"].is<bool>())
            pending.logging = feature["fileLogging"]["enabled"].as<bool>();
        if (feature["mdns"]["enabled"].is<bool>())
            pending.mdns = feature["mdns"]["enabled"].as<bool>();
        if (feature["screenPanel"]["enabled"].is<bool>())
            pending.screen = feature["screenPanel"]["enabled"].as<bool>();
        *pendingMDNS = pending.mdns;
        return nextResult;
    }
    bool restoreUserConfig(const UserConfigSnapshot& saved) {
        assert(!competingWriterCanEnter());
        ++publishes;
        logging = saved.logging; mdns = saved.mdns; screen = saved.screen;
        return true;
    }
    bool saveCurrentConfig() {
        assert(!competingWriterCanEnter());
        events.emplace_back("rollback");
        return rollbackSucceeds;
    }
    void loadConfig() { events.emplace_back("reload"); }
    void clearRuntimeDisabled(const char* key) {
        assert(std::string(key) == "fileLogging");
        events.emplace_back("clear"); runtimeDisabled = false;
    }
};
namespace Screen {
struct ScreenRuntime {
    static ScreenRuntime& instance() { static ScreenRuntime r; return r; }
    bool start(String&) { events.emplace_back("screen:start"); return true; }
    bool stop(String*) { events.emplace_back("screen:stop"); return true; }
};
}
}

struct LoggerSystem {
    bool enabled = false, rejectEnable = false;
    int calls = 0, level = 3;
    static LoggerSystem& getInstance() { static LoggerSystem l; return l; }
    void enableLogViewer(bool requested) { viewerEnabled = requested; }
    bool viewerEnabled = false;
    void enableFileLogging(bool requested) {
        assert(competingWriterCanEnter());
        ++calls;
        events.emplace_back(requested ? "logger:on" : "logger:off");
        if (!requested || !rejectEnable) enabled = requested;
    }
    bool isFileLoggingEnabled() const { return enabled; }
    void setLogLevel(int value) { level = value; }
    void error(const char*) {}
    // D5：生产代码迁移到 LOG_* 宏，mock 补齐同名方法承接抽取的函数体。
    void info(const char*) {}
    void warning(const char*) {}
    void infof(const char*, ...) {}
    void warningf(const char*, ...) {}
};
#define LOGGER LoggerSystem::getInstance()
// D5：抽取自 HealthMonitor.cpp 的代码块使用 LOG_* 宏，映射到 mock LOGGER。
#define LOG_INFO(msg) LOGGER.info(msg)
#define LOG_INFOF(fmt, ...) LOGGER.infof(fmt, ##__VA_ARGS__)
#define LOG_WARNING(msg) LOGGER.warning(msg)
#define LOG_WARNINGF(fmt, ...) LOGGER.warningf(fmt, ##__VA_ARGS__)

struct ScreenPanelManager {
    static ScreenPanelManager& instance() { static ScreenPanelManager m; return m; }
    void reportApplication(bool, bool, const String&) {}
};
struct WiFiConfig { bool enableMDNS = true; unsigned unrelated = 42; };
struct NetworkManager {
    WiFiConfig wifiConfig;
    bool succeeds = true;
    unsigned applies = 0;
    bool saveMDNSMirror(bool enabled, bool& changed);
    bool saveNetworkConfig() {
        assert(!competingWriterCanEnter());
        const auto& manager = FastBee::RuntimeFeatureManager::instance();
        assert(manager.logging == manager.beforeWrite.logging && manager.mdns == manager.beforeWrite.mdns &&
               manager.screen == manager.beforeWrite.screen);
        events.emplace_back("mirror");
        return succeeds;
    }
    void applyMDNSConfig() { assert(competingWriterCanEnter()); ++applies; }
};
static void* liveBody = nullptr;
static size_t liveBytes = 0, allocations = 0;
static bool denyAllocation = false;
static void* allocateBody(size_t size) {
    assert(!liveBody);
    if (denyAllocation) return nullptr;
    liveBytes = size;
    ++allocations;
    return liveBody = std::malloc(size);
}
static void freeBody(void* data) {
    if (!data) return;
    assert(data == liveBody);
    std::memset(data, 0xff, liveBytes);
    std::free(data);
    liveBody = nullptr;
}
struct AsyncWebServerRequest {
    void* _tempObject = nullptr;
    size_t declared = 0;
    size_t contentLength() { ++parseCalls; return declared; }
    ~AsyncWebServerRequest() { freeBody(_tempObject); } // SDK disconnect cleanup
    bool authenticated = true, bodyValid = true;
    bool sameOrigin = true, developer = true;
    int status = 0, parseCalls = 0;
    std::string error;
    JsonDocument body, response;
};
struct WebHandlerContext {
    NetworkManager* networkManager;
    bool requireAuth(AsyncWebServerRequest* request) {
        if (!request->authenticated) request->status = 401;
        return request->authenticated;
    }
    bool requireSameOrigin(AsyncWebServerRequest* request) {
        if (!request->sameOrigin) request->status = 403;
        return request->sameOrigin;
    }
    bool requireDeveloperMode(AsyncWebServerRequest* request) {
        if (!request->developer) request->status = 403;
        return request->developer;
    }
    void sendBadRequest(AsyncWebServerRequest* request, const String& error) {
        request->status = 400; request->error = error;
    }
    void sendError(AsyncWebServerRequest* request, int status, const char* error) {
        request->status = status; request->error = error;
    }
};
namespace HandlerUtils {
void sendJsonStream(AsyncWebServerRequest* request, const JsonDocument& document) {
    request->response.set(document.as<JsonVariantConst>());
    request->status = 200; events.emplace_back("response");
}
}
enum class RestartReason { USER_COMMAND };
struct SystemRebooter {
    inline static int calls = 0, delay = 0;
    inline static std::string message;
    static void scheduleReboot(const char* reason, int afterMs, RestartReason kind) {
        assert(kind == RestartReason::USER_COMMAND);
        ++calls; delay = afterMs; message = reason; events.emplace_back("reboot");
    }
};
struct FeatureRouteHandler {
    enum class PersistResult { SAVED, NO_VALID_ENTRIES, FEATURE_SAVE_FAILED, MDNS_MIRROR_FAILED };
    WebHandlerContext* ctx;
    PersistResult persistFeatureUpdate(const JsonDocument& doc);
    void handleConfig(AsyncWebServerRequest* request);
    void handleApply(AsyncWebServerRequest* request);
    void handleUpdate(AsyncWebServerRequest* request, bool reboot);
    static constexpr size_t kMaxBodyBytes = 4096;
    void accumulateBody(AsyncWebServerRequest*, uint8_t*, size_t, size_t, size_t);
    bool parseBody(AsyncWebServerRequest*, JsonDocument&);
    void handleEstimate(AsyncWebServerRequest*);
};
enum class MemoryGuardLevel { NORMAL, WARN, SEVERE, CRITICAL };
struct HealthMonitor {
    bool _degradationActive = true, _savedFileLogging = true;
    int _savedLogLevel = 1, _criticalStartTime = 30, restoreCalls = 0;
    void restoreMemoryRecovery() { ++restoreCalls; }
    void recover(MemoryGuardLevel level);
};
struct TestSerial { void println(const char*) {} } Serial;

#define malloc allocateBody
#define free freeBody
#include "feature_logging_methods.inc"
#undef free
#undef malloc

// Simulate body callbacks before normal dispatch. The actual parser,
// authorization checks, driver orchestration and response are under test.
struct FeatureRequestFixture : FeatureRouteHandler {
    void submit(AsyncWebServerRequest* request, bool apply) {
        std::string wire;
        if (request->bodyValid) serializeJson(request->body, wire);
        else wire = "{";
        request->declared = wire.size();
        accumulateBody(request, reinterpret_cast<uint8_t*>(wire.data()), wire.size(), 0, wire.size());
        assert(request->_tempObject);
        request->parseCalls = 0;
        if (apply) FeatureRouteHandler::handleApply(request);
        else FeatureRouteHandler::handleConfig(request);
        assert(!request->_tempObject && !liveBody);
    }
    void handleApply(AsyncWebServerRequest* request) { submit(request, true); }
    void handleConfig(AsyncWebServerRequest* request) { submit(request, false); }
};

using Manager = FastBee::RuntimeFeatureManager;
using Result = FeatureRouteHandler::PersistResult;
static void reset() {
    Manager::instance() = Manager{};
    LOGGER = LoggerSystem{};
    SystemRebooter::calls = SystemRebooter::delay = 0;
    SystemRebooter::message.clear();
    events.clear();
}
static JsonDocument update(bool enabled) {
    JsonDocument doc;
    doc["features"]["fileLogging"]["enabled"] = enabled;
    return doc;
}
static void state(bool requested, bool enabled, bool applied, bool warning) {
    JsonDocument doc;
    appendFileLoggingApplyState(doc.to<JsonObject>());
    const auto value = doc["fileLogging"];
    assert(value["requested"].as<bool>() == requested);
    assert(value["enabled"].as<bool>() == enabled);
    assert(value["applied"].as<bool>() == applied);
    assert(value["warning"].is<const char*>() == warning);
}

static void bodyCases(FeatureRouteHandler& handler) {
    std::string wire = R"({"features":{"fileLogging":{"enabled":true}},"probe":"survives-release"})";
    auto* data = reinterpret_cast<uint8_t*>(wire.data());
    const size_t n = wire.size();
    for (size_t split = 1; split < n; ++split) {
        AsyncWebServerRequest request;
        request.declared = n;
        const size_t previous = allocations;
        handler.accumulateBody(&request, data, split, 0, n);
        handler.accumulateBody(&request, data + split, n - split, split, n);
        JsonDocument parsed;
        assert(handler.parseBody(&request, parsed));
        assert(!liveBody && !request._tempObject && allocations == previous + 1);
        assert(liveBytes == sizeof(BodyBuffer) + n);
        assert(parsed["probe"] == "survives-release");
        assert(parsed["features"]["fileLogging"]["enabled"].as<bool>());
    }
    {
        AsyncWebServerRequest interrupted;
        interrupted.declared = n;
        handler.accumulateBody(&interrupted, data, 2, 0, n);
        assert(liveBody && interrupted._tempObject == liveBody);
    }
    assert(!liveBody); // SDK destructor after disconnect or middleware rejection
    for (int error = 0; error < 10; ++error) {
        AsyncWebServerRequest request;
        request.declared = n;
        handler.accumulateBody(&request, data, 2, 0, n);
        switch (error) {
            case 0: break; // truncated
            case 1: handler.accumulateBody(&request, data, 2, 0, n); break;
            case 2: handler.accumulateBody(&request, data + 1, 1, 1, n); break;
            case 3: handler.accumulateBody(&request, data + 3, 1, 3, n); break;
            case 4: handler.accumulateBody(&request, data, 1, 2, n + 1); break;
            case 5: handler.accumulateBody(&request, nullptr, 1, 2, n); break;
            case 6: handler.accumulateBody(&request, data, 0, 2, n); break;
            case 7: handler.accumulateBody(&request, data, SIZE_MAX, 2, n); break;
            case 8: handler.accumulateBody(&request, data, 1, SIZE_MAX, n); break;
            case 9: handler.accumulateBody(&request, data + 2, n - 2, 2, n); break;
        }
        // The correct tail (or a duplicate final fragment) cannot repair an invalid request.
        if (error) handler.accumulateBody(&request, data + 2, n - 2, 2, n);
        handler.handleApply(&request);
        assert(request.status == 400 && !liveBody && !request._tempObject);
        assert(events.empty() && !SystemRebooter::calls);
    }
    {
        AsyncWebServerRequest request;
        request.declared = FeatureRouteHandler::kMaxBodyBytes + 1;
        handler.accumulateBody(&request, data, n, 0, request.declared);
        assert(!request._tempObject);
        handler.handleApply(&request);
        assert(request.status == 400 && events.empty());
    }
    {
        AsyncWebServerRequest request;
        request.declared = n;
        denyAllocation = true;
        handler.accumulateBody(&request, data, n, 0, n);
        denyAllocation = false;
        handler.handleEstimate(&request);
        assert(request.status == 503 && !liveBody && events.empty());
    }
    {
        AsyncWebServerRequest request;
        request.declared = n;
        request.authenticated = false;
        handler.accumulateBody(&request, data, n, 0, n);
        handler.handleEstimate(&request);
        assert(request.status == 401 && !liveBody && !request._tempObject);
    }
    {
        struct RejectAllocator : ArduinoJson::Allocator {
            void* allocate(size_t) override { return nullptr; }
            void* reallocate(void*, size_t) override { return nullptr; }
            void deallocate(void*) override {}
        } allocator;
        AsyncWebServerRequest request;
        request.declared = n;
        handler.accumulateBody(&request, data, n, 0, n);
        JsonDocument doc(&allocator);
        assert(!handler.parseBody(&request, doc));
        assert(request.status == 503 && !liveBody && !request._tempObject);
    }
}

int main() {
    NetworkManager network;
    WebHandlerContext context{&network};
    FeatureRequestFixture handler{{&context}};
    bodyCases(handler);
    auto& manager = Manager::instance();
#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
    reset();
    AsyncWebServerRequest foreign;
    foreign.body["features"][FASTBEE_ENABLE_ESP_NOW ? "espNow" : "wifiCsi"]["enabled"] = true;
    foreign.sameOrigin = false;
    handler.handleConfig(&foreign);
    assert(foreign.status == 403 && events.empty());
    handler.handleApply(&foreign);
    assert(foreign.status == 403 && events.empty() && !SystemRebooter::calls);
#endif
#if FASTBEE_ENABLE_CAMERA
    auto& camera = FastBee::Camera::camera;
    reset();
    AsyncWebServerRequest stop;
    stop.body["features"]["camera"]["enabled"] = false;
    stop.sameOrigin = false;
    handler.handleConfig(&stop);
    assert(stop.status == 403 && events.empty() && !camera.held);
    stop.sameOrigin = true;
    stop.developer = false;
    handler.handleApply(&stop);
    assert(stop.status == 403 && events.empty() && !camera.held && !SystemRebooter::calls);
    stop.developer = true;
    manager.nextResult = Manager::ConfigUpdateResult::SAVE_FAILED;
    handler.handleConfig(&stop);
    assert(stop.status == 500 && stop.error == "CAMERA_DISABLE_NOT_SAVED" && camera.held);
    assert(events == std::vector<std::string>{"camera:pending"});
    reset();
    assert(handler.persistFeatureUpdate(update(true)) == Result::SAVED && camera.held);
    reset();
    handler.handleConfig(&stop);
    assert(stop.status == 200 && camera.held && !SystemRebooter::calls);
    assert((events == std::vector<std::string>{"camera:pending", "save", "camera:off", "logger:off", "response"}));
    assert(stop.response["data"]["requiresRestart"] == false);
    assert(stop.response["data"]["camera"]["requested"] == false);
    assert(stop.response["data"]["camera"]["cleanupPending"] == true);
    camera.complete = true;
    handler.handleConfig(&stop);
    assert(stop.response["data"]["camera"]["cleanupPending"] == false);
    camera.complete = false;
    camera.stuck = true;
    handler.handleConfig(&stop);
    assert(stop.response["data"]["requiresRestart"] == true);
    camera.stuck = false;
    manager.pendingRestart = true;
    stop.body["features"]["fileLogging"]["enabled"] = false;
    handler.handleConfig(&stop);
    assert(stop.response["data"]["requiresRestart"] == true);
    assert(stop.response["data"]["camera"]["cleanupPending"] == true);
    assert(!SystemRebooter::calls);
    reset();
    AsyncWebServerRequest start;
    start.body["features"]["camera"]["enabled"] = true;
    start.body["features"]["mdns"]["enabled"] = false;
    network.succeeds = false;
    handler.handleConfig(&start);
    assert(start.status == 500 && camera.held);
    assert(manager.publishes == 0);
    assert((events == std::vector<std::string>{"camera:blocked", "save", "mirror", "rollback"}));
    reset();
    network = NetworkManager{};
    handler.handleConfig(&start);
    assert(start.status == 200 && !camera.held);
    assert(manager.publishes == 1 && !manager.mdns);
    assert((events == std::vector<std::string>{"camera:blocked", "save", "mirror", "camera:on", "logger:off", "response"}));
    reset();
    network = NetworkManager{};
    stop.body["features"]["camera"]["enabled"] = "false";
    handler.handleConfig(&stop);
    assert(stop.status == 400 && events.empty() && !camera.held);
#endif

    // Unchanged screenPanel must not skip the real logger on either direction.
    reset(); manager.logging = LOGGER.enabled = true;
    assert(handler.persistFeatureUpdate(update(false)) == Result::SAVED);
    assert(!LOGGER.enabled && LOGGER.calls == 1);
    state(false, false, true, false);
    reset();
    assert(handler.persistFeatureUpdate(update(true)) == Result::SAVED);
    assert(LOGGER.enabled && LOGGER.calls == 1);
    state(true, true, true, false);

    // Logger synchronization precedes an independent screen lifecycle change.
    reset(); auto changeScreen = update(true);
    changeScreen["features"]["screenPanel"]["enabled"] = false;
    assert(handler.persistFeatureUpdate(changeScreen) == Result::SAVED);
#if FASTBEE_ENABLE_SCREEN_UI
    assert((events == std::vector<std::string>{"save", "logger:on", "screen:stop"}));
#else
    assert((events == std::vector<std::string>{"save", "logger:on"}));
#endif

    // Failed validation or the first durable write cannot change a driver.
    reset(); manager.nextResult = Manager::ConfigUpdateResult::NO_VALID_ENTRIES;
    assert(handler.persistFeatureUpdate(update(true)) == Result::NO_VALID_ENTRIES);
    assert(LOGGER.calls == 0 && !LOGGER.enabled);
    reset(); manager.nextResult = Manager::ConfigUpdateResult::SAVE_FAILED;
    assert(handler.persistFeatureUpdate(update(true)) == Result::FEATURE_SAVE_FAILED);
    assert(LOGGER.calls == 0 && !LOGGER.enabled);

    // Do not apply logging before a required compatibility mirror commits.
    reset(); network = NetworkManager{}; network.succeeds = false;
    auto mirrored = update(true); mirrored["features"]["mdns"]["enabled"] = false;
    assert(handler.persistFeatureUpdate(mirrored) == Result::MDNS_MIRROR_FAILED);
    assert(manager.publishes == 0);
    assert(LOGGER.calls == 0 && !manager.logging && manager.mdns);
    assert(network.wifiConfig.enableMDNS && !network.applies && network.wifiConfig.unrelated == 42);
    assert((events == std::vector<std::string>{"save", "mirror", "rollback"}));
    reset(); manager.rollbackSucceeds = false;
    assert(handler.persistFeatureUpdate(mirrored) == Result::MDNS_MIRROR_FAILED);
    assert(manager.publishes == 0);
    assert(LOGGER.calls == 0 && events.back() == "reload");
    reset(); network = NetworkManager{};
    assert(handler.persistFeatureUpdate(mirrored) == Result::SAVED);
    assert(manager.publishes == 1 && manager.logging && !manager.mdns);
    assert(!network.wifiConfig.enableMDNS && network.applies == 1 && network.wifiConfig.unrelated == 42);
    assert((events == std::vector<std::string>{"save", "mirror", "logger:on"}));

    // No network object is required for changes that leave mDNS untouched.
    reset(); FeatureRouteHandler noNetwork{nullptr};
    assert(noNetwork.persistFeatureUpdate(update(true)) == Result::SAVED && LOGGER.enabled);
    reset();
    assert(noNetwork.persistFeatureUpdate(mirrored) == Result::MDNS_MIRROR_FAILED);
    assert(LOGGER.calls == 0 && !manager.logging);

    // Persisted intent is not proof of a successful real logger enable.
    reset(); network = NetworkManager{}; LOGGER.rejectEnable = true;
    assert(handler.persistFeatureUpdate(update(true)) == Result::SAVED);
    assert(manager.logging && !LOGGER.enabled);
    state(true, false, false, true);
    JsonDocument blocked;
    appendFileLoggingApplyState(blocked.to<JsonObject>());
    assert(blocked["fileLogging"]["warning"].as<std::string>() == "NOT_APPLIED");
    reset(); manager.runtimeDisabled = true;
    assert(handler.persistFeatureUpdate(update(true)) == Result::SAVED);
    assert(manager.logging && !LOGGER.enabled);
    state(true, false, false, true);
    blocked.clear();
    appendFileLoggingApplyState(blocked.to<JsonObject>());
    assert(blocked["fileLogging"]["warning"].as<std::string>() == "POLICY_DISABLED");

    // NORMAL recovery must keep the user's latest OFF choice, not saved ON.
    reset(); manager.runtimeDisabled = true;
    HealthMonitor health;
    health._savedFileLogging = true;
    health.recover(MemoryGuardLevel::NORMAL);
    assert(!LOGGER.enabled && LOGGER.calls == 1 && !health._degradationActive);
    assert(health.restoreCalls == 1 && health._criticalStartTime == 0);
    assert(LOGGER.level == health._savedLogLevel);
    assert((events == std::vector<std::string>{"clear", "logger:off"}));

    // Clear only the temporary guard before reading current ON policy.
    reset(); manager.logging = manager.runtimeDisabled = true; health = HealthMonitor{};
    health._savedFileLogging = false;
    health.recover(MemoryGuardLevel::NORMAL);
    assert(LOGGER.enabled && !manager.runtimeDisabled);
    assert((events == std::vector<std::string>{"clear", "logger:on"}));
    for (bool deniedByBuild : {false, true}) {
        reset(); manager.logging = manager.runtimeDisabled = true; health = HealthMonitor{};
        if (deniedByBuild) manager.compiled = false;
        else manager.budget = false;
        health.recover(MemoryGuardLevel::NORMAL);
        assert(!LOGGER.enabled && !manager.runtimeDisabled);
    }

    // Repeated NORMAL samples must not repeatedly apply/restart the logger.
    reset(); health = HealthMonitor{}; health._degradationActive = false;
    health.recover(MemoryGuardLevel::NORMAL);
    assert(LOGGER.calls == 0 && health.restoreCalls == 0);

    // Exercise both real entry points, not a reconstruction of their dispatch.
    for (bool apply : {false, true}) {
        auto invoke = [&](AsyncWebServerRequest* request) {
            if (apply) handler.handleApply(request);
            else handler.handleConfig(request);
        };
        reset(); network = NetworkManager{};
        AsyncWebServerRequest success;
        success.body.set(update(true)); success.body["inputMarker"] = "must not leak into response";
        invoke(&success);
        assert(success.status == 200 && success.response["success"].as<bool>());
        assert(success.response["features"].isNull() && success.response["inputMarker"].isNull());
        const auto logging = success.response["data"]["fileLogging"];
        assert(logging["requested"].as<bool>() && logging["enabled"].as<bool>() && logging["applied"].as<bool>());
        if (apply) {
            assert(success.response["data"]["rebootIn"].as<int>() == 3);
            assert(success.response["data"]["requiresRestart"].isNull());
            assert(success.response["message"].isNull());
            assert(SystemRebooter::calls == 1 && SystemRebooter::delay == 3000);
            assert(SystemRebooter::message == "Feature config applied");
            assert(events[events.size() - 2] == "response" && events.back() == "reboot");
        } else {
            assert(success.response["data"]["requiresRestart"] == false);
            assert(success.response["data"]["rebootIn"].isNull());
            assert(success.response["message"].as<std::string>() == "Feature config saved");
            assert(SystemRebooter::calls == 0 && events.back() == "response");
            manager.pendingRestart = true;
            invoke(&success);
            assert(success.response["data"]["requiresRestart"] == true);
            assert(success.response["message"].as<std::string>() == "Feature config saved (reboot required to apply)");
            assert(SystemRebooter::calls == 0);
        }

        reset(); AsyncWebServerRequest unauthenticated;
        unauthenticated.authenticated = false; invoke(&unauthenticated);
        assert(unauthenticated.status == 401 && unauthenticated.parseCalls == 0);
        assert(events.empty() && SystemRebooter::calls == 0 && LOGGER.calls == 0);

        reset(); AsyncWebServerRequest malformed;
        malformed.bodyValid = false; invoke(&malformed);
        assert(malformed.status == 400 && malformed.parseCalls == 1);
        assert(events.empty() && SystemRebooter::calls == 0 && LOGGER.calls == 0);

        for (auto failure : {Manager::ConfigUpdateResult::NO_VALID_ENTRIES, Manager::ConfigUpdateResult::SAVE_FAILED}) {
            reset(); manager.nextResult = failure; AsyncWebServerRequest request;
            request.body.set(update(true)); invoke(&request);
            if (failure == Manager::ConfigUpdateResult::NO_VALID_ENTRIES) {
                assert(request.status == 400 && request.error == "No valid feature entries");
            } else {
                assert(request.status == 500 && request.error == "Failed to save feature config");
            }
            assert(events.empty() && SystemRebooter::calls == 0 && LOGGER.calls == 0);
        }

        reset(); network.succeeds = false; AsyncWebServerRequest mirrorFailure;
        mirrorFailure.body.set(mirrored); invoke(&mirrorFailure);
        assert(mirrorFailure.status == 500 && mirrorFailure.error == "Failed to synchronize mDNS compatibility config");
        assert(!manager.logging && manager.mdns);
        assert(SystemRebooter::calls == 0 && LOGGER.calls == 0);
        assert((events == std::vector<std::string>{"save", "mirror", "rollback"}));

        reset(); network = NetworkManager{}; LOGGER.rejectEnable = true;
        AsyncWebServerRequest deferred;
        deferred.body.set(update(true)); invoke(&deferred);
        assert(deferred.status == 200 && manager.logging && !LOGGER.enabled);
        const auto deferredLogging = deferred.response["data"]["fileLogging"];
        assert(deferredLogging["requested"].as<bool>() && !deferredLogging["enabled"].as<bool>() && !deferredLogging["applied"].as<bool>());
        assert(deferredLogging["warning"].as<std::string>() == "NOT_APPLIED");
    }
}
