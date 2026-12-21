#include <cassert>
#include <memory>
#include "core/AiConfig.h"
#include "core/AiFeatureLifecycle.h"
#include "core/RuntimeFeatureManager.h"

namespace FastBee {
void RuntimeFeatureManager::generateDefaults() {}
void RuntimeFeatureManager::syncBudgetState() {}
bool RuntimeFeatureManager::applyDependencyRules() { return false; }
#include "registry.inc"
}

static AiConfig saved;
bool AiConfigStore::load(AiConfig& out, String&) {
    out = saved;
    return true;
}

struct AiConversationManager {
    bool isRunning() const { return true; }
    bool isWorkerActive() const { return true; }
    void requestStop() { assert(false); }
};
struct AiRuntime { AiConversationManager conversation; };
static std::unique_ptr<AiRuntime> aiRuntime;
static int starts = 0;
static bool resourcesAvailable = true;
void startAiRuntime() {
    ++starts;
    if (resourcesAvailable) aiRuntime = std::make_unique<AiRuntime>();
}
struct FastBeeFramework {
    static FastBeeFramework* getInstance() {
        static FastBeeFramework framework;
        return &framework;
    }
    AiConversationManager* getAiConversationManager() const;
};

struct AsyncWebServerRequest {};
struct Response {
    int status = 0;
    String code;
    JsonDocument data;
    void sendSuccess(AsyncWebServerRequest*, JsonDocument& body) { data.set(body); }
    void sendError(AsyncWebServerRequest*, int value, const char* reason) {
        status = value;
        code = reason;
    }
};
struct AiRouteHandler {
    Response* ctx_;
    bool admit(AsyncWebServerRequest*) { return true; }
    void handleConfigGet(AsyncWebServerRequest*);
    void submitValidated(AsyncWebServerRequest* request) {
#include "guard.inc"
        assert(false && "compatibility-only build unexpectedly reached provider submission");
    }
};
#include "runtime.inc"

static void checkMode(bool cloud) {
    saved.useCloudAssistant = cloud;
    syncAiFeature();
    syncAiFeature();
    assert(starts == 0 && !aiRuntime);
    Response response;
    AiRouteHandler route{&response};
    route.handleConfigGet(nullptr);
    auto data = response.data.as<JsonObjectConst>();
    assert(data["localCompiled"] == true && data["mcpConfigBridge"] == true);
    assert(data["useCloudAssistant"] == cloud && data["apiKeyConfigured"] == !saved.apiKey.isEmpty());
    assert(data["enabled"] == false && data["active"] == false);
    route.submitValidated(nullptr);
    assert(response.status == (cloud ? 409 : 503));
    assert(response.code == (cloud ? "AI_CLOUD_ASSISTANT_SELECTED" : "AI_NOT_ACTIVE"));
}

int main() {
    checkMode(false);
    saved.apiKey = "fixture";
    checkMode(false);
    checkMode(true);
    checkMode(false);
    // The missing feature stops admission before the worker can request resources.
    resourcesAvailable = false;
    checkMode(false);
    resourcesAvailable = true;
    checkMode(false);
}
