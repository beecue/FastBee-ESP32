#include "protocols/RemoteResourceManager.h"
#if FASTBEE_ENABLE_REMOTE_RESOURCES
#include "protocols/RemoteResourceModel.h"
#include "protocols/MQTTClient.h"
#include "systems/ConfigStorage.h"
#include "core/FastBeeFramework.h"
#if FASTBEE_ENABLE_SCREEN_UI
#include "core/RuntimeFeatureManager.h"
#endif
#include "core/PeriphExecManager.h"
#include "network/NetworkManager.h"
#include "network/OTAManager.h"
#include "network/ProtocolSecret.h"
#include "network/TlsMemory.h"
#include <HTTPClient.h>
#include <LittleFS.h>
#include <WiFiClientSecure.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <esp_heap_caps.h>
#include <freertos/task.h>
#include <time.h>

namespace {
extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");
class Guard {
    SemaphoreHandle_t mutex_;
public:
    explicit Guard(SemaphoreHandle_t m, TickType_t wait = portMAX_DELAY)
        : mutex_(m && xSemaphoreTakeRecursive(m, wait) == pdTRUE ? m : nullptr) {}
    explicit operator bool() const { return mutex_ != nullptr; }
    ~Guard() { if (mutex_) xSemaphoreGiveRecursive(mutex_); }
};
using FastBee::WeatherSchedule::Reason;
using FastBee::WeatherSchedule::due;
using namespace FastBee::WeatherSchedule;

bool weatherNetworkConnected() {
    auto* fw=FastBeeFramework::getInstance();
    auto* network=fw ? static_cast<FBNetworkManager*>(fw->getNetworkManager()) : nullptr;
    return network && network->isNetworkConnected();
}

bool automaticWeatherEnabled() {
#if FASTBEE_ENABLE_SCREEN_UI
    return FastBee::RuntimeFeatureManager::instance().shouldEnable("screenPanel");
#else
    return false;
#endif
}

bool otaBusy() {
#if FASTBEE_ENABLE_OTA
    auto* fw=FastBeeFramework::getInstance();
    return fw && fw->getOTAManager() && fw->getOTAManager()->isOTAInProgress();
#else
    return false;
#endif
}
String escaped(const String& text) {
    String out; out.reserve(text.length()*2);
    const char* hex="0123456789ABCDEF";
    for (size_t i=0;i<text.length();++i) {
        uint8_t c=text[i];
        if (isalnum(c) || c=='-' || c=='_' || c=='.' || c=='~') out+=char(c);
        else { out+='%'; out+=hex[c>>4]; out+=hex[c&15]; }
    }
    return out;
}
class BoundedResponse : public Stream {
    uint32_t started_=millis();
public:
    String body;
    bool exceeded=false;
    BoundedResponse() { body.reserve(2048); }
    size_t write(uint8_t b) override { return write(&b,1); }
    size_t write(const uint8_t* bytes,size_t len) override {
        if (millis()-started_>15000U || body.length()+len>FastBee::RemoteResourceModel::MAX_BODY) { exceeded=true; return 0; }
        return body.concat(reinterpret_cast<const char*>(bytes),len) ? len : 0;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
};
bool fetchWeather(JsonObjectConst source,JsonDocument& normalized,Reason& reason,Diagnostics& memory) {
    auto fail=[&](Reason value) { reason=value; return false; };
    if (!FastBee::RemoteResourceModel::supportedWeather(source)) return fail(Reason::Provider);
    const bool open=source["provider"]=="open-meteo";
    // Each leg independently admits TLS, closes the socket and frees its response.
    auto request=[&](const String& url, JsonDocument& parsed) {
        auto* fw=FastBeeFramework::getInstance();
        auto* network=fw ? static_cast<FBNetworkManager*>(fw->getNetworkManager()) : nullptr;
        const bool tlsPsram=FastBee::TlsMemory::usesPsram();
        memory.sampledAtMs=millis(); memory.phase="worker_admission";
        memory.workerFree=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        memory.workerLargest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        memory.requiredFree=requiredFree(false,tlsPsram);
        memory.requiredLargest=requiredLargest(false,tlsPsram);
        reason=admission(network && network->isNetworkConnected(), time(nullptr)>=1577836800,
            otaBusy(), memory.workerFree, memory.workerLargest,
            network && network->getNetworkType()==NetworkType::NET_4G, false, tlsPsram);
        if (reason!=Reason::None) { memory.phase="worker_blocked"; return false; }
        WiFiClientSecure secure;
        HTTPClient http;
        {
            const size_t caSize=x509_crt_bundle_end-x509_crt_bundle_start;
            if (!caSize) return fail(Reason::TlsConfiguration);
            secure.setCACertBundle(x509_crt_bundle_start,caSize);
            secure.setHandshakeTimeout(10);
        }
        if (!http.begin(static_cast<NetworkClient&>(secure),url)) return fail(Reason::Transport);
        http.setConnectTimeout(5000);
        http.setTimeout(8000);
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        http.setReuse(false);
        http.addHeader("Accept","application/json");
        const int status=http.GET();
        memory.phase="request_completed"; memory.sampledAtMs=millis();
        memory.requestFree=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        memory.requestLargest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        if (status<=0) {
            http.end(); return fail(Reason::Transport);
        }
        const Reason httpReason=status==401 || status==403 ? (open ? Reason::Provider : Reason::Authentication) :
            status==429 ? Reason::RateLimit : status!=200 ? Reason::Provider : Reason::None;
        if (status>=300 && status<400) {
            reason=Reason::Provider;
            http.end(); return false;
        }
        if (http.getSize()>static_cast<int>(FastBee::RemoteResourceModel::MAX_BODY)) { http.end(); return fail(Reason::Response); }
        BoundedResponse response;
        const int received=http.writeToStream(&response);
        http.end();
        if (received<0 || response.exceeded || !response.body.length()) return fail(Reason::Response);
        auto e=deserializeJson(parsed,response.body.c_str(), response.body.length(),DeserializationOption::NestingLimit(12));
        if (e) return fail(httpReason==Reason::None ? Reason::Response : httpReason);
        reason=open ? Reason::None : FastBee::RemoteResourceModel::providerFailure(parsed.as<JsonVariantConst>());
        if (reason!=Reason::None) return false;
        if (httpReason!=Reason::None) return fail(httpReason);
        return true;
    };
    JsonDocument parsed;
    const char* location=source["location"] | "";
    if (!*location) return fail(Reason::Location);
    if (open) {
        String city="北京";
        String coordinates="latitude=39.9075&longitude=116.3972";
        if (strcmp(location,"北京") && strcmp(location,"北京市") && strcasecmp(location,"beijing")) {
            const char* key=source["apiKey"] | "";
            if (*key && strstr(location,key)) return fail(Reason::Location);
            JsonDocument geo;
            String search="https://geocoding-api.open-meteo.com/v1/search?name=";
            search+=escaped(location);
            search+="&count=1&language=zh&format=json";
            if (!request(search,geo)) return false;
            const auto result=geo["results"][0].as<JsonObjectConst>();
            if (!geo["error"].isNull() || !result["latitude"].is<double>() || !result["longitude"].is<double>() ||
                !FastBee::RemoteResourceModel::boundedText(result["name"],80,true)) return fail(Reason::Location);
            const double lat=result["latitude"].as<double>(), lon=result["longitude"].as<double>();
            if (!std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat)>90 || std::abs(lon)>180)
                return fail(Reason::Location);
            city=result["name"].as<const char*>();
            coordinates=String("latitude=")+String(lat,5)+"&longitude="+String(lon,5);
        }
        String url="https://api.open-meteo.com/v1/forecast?";
        url+=coordinates;
        url+="&current=temperature_2m,weather_code,is_day,relative_humidity_2m&timeformat=unixtime&temperature_unit=celsius";
        if (!request(url,parsed)) return false;
        if (!FastBee::RemoteResourceModel::parseOpenMeteo(parsed.as<JsonVariantConst>(),city.c_str(),
                time(nullptr),normalized.to<JsonObject>()) || normalized.overflowed()) return fail(Reason::Response);
        return true;
    }
    // Only the fixed Seniverse endpoint can receive its stored API key.
    String url="https://api.seniverse.com/v3/weather/now.json";
    url+="?key="+escaped(source["apiKey"] | "");
    url+="&location="+escaped(location)+"&language=zh-Hans&unit=c";
    if (!request(url,parsed)) return false;
    std::string parseError;
    bool ok=FastBee::RemoteResourceModel::parseWeather(source,parsed.as<JsonVariantConst>(),normalized.to<JsonObject>(),parseError);
    reason=ok ? Reason::None : Reason::Response; return ok;
}
}

namespace FastBee {
RemoteResourceManager& RemoteResourceManager::instance() { static RemoteResourceManager manager; return manager; }

bool RemoteResourceManager::initialize() {
    if (!mutex_) mutex_=xSemaphoreCreateRecursiveMutex();
    if (!mutex_) return false;
    Guard lock(mutex_);
    if (activeExternalCommits_) return false;
    weatherReady_ = false;
    JsonDocument all;
    if (!ConfigStorage::getInstance().loadJSONConfig("/config/protocol.json",all)) return false;
    weatherRevision_ = all["screenWeatherRevision"] | 1U;
    weatherMigration_.clear();
    JsonDocument sources;
    RemoteResourceModel::migrateWeather(all.as<JsonVariantConst>(),sources.to<JsonObject>(),weatherMigration_.to<JsonObject>());
    const bool migrated = (all["screenWeatherVersion"] | 0) == 1;
    // The backup precedes the single atomic protocol write. No screen/rule files
    // are rewritten here, so a failed write simply retries on next initialization.
    if (!migrated && (all["weatherSources"].size() || all["remoteChannels"].size())) {
        const char* backup = "/config/protocol.pre-screen-weather.json";
        if (!LittleFS.exists(backup) && !ConfigStorage::getInstance().saveJSONConfig(backup, all)) return false;
    }
    for (JsonObjectConst channel : all["remoteChannels"].as<JsonArrayConst>()) {
#if FASTBEE_ENABLE_PERIPH_EXEC
        PeriphExecManager::getInstance().invalidateObservation(
            String("remote.")+(channel["id"] | ""),"Source retired",String());
#endif
        const String topic = channel["stateTopic"] | "";
        if (topic.length() && retiredTopics_.size() < 8 &&
            std::find(retiredTopics_.begin(),retiredTopics_.end(),topic)==retiredTopics_.end()) retiredTopics_.push_back(topic);
    }
    const bool noSource = !all["weatherSources"].size();
    if (!migrated && !(weatherMigration_["required"] | false)) {
        all["remoteChannels"] = sources["remoteChannels"];
        // A blank installation follows the screen switch. Never persist its
        // transient default as an explicitly enabled or disabled weather feed.
        if (noSource) all["weatherSources"].to<JsonArray>();
        else all["weatherSources"] = sources["weatherSources"];
        all["screenWeatherVersion"] = 1; all["screenWeatherRevision"] = weatherRevision_;
        all["screenWeatherMigration"] = weatherMigration_;
        if (!ConfigStorage::getInstance().saveJSONConfig("/config/protocol.json",all)) return false;
    } else if (migrated && !(weatherMigration_["required"] | false) && all["screenWeatherMigration"].is<JsonObjectConst>()) {
        weatherMigration_.set(all["screenWeatherMigration"]);
    }
    automaticScreenWeather_ = noSource && !(weatherMigration_["required"] | false);
    if (automaticScreenWeather_) sources["weatherSources"][0]["enabled"] = automaticWeatherEnabled();
    std::string error;
    if (!RemoteResourceModel::validate(sources.as<JsonVariantConst>(),error)) return false;
    applyConfig(sources.as<JsonVariantConst>());
    return true;
}

void RemoteResourceManager::getScreenWeather(JsonObject out) {
    Guard lock(mutex_);
    const auto source = config_["weatherSources"][0].as<JsonObjectConst>();
    out["revision"] = weatherRevision_; out["id"] = source["id"] | "local";
    out["provider"] = source["provider"] | "open-meteo";
    out["enabled"] = source["enabled"] | false; out["location"] = source["location"] | "beijing";
    out["intervalSeconds"] = source["intervalSeconds"] | 1800U;
    out["hasApiKey"] = strlen(source["apiKey"] | "") != 0;
    out["migration"] = weatherMigration_;
    JsonObject status = out["status"].to<JsonObject>();
    if (!getWeatherTestStatus(String(source["id"] | "local"), status)) status["status"] = "disabled";
}

bool RemoteResourceManager::saveScreenWeather(JsonVariantConst submitted, String& error) {
    if (!mutex_) { error = "Weather settings unavailable"; return false; }
#if FASTBEE_ENABLE_PERIPH_EXEC
    // Never invert the rule-manager -> remote-resource lock order. A failed
    // snapshot is not an empty ruleset and cannot authorize source removal.
    std::vector<String> weatherReferences;
    const bool referencesAvailable=PeriphExecManager::getInstance().getWeatherRuleReferences(weatherReferences, true);
    if (!referencesAvailable) { error="Weather rule references unavailable"; return false; }
    // Reserve mutations without retaining the rule mutex across remote I/O.
    // Declared before Guard so the remote lock is released before the lease.
    struct ReferenceLease {
        ~ReferenceLease() { PeriphExecManager::getInstance().releaseWeatherRuleReferences(); }
    } referenceLease;
#endif
    Guard lock(mutex_);
    JsonDocument legacy;
    if ((weatherMigration_["required"] | false) &&
        !ConfigStorage::getInstance().loadJSONConfig("/config/protocol.json",legacy)) {
        error="Cannot load legacy weather"; return false;
    }
    JsonDocument next;
    std::string validation;
    if (!RemoteResourceModel::prepareScreenWeather(submitted,config_["weatherSources"][0],
            legacy.as<JsonVariantConst>(),weatherMigration_["required"] | false,
            weatherRevision_,next.to<JsonObject>(),validation)) { error=validation.c_str(); return false; }
#if FASTBEE_ENABLE_PERIPH_EXEC
    if (weatherMigration_["required"] | false) {
        if (!referencesAvailable) { error="Weather rule references unavailable"; return false; }
        const String selected=String("weather.")+(next["weatherSources"][0]["id"] | "local");
        for (const auto& reference : weatherReferences) {
            if (reference!=selected && !reference.startsWith(selected+".")) {
                error="Weather migration would remove a referenced source"; return false;
            }
        }
    }
#endif
    next["expectedWeatherRevision"] = weatherRevision_;
    if (!saveConfig(next.as<JsonVariantConst>(),error)) return false;
    weatherMigration_["required"] = false; weatherMigration_.remove("candidates"); return true;
}

void RemoteResourceManager::applyConfig(JsonVariantConst config) {
    // A repeated form save must not reset freshness, manual rate limits or a
    // request already in flight when the source settings have not changed.
    if (config_.as<JsonVariantConst>() == config) {
        weatherReady_ = !config_.overflowed();
        return;
    }
#if FASTBEE_ENABLE_PERIPH_EXEC
    for (const char* collection : {"remoteChannels", "weatherSources"}) {
        for (JsonObjectConst previous : config_[collection].as<JsonArrayConst>()) {
            if (!(previous["enabled"] | false)) continue;
            const String id = previous["id"] | "";
            JsonObjectConst next;
            for (JsonObjectConst candidate : config[collection].as<JsonArrayConst>()) {
                if (id == (candidate["id"] | "") && (candidate["enabled"] | false)) { next = candidate; break; }
            }
            const String previousRevision = RemoteResourceModel::sourceRevision(previous).c_str();
            const String nextRevision = next.isNull() ? String() : String(RemoteResourceModel::sourceRevision(next).c_str());
            if (previousRevision == nextRevision) continue;
            const String reason = next.isNull() ? "Source removed or disabled" : "Source mapping changed";
            if (!strcmp(collection, "remoteChannels")) {
                PeriphExecManager::getInstance().invalidateObservation("remote." + id, reason, nextRevision);
            } else {
                for (const char* field : {"temperature", "humidity"})
                    PeriphExecManager::getInstance().invalidateObservation("weather." + id + "." + field, reason, nextRevision);
            }
        }
    }
#endif
    config_.set(config); ++generation_; weather_.clear();
    for (JsonObjectConst w:config_["weatherSources"].as<JsonArrayConst>()) {
        if (!(w["enabled"] | false)) continue;
        WeatherState s; s.id=w["id"].as<String>();
        s.sourceRevision=RemoteResourceModel::sourceRevision(w).c_str();
        weather_.push_back(std::move(s));
    }
    weatherReady_ = !config_.overflowed();
}

void RemoteResourceManager::redact(JsonObject config) {
    ProtocolSecret::redactRemoteConfig(config);
}

bool RemoteResourceManager::beginProtocolConfigTransaction(uint32_t timeoutMs) {
    if (!mutex_ ||
        xSemaphoreTakeRecursive(mutex_, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
        return false;
    }
    if (activeExternalCommits_) {
        xSemaphoreGiveRecursive(mutex_);
        return false;
    }
    return true;
}

void RemoteResourceManager::endProtocolConfigTransaction() {
    if (mutex_) xSemaphoreGiveRecursive(mutex_);
}

#if FASTBEE_ENABLE_PERIPH_EXEC
bool RemoteResourceManager::beginObservationCommit(
    bool weatherSource, const String& id, const String& sourceRevision,
    uint32_t generation) {
    Guard lock(mutex_);
    if (generation != generation_) return false;
    if (!weatherSource) return false;
    const char* collection = "weatherSources";
    for (JsonObjectConst source : config_[collection].as<JsonArrayConst>()) {
        if (!(source["enabled"] | false) || id != (source["id"] | "")) continue;
        if (sourceRevision != RemoteResourceModel::sourceRevision(source).c_str()) {
            return false;
        }
        ++activeExternalCommits_;
        return true;
    }
    return false;
}
#endif

void RemoteResourceManager::endExternalCommit() {
    Guard lock(mutex_);
    if (activeExternalCommits_) --activeExternalCommits_;
}

void RemoteResourceManager::getConfig(JsonObject out) {
    Guard lock(mutex_);
    out["remoteChannels"]=config_["remoteChannels"];
    out["weatherSources"]=config_["weatherSources"];
    if (!out["remoteChannels"].is<JsonArray>()) out["remoteChannels"].to<JsonArray>();
    if (!out["weatherSources"].is<JsonArray>()) out["weatherSources"].to<JsonArray>();
    redact(out);
    out["capabilities"]["maxRemoteChannels"]=0;
    out["capabilities"]["maxWeatherSources"]=1;
    out["capabilities"]["maxForecastDays"]=0;
    out["capabilities"]["weatherTestRead"]=true;
    out["capabilities"]["weatherTestMinIntervalSeconds"]=300;
}

void RemoteResourceManager::getConfigPlain(JsonObject out) {
    Guard lock(mutex_);
    out["remoteChannels"]=config_["remoteChannels"];
    out["weatherSources"]=config_["weatherSources"];
    if (!out["remoteChannels"].is<JsonArray>()) out["remoteChannels"].to<JsonArray>();
    if (!out["weatherSources"].is<JsonArray>()) out["weatherSources"].to<JsonArray>();
}

bool RemoteResourceManager::saveConfig(JsonVariantConst submitted,String& error) {
    if (!mutex_) { error="Remote resources not initialized"; return false; }
    Guard lock(mutex_);
    if (activeExternalCommits_) {
        error="Remote state is being committed; retry shortly";
        return false;
    }
    if (!submitted["expectedWeatherRevision"].is<uint32_t>() || submitted["expectedWeatherRevision"].as<uint32_t>() != weatherRevision_) { error="Use screen weather settings"; return false; }
    if (submitted["remoteChannels"].size() || submitted["weatherSources"].size() != 1) { error="Remote channels are retired; one weather source is supported"; return false; }
    JsonDocument next; next.set(submitted);
    next.remove("expectedWeatherRevision");
    std::string validation;
    if (!RemoteResourceModel::validate(next.as<JsonVariantConst>(),validation)) { error=validation.c_str(); return false; }
    JsonDocument all;
    if (!ConfigStorage::getInstance().loadJSONConfig("/config/protocol.json",all)) { error="Cannot load existing protocol configuration"; return false; }
    if ((all["screenWeatherRevision"] | 1U) != weatherRevision_) { error="Weather revision conflict; refresh configuration"; return false; }
    JsonObject migration = all["screenWeatherMigration"].to<JsonObject>();
    migration.set(weatherMigration_.as<JsonVariantConst>());
    migration["required"] = false; migration.remove("candidates");
    all["screenWeatherVersion"] = 1; all["screenWeatherRevision"] = weatherRevision_ + 1;
    all["remoteChannels"]=next["remoteChannels"];
    all["weatherSources"]=next["weatherSources"];
    if (!ConfigStorage::getInstance().saveJSONConfig("/config/protocol.json",all)) { error="Cannot save remote resources"; return false; }
    ++weatherRevision_;
    automaticScreenWeather_ = false;
    applyConfig(next.as<JsonVariantConst>());
    error=""; return true;
}

bool RemoteResourceManager::knowsConfiguredSource(const String& ref) {
    Guard lock(mutex_);
    return RemoteResourceModel::knowsWeatherSource(config_.as<JsonVariantConst>(), ref);
}

void RemoteResourceManager::appendChoices(JsonArray sources,JsonArray controls) {
    Guard lock(mutex_);
    (void)controls;
    for (JsonObjectConst w:config_["weatherSources"].as<JsonArrayConst>()) {
        if (!RemoteResourceModel::identifier(w["id"] | "") || !w["enabled"].is<bool>()) continue;
        String ref=String("weather.")+(w["id"] | "");
        JsonObject group=sources.add<JsonObject>(); group["id"]=ref; group["sourceRef"]=ref; group["label"]=w["label"]; group["type"]="weather"; group["group"]="weather";
        if (!(w["enabled"] | false)) {
            group["available"]=false;
            group["unavailable"]=true;
            group["error"]="天气未启用";
            continue;
        }
        for (auto field:{"temperature"}) {
            JsonObject s=sources.add<JsonObject>(); s["id"]=ref+"."+field; s["sourceRef"]=ref+"."+field;
            s["label"]=String(w["label"] | "")+" "+field; s["type"]="number"; s["unit"]=!strcmp(field,"temperature") ? "°C":"%"; s["group"]="weather";
        }
    }
}

bool RemoteResourceManager::getValue(const String& ref,JsonObject out) {
    Guard lock(mutex_);
    const uint32_t now=millis();
    for (auto& s:weather_) {
        String base=String("weather.")+s.id;
        if (ref!=base && !ref.startsWith(base+".")) continue;
        JsonObjectConst cfg;
        for (JsonObjectConst w:config_["weatherSources"].as<JsonArrayConst>()) if (s.id==w["id"].as<String>()) { cfg=w; break; }
        out["sourceRef"]=ref; out["updatedMs"]=s.updatedMs; out["error"]=s.error;
        out["reason"]=code(s.reason);
        const bool available=weatherReady_ && s.known && s.reason==Reason::None && !s.failures && !s.error.length();
        const bool stale=now-s.updatedMs>(cfg["staleAfterSeconds"] | 3600U)*1000U;
        out["quality"]=!available ? "unknown" : stale ? "stale" : "good";
        // Diagnostics keep the previous preview. Cards only show current data.
        if (!available || stale) {
            out.remove("weather"); out.remove("value"); out.remove("unit");
            return ref==base || ref==base+".temperature" || ref==base+".humidity";
        }
        if (ref==base) {
            out["weather"]=s.value.as<JsonVariantConst>();
            out["unit"]=s.value["unit"];
        } else {
            String fieldName=ref.substring(base.length()+1);
            if (fieldName!="temperature" && fieldName!="humidity") return false;
            out["value"]=s.value[fieldName]; out["unit"]=fieldName=="temperature" ? "°C":"%";
            if (out["value"].isNull()) out["quality"]="unknown";
        }
        return true;
    }
    return false;
}

bool RemoteResourceManager::execute(const String& id,bool target,String& status,String& error) {
    (void)id; (void)target; status="retired"; error="Remote channels are retired"; return false;
}
bool RemoteResourceManager::execute(const String& id,const String& numericValue,String& status,String& error) {
    (void)id; (void)numericValue; status="retired"; error="Remote channels are retired"; return false;
}
bool RemoteResourceManager::consumeMqtt(const String& topic,const String& payload) {
    (void)topic; (void)payload; return false;
}
void RemoteResourceManager::handleMqtt(MQTTClient* client) {
#if FASTBEE_ENABLE_MQTT
    if (!client || !client->getIsConnected()) return;
    String topic;
    { Guard lock(mutex_); if (!retiredTopics_.empty()) topic=retiredTopics_.back(); }
    // Only retire subscriptions created by the removed dedicated channel feature.
    if (topic.length() && client->unsubscribeExact(topic)) {
        Guard lock(mutex_);
        retiredTopics_.erase(std::remove(retiredTopics_.begin(),retiredTopics_.end(),topic),retiredTopics_.end());
    }
#else
    (void)client;
#endif
}

bool RemoteResourceManager::requestRead(const String& id,String& error) {
    Guard lock(mutex_);
    for (auto& s:weather_) if (s.id==id || String("weather.")+s.id==id) {
        const uint32_t now=millis();
        if (workerActive_) { error="天气正在更新，请稍候"; return false; }
        if (s.manualRequestPending || manualRemaining(now,s.known,s.updatedMs,s.manualRequestSeen,s.lastManualRequestMs)) {
            error="手动刷新间隔至少 5 分钟";
            return false;
        }
        s.requested=true;
        s.manualRequestSeen=true;
        s.manualRequestPending=true;
        s.lastManualRequestMs=now;
        error="";
        return true;
    }
    error="天气未启用或来源不可用"; return false;
}

bool RemoteResourceManager::getWeatherTestStatus(const String& id,JsonObject out) {
    Guard lock(mutex_);
    const uint32_t now=millis();
    for (auto& s:weather_) if (s.id==id || String("weather.")+s.id==id) {
        JsonObjectConst source;
        for (JsonObjectConst candidate:config_["weatherSources"].as<JsonArrayConst>()) {
            if (s.id==candidate["id"].as<String>()) { source=candidate; break; }
        }
        out["sourceId"]=s.id;
        out["label"]=source["label"] | "";
        out["status"]=s.manualRequestPending || workerActive_ ? "pending" :
            (s.error.length() ? "error" : (s.known ? "ready" : "idle"));
        out["pending"]=s.manualRequestPending || workerActive_;
        out["updatedMs"]=s.updatedMs;
        const uint32_t manualWait=manualRemaining(now,s.known,s.updatedMs,s.manualRequestSeen,s.lastManualRequestMs);
        out["reason"]=code(s.reason);
        out["tlsUsesPsram"]=FastBee::TlsMemory::usesPsram();
        JsonObject memory=out["memory"].to<JsonObject>();
        memory["lastAdmissionPhase"]=s.memory.phase;
        memory["sampledAtMs"]=s.memory.sampledAtMs;
        memory["tickFree"]=s.memory.tickFree; memory["tickLargest"]=s.memory.tickLargest;
        memory["workerFree"]=s.memory.workerFree; memory["workerLargest"]=s.memory.workerLargest;
        memory["requestFree"]=s.memory.requestFree; memory["requestLargest"]=s.memory.requestLargest;
        memory["releasedFree"]=s.memory.releasedFree; memory["releasedLargest"]=s.memory.releasedLargest;
        memory["requiredFree"]=s.memory.requiredFree; memory["requiredLargest"]=s.memory.requiredLargest;
        memory["workerStackHighWaterBytes"]=s.memory.workerStackHighWaterBytes;
        out["blocked"]=admissionBlocked(s.reason);
        out["manualRetryAfterMs"]=manualWait;
        out["retryAfterMs"]=manualWait; // Legacy clients use this to enable manual refresh.
        if (admissionBlocked(s.reason) || workerActive_) out["automaticRetryAfterMs"]=nullptr;
        else out["automaticRetryAfterMs"]=s.requested ? 0U : remaining(now,s.nextMs);
        out["ageMs"]=s.known ? now-s.updatedMs : 0U;
        out["staleAfterMs"]=(source["staleAfterSeconds"] | 3600U)*1000U;
        out["stale"]=s.known && now-s.updatedMs>(source["staleAfterSeconds"] | 3600U)*1000U;
        if (s.error.length()) out["error"]=s.error;
        RemoteResourceModel::copyWeatherPreview(s.value.as<JsonVariantConst>(),out["preview"].to<JsonObject>());
        return true;
    }
    return false;
}

void RemoteResourceManager::describeCurrentWeather(char* out, size_t capacity) {
    if (!out || !capacity) return;
    // Never show a partial place name, temperature or UTF-8 character.
    const auto reply = [out, capacity](const char* text) {
        const size_t bytes = strlen(text);
        if (bytes < capacity) memcpy(out, text, bytes + 1);
        else out[0] = '\0';
    };
    if (!mutex_) return reply("天气服务尚未就绪");
    Guard lock(mutex_, 0);
    if (!lock) return reply("天气服务正忙，请稍后再试");
    if (!weatherReady_) return reply("天气服务尚未就绪");
    const auto sources = config_.as<JsonObjectConst>()["weatherSources"].as<JsonArrayConst>();
    const auto source = sources[0].as<JsonObjectConst>();
    const char* key = source["apiKey"] | "";
    if (sources.size() != 1 || weather_.size() != 1 || !(source["enabled"] | false) ||
        !RemoteResourceModel::supportedWeather(source) || !*(source["location"] | "") ||
        (weatherMigration_.as<JsonObjectConst>()["required"] | false))
        return reply("请在「设备屏幕」的「天气配置」中设置城市并启用天气");
    if (source["provider"] == "seniverse" && !*key) return reply("请设置心知天气密钥或切换到免费天气");

    const auto& state = weather_.front();
    if (!state.id.length() || strcmp(state.id.c_str(), source["id"] | "") || !state.sourceRevision.length())
        return reply("天气配置已变化，请稍后再试");
    if (state.reason != Reason::None) return reply(WeatherSchedule::message(state.reason));
    if (state.error.length() || state.failures) return reply("天气更新失败，请稍后再试");
    if (!state.known) return reply("尚未获取天气，请稍后再试");
    const uint32_t validSeconds = source["staleAfterSeconds"] | 3600U;
    if (validSeconds < 300 || validSeconds > 604800 || millis() - state.updatedMs > validSeconds * 1000U)
        return reply("天气数据已过期，请等待更新");

    const auto value = state.value.as<JsonObjectConst>();
    const char* city = value["city"] | "";
    const char* description = value["description"] | "";
    const auto safeText = [key](const char* text) {
        if (!*text || strlen(text) > 80 || (*key && strstr(text, key))) return false;
        for (auto p = text; *p; ++p)
            if (static_cast<unsigned char>(*p) < 32 || *p == 127) return false;
        return true;
    };
    const double temperature = value["temperature"].as<double>();
    if (state.value.overflowed() || !safeText(city) || !safeText(description) ||
        value["unit"] != "°C" || !value["temperature"].is<double>() ||
        !std::isfinite(temperature) || temperature < -100 || temperature > 100)
        return reply("天气数据不完整，请等待更新");
    const int length = temperature == static_cast<int>(temperature)
        ? snprintf(out, capacity, "%s，%s，气温%d摄氏度", city, description, static_cast<int>(temperature))
        : snprintf(out, capacity, "%s，%s，气温%.1f摄氏度", city, description, temperature);
    if (length < 0 || static_cast<size_t>(length) >= capacity) out[0] = '\0';
}

void RemoteResourceManager::tick() {
    if (!mutex_) return;
    (void)FastBee::TlsMemory::ensureAllocator();
    const bool networkConnected=weatherNetworkConnected();
    auto* fw=FastBeeFramework::getInstance();
    auto* network=fw ? static_cast<FBNetworkManager*>(fw->getNetworkManager()) : nullptr;
    Guard lock(mutex_);
    if (!weatherReady_) return;
    if (automaticScreenWeather_) {
        const bool enabled = automaticWeatherEnabled();
        if (enabled != (config_["weatherSources"][0]["enabled"] | false)) {
            if (activeExternalCommits_) return;
            JsonDocument next;
            if (!next.set(config_.as<JsonVariantConst>())) return;
            next["weatherSources"][0]["enabled"] = enabled;
            if (next.overflowed()) return;
            applyConfig(next.as<JsonVariantConst>());
        }
        if (!enabled) return;
    }
    if (workerActive_ || weather_.empty()) return;
    const uint32_t now=millis();
    // Check prerequisites before allocating the worker/TLS buffers. Blocked sources
    // remain due and recover on the next tick, including NTP success without reboot.
    const uint32_t internalFree=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    const uint32_t largest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    const bool tlsPsram=FastBee::TlsMemory::usesPsram();
    const Reason blocked=admission(networkConnected,time(nullptr)>=1577836800,otaBusy(),
        internalFree,largest,network && network->getNetworkType()==NetworkType::NET_4G,true,tlsPsram);
    bool ready=false;
    for (auto& s:weather_) {
        // A worker can fragment/consume DRAM after the preflight. If its own
        // admission failed, keep the bounded retry deadline instead of creating
        // and destroying a fresh stack on every protocol tick.
        const bool recovering=admissionBlocked(s.reason) &&
            (s.reason!=Reason::Memory || due(now,s.nextMs));
        if (!s.requested && !due(now,s.nextMs) && !recovering) continue;
        s.memory=Diagnostics{};
        s.memory.phase=blocked==Reason::None ? "worker_queued" : "tick_blocked";
        s.memory.sampledAtMs=now;
        s.memory.tickFree=internalFree; s.memory.tickLargest=largest;
        s.memory.requiredFree=requiredFree(true,tlsPsram);
        s.memory.requiredLargest=requiredLargest(true,tlsPsram);
        if (blocked!=Reason::None) {
            s.reason=blocked; s.error=message(blocked);
            // A manual request has completed its admission check. Keep its queued
            // work for recovery but do not leave the UI polling forever.
            s.manualRequestPending=false;
            continue;
        }
        if (recovering) { s.reason=Reason::None; s.error=""; s.nextMs=now; }
        ready=true;
    }
    if (!ready) return;
    workerActive_=true;
    if (xTaskCreate(weatherTask,"weather_read",WORKER_STACK_BYTES,this,0,nullptr)!=pdPASS) {
        workerActive_=false;
        for (auto& s:weather_) if (s.requested || due(now,s.nextMs)) {
            s.reason=Reason::WorkerUnavailable; s.error=message(s.reason);
            s.memory.phase="worker_create_failed";
            s.nextMs=now+failureDelay(1,s.reason,30000U);
            s.requested=false; s.manualRequestPending=false;
        }
    }
}

void RemoteResourceManager::weatherTask(void* arg) {
    auto* self=static_cast<RemoteResourceManager*>(arg);
    self->collectWeather();
    { Guard lock(self->mutex_); self->workerActive_=false; }
    vTaskDelete(nullptr);
}

void RemoteResourceManager::collectWeather() {
    JsonDocument source; String id; bool manual=false; uint32_t generation=0;
    Diagnostics memory;
    {
        Guard lock(mutex_); const uint32_t now=millis();
        // A user-triggered test must not wait behind an unrelated periodic
        // source (each bounded HTTP attempt can take several seconds).
        for (unsigned pass=0;pass<2 && !id.length();++pass) {
            const bool manualOnly=pass==0;
            for (auto& s:weather_) {
                if (manualOnly!=s.requested) continue;
                for (JsonObjectConst w:config_["weatherSources"].as<JsonArrayConst>()) if (s.id==w["id"].as<String>()) {
                    bool current=s.requested || due(now,s.nextMs);
                    if (current) {
                        source.set(w); id=s.id; manual=s.requested; memory=s.memory;
                        generation=generation_; s.requested=false; break;
                    }
                }
                if (id.length()) break;
            }
        }
    }
    if (!id.length()) return;
    JsonDocument parsed; Reason reason=Reason::None;
    bool ok=fetchWeather(source.as<JsonObjectConst>(),parsed,reason,memory);
    // HTTP/TLS local objects have been destroyed; the worker stack still exists.
    memory.releasedFree=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    memory.releasedLargest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    // ESP-IDF reports the minimum unused task stack in bytes, not words.
    memory.workerStackHighWaterBytes=uxTaskGetStackHighWaterMark(nullptr);
    memory.sampledAtMs=millis();
    bool observed=false; uint32_t sampledAt=0;
    {
    Guard lock(mutex_);
    if (generation!=generation_) return;
    for (auto& s:weather_) if (s.id==id) {
        s.memory=memory;
        uint32_t now=millis();
        uint32_t interval=(source["intervalSeconds"] | 1800U)*1000U;
        if (ok && !s.value.set(parsed.as<JsonVariantConst>())) {
            s.known=false; ok=false; reason=Reason::Memory;
        }
        if (ok) {
            s.updatedMs=now; s.known=true; s.error=""; s.reason=Reason::None;
            observed=true; sampledAt=now;
            s.failures=0;
        } else {
            s.reason=reason; s.error=message(reason);
            s.failures=std::min<uint8_t>(s.failures+1,6);
            interval=failureDelay(s.failures,reason,interval);
        }
        s.nextMs=now+interval;
        if (manual) s.manualRequestPending=false;
        break;
    }
    }
#if defined(ARDUINO_ARCH_ESP32) && FASTBEE_RGB_SCAN_TELEMETRY == 1
    if (source["provider"]=="open-meteo") {
        if (observed) Serial.printf("[WEATHER] source=open-meteo ok=1 temp10=%d code=%d\n",
            static_cast<int>(std::lround(parsed["temperature"].as<double>()*10)),parsed["weatherCode"].as<int>());
        else Serial.printf("[WEATHER] source=open-meteo ok=0 reason=%u\n",static_cast<unsigned>(reason));
    }
#endif
#if FASTBEE_ENABLE_PERIPH_EXEC
    const String sourceRevision=
        RemoteResourceModel::sourceRevision(source.as<JsonObjectConst>()).c_str();
    if (observed && beginObservationCommit(
            true,id,sourceRevision,generation)) {
        for (auto field:{"temperature"}) {
            if (parsed[field].isNull()) continue;
            ObservationUpdate update;
            update.sourceRef=String("weather.")+id+"."+field;
            update.label=String(source["label"] | "")+" "+field;
            update.value=String(parsed[field].as<double>(),3);
            update.unit=!strcmp(field,"temperature") ? "°C":"%";
            update.sourceRevision=sourceRevision;
            update.maxAgeMs=(source["staleAfterSeconds"] | 7200U)*1000U;
            update.sampleTimestamp=sampledAt; update.recordable=true;
            PeriphExecManager::getInstance().upsertObservation(update);
        }
        endExternalCommit();
    }
#endif
}
} // namespace FastBee
#endif
