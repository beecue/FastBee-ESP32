#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <vector>
#include <LittleFS.h>
#include "systems/ConfigStorage.h"
#include "core/AiConfig.h"

namespace FastBee {

enum class ManagedAdapterApplyStatus : uint8_t {
    Persisted,
    PendingRestart,
    SaveFailed,
    Unknown,
    Rejected,
};

struct ManagedAdapterApplyResult {
    ManagedAdapterApplyStatus status = ManagedAdapterApplyStatus::Rejected;
    bool pendingRestart = false;
    String error;
};

void restoreMaskedSecrets(JsonVariant, JsonVariantConst, const std::vector<const char*>&) {}

class StorageSectionAdapter {
public:
    StorageSectionAdapter(const char*, const char*, bool,
                          std::vector<const char*>, std::vector<const char*> secrets)
        : secrets_(std::move(secrets)) {}
    virtual ~StorageSectionAdapter() = default;
    virtual bool writeSecret(const String&, const String&, String&) { return false; }

    ManagedAdapterApplyResult apply(JsonVariantConst candidate, String& error) {
        return applySection(candidate, error);
    }

protected:
    virtual void setDefault(JsonDocument&) {}
    virtual bool readRaw(JsonDocument&, String&) { return false; }
    virtual bool validateSection(JsonVariantConst, String&) { return true; }
    virtual bool readPlain(JsonDocument&, String& error) {
        error = "UNEXPECTED_BASE_READ";
        return false;
    }
    virtual ManagedAdapterApplyResult applySection(JsonVariantConst, String&) {
        return {};
    }

    std::vector<const char*> secrets_;
};

namespace {
#include "ai_mcp_url_adapter.inc"
}

}

int main() {
    g_mockFiles.clear();
    g_mockFileTimes.clear();

    AiConfigStore store;
    AiConfig initial;
    initial.mcpBaseUrl = "https://mcp.example.test";
    String error;
    assert(store.saveProvider(initial, error));

    FastBee::AiKeyAdapter adapter;
    JsonDocument candidate;
    candidate["baseUrl"] = "https://api.deepseek.com";
    candidate["model"] = "deepseek-chat";
    const auto applied = adapter.apply(candidate, error);
    assert(applied.status == FastBee::ManagedAdapterApplyStatus::Persisted);

    AiConfig reloaded;
    assert(store.load(reloaded, error));
    assert(reloaded.mcpBaseUrl == "https://mcp.example.test");
    return 0;
}
