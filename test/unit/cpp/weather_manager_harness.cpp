#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <ctime>
#include <vector>
#include "protocols/RemoteResourceModel.h"
#define private public
#include "protocols/RemoteResourceManager.h"
#undef private
inline void convertFromJson(JsonVariantConst value, String& output) { output=value.as<std::string>(); }
using namespace FastBee;
using namespace FastBee::WeatherSchedule;
static bool tlsPsram=false;
namespace FastBee { namespace TlsMemory { inline bool ensureAllocator() { return true; } inline bool usesPsram() { return tlsPsram; } }}
static uint32_t clockMs=1000;
static time_t clockUtc=0;
#define millis() clockMs
#define time(pointer) clockUtc
enum class NetworkType { NET_WIFI, NET_4G };
struct FBNetworkManager {
    bool connected=true;
    NetworkType type=NetworkType::NET_WIFI;
    bool isNetworkConnected() const { return connected; }
    NetworkType getNetworkType() const { return type; }
};
struct FastBeeFramework {
    FBNetworkManager network;
    static FastBeeFramework* getInstance() { static FastBeeFramework f; return &f; }
    FBNetworkManager* getNetworkManager() { return &network; }
};
constexpr int MALLOC_CAP_INTERNAL=1, MALLOC_CAP_8BIT=2;
static size_t freeMemory=100000, largestBlock=60000;
static size_t heap_caps_get_free_size(int) { return freeMemory; }
static size_t heap_caps_get_largest_free_block(int) { return largestBlock; }
static bool ota=false, taskSuccess=true;
static bool otaBusy() { return ota; }
static unsigned tasks=0, fetches=0;
static void (*queued)(void*)=nullptr;
static void* queuedArg=nullptr;
static int xTaskCreate(void (*fn)(void*),const char*,size_t bytes,void* arg,int,void*) {
    assert(bytes==8192);
    if (!taskSuccess) return pdFAIL;
    ++tasks; queued=fn; queuedArg=arg; return pdPASS;
}
static void vTaskDelete(void*) {}
static unsigned uxTaskGetStackHighWaterMark(void* task) { assert(!task); return 2048; }
static Reason fetchReason=Reason::None;
static bool checkWorkerAdmission=false;
static RemoteResourceManager* mutateManager=nullptr;
static bool screenEnabled=false;
static bool automaticWeatherEnabled() { return screenEnabled; }
struct ConfigStorage {
    JsonDocument protocol;
    unsigned writes=0;
    static ConfigStorage& getInstance() { static ConfigStorage storage; return storage; }
    bool loadJSONConfig(const char*, JsonDocument& out) { return out.set(protocol.as<JsonVariantConst>()); }
    bool saveJSONConfig(const char* path, const JsonDocument& doc) {
        if (strcmp(path, "/config/protocol.json")) return true;
        ++writes;
        return protocol.set(doc.as<JsonVariantConst>());
    }
};
static struct { bool exists(const char*) { return false; } } LittleFS;
#include "weather_http_mock.h"
static bool useProductionFetch=false;
static bool fetchWeather(JsonObjectConst source,JsonDocument& output,Reason& reason,Diagnostics& memory) {
    if (useProductionFetch) {
        ++fetches;
        return WeatherHttp::fetchWeather(source,output,reason,memory);
    }
    memory.phase="request_completed"; memory.workerFree=90000; memory.workerLargest=52000;
    memory.requestFree=85000; memory.requestLargest=48000;
    ++fetches; assert(RemoteResourceModel::supportedWeather(source)); reason=fetchReason;
    if (checkWorkerAdmission) {
        memory.workerFree=freeMemory; memory.workerLargest=largestBlock;
        memory.requiredFree=requiredFree(false,tlsPsram);
        memory.requiredLargest=requiredLargest(false,tlsPsram);
        reason=admission(true,true,false,freeMemory,largestBlock,false,false,tlsPsram);
        if (reason!=Reason::None) memory.phase="worker_blocked";
    }
    if (mutateManager) { ++mutateManager->generation_; mutateManager=nullptr; }
    if (reason!=Reason::None) return false;
    output["temperature"]=22; output["unit"]="°C"; output["city"]="上海"; output["condition"]="sunny";
    output["description"]="晴";
    return true;
}
static bool weatherBusy = false;
static BaseType_t takeWeatherLock(SemaphoreHandle_t mutex, TickType_t wait) {
    if (weatherBusy) { assert(wait == 0); return pdFAIL; }
    return xSemaphoreTakeRecursive(mutex, wait);
}
#define xSemaphoreTakeRecursive takeWeatherLock
#include "manager.inc"
#undef xSemaphoreTakeRecursive
static std::string describe(RemoteResourceManager& manager) {
    const auto beforeTasks = tasks, beforeFetches = fetches;
    char text[256]{};
    manager.describeCurrentWeather(text, sizeof(text));
    assert(text[0] && !strstr(text, "not-for-output"));
    assert(tasks == beforeTasks && fetches == beforeFetches);
    return text;
}
static void runWorker() {
    assert(queued); auto fn=queued; auto arg=queuedArg; queued=nullptr; fn(arg);
}
static JsonDocument status(RemoteResourceManager& m) {
    JsonDocument out; assert(m.getWeatherTestStatus("local",out.to<JsonObject>())); return out;
}

static void saveCity(RemoteResourceManager& manager,const char* location) {
    JsonDocument screen, request;
    manager.getScreenWeather(screen.to<JsonObject>());
    request["expectedRevision"]=screen["revision"];
    request["provider"]="open-meteo";
    request["enabled"]=true;
    request["location"]=location;
    request["intervalSeconds"]=1800;
    String error;
    assert(manager.saveScreenWeather(request.as<JsonVariantConst>(),error));
    manager.getScreenWeather(screen.to<JsonObject>());
    assert(screen["location"]==location && screen["id"]=="local");
    assert(screen["revision"].as<uint32_t>()==request["expectedRevision"].as<uint32_t>()+1);
    assert(ConfigStorage::getInstance().protocol["weatherSources"][0]["location"]==location);
}

static void checkCityChanges() {
    auto& storage=ConfigStorage::getInstance();
    storage.protocol.to<JsonObject>();
    screenEnabled=true;
    useProductionFetch=true;
    RemoteResourceManager manager;
    assert(manager.initialize());
    JsonDocument card;
    auto readCard=[&]() { assert(manager.getValue("weather.local",card.to<JsonObject>())); };
    auto checkEmpty=[&]() {
        const auto state=status(manager);
        assert(state["preview"]["city"].isNull() && state["preview"]["temperature"].isNull());
        assert(state["updatedMs"]==0U);
        readCard();
        assert(card["quality"]=="unknown" && card["weather"].isNull());
        assert(describe(manager).find("摄氏度")==std::string::npos);
    };
    // These are synthetic fixtures. Only the production URL builder, parser,
    // scheduler and cache are under test, not upstream availability.
    WeatherHttp::response=R"({"current_units":{"temperature_2m":"°C"},"current":{"time":1699999800,"temperature_2m":7,"weather_code":0,"is_day":1}})";
    manager.tick(); runWorker(); readCard();
    assert(card["weather"]["city"]=="北京" && card["weather"]["temperature"]==7);
    assert(WeatherHttp::getCalls==1);
    WeatherHttp::geocoding=R"({"results":[{"name":"曲靖市","latitude":25.48938,"longitude":103.79847,"country_code":"CN","admin1":"云南省"}]})";
    WeatherHttp::response=R"({"current_units":{"temperature_2m":"°C"},"current":{"time":1699999800,"temperature_2m":13.5,"weather_code":2,"is_day":1,"relative_humidity_2m":63}})";
    struct Query { const char* city; const char* escaped; };
    const Query queries[]={{"qujing","qujing"},{"曲靖","%E6%9B%B2%E9%9D%96"},{"曲靖市","%E6%9B%B2%E9%9D%96%E5%B8%82"}};
    for (const auto& query:queries) {
        const auto before=WeatherHttp::getCalls;
        saveCity(manager,query.city);
        // The synchronous POST may see idle before the next scheduler tick.
        assert(status(manager)["status"]=="idle" && WeatherHttp::getCalls==before);
        checkEmpty();
        manager.tick();
        assert(status(manager)["pending"]==true);
        checkEmpty();
        runWorker();
        assert(WeatherHttp::getCalls==before+2 && WeatherHttp::ends==WeatherHttp::getCalls);
        assert(WeatherHttp::searchUrl==String("https://geocoding-api.open-meteo.com/v1/search?name=")+
            query.escaped+"&count=1&language=zh&format=json");
        assert(WeatherHttp::sentUrl.startsWith("https://api.open-meteo.com/v1/forecast?latitude=25.48938&longitude=103.79847&"));
        assert(WeatherHttp::sentUrl.indexOf("current=temperature_2m,weather_code,is_day,relative_humidity_2m")>0);
        const auto state=status(manager);
        assert(state["status"]=="ready" && state["preview"]["city"]=="曲靖市");
        assert(state["preview"]["temperature"]==13.5 && state["preview"]["description"]=="多云");
        readCard();
        assert(card["quality"]=="good" && card["weather"]["city"]=="曲靖市");
        assert(card["weather"]["temperature"]==13.5 && card["weather"]["condition"]=="cloudy");
        assert(describe(manager)=="曲靖市，多云，气温13.5摄氏度");
        // No-op saves retain the current result and the manual cooldown.
        saveCity(manager,query.city);
        manager.tick();
        assert(!queued && status(manager)["status"]=="ready" && status(manager)["manualRetryAfterMs"]==300000U);
    }
    // Save a new city while the old city's second request is in flight.
    // Even a successful old response must not repopulate the shared source.
    static RemoteResourceManager* changing=nullptr;
    changing=&manager;
    WeatherHttp::beforeConditionsReturn=[]() { saveCity(*changing,"beijing"); };
    clockMs+=1800000;
    manager.tick(); runWorker();
    changing=nullptr;
    checkEmpty();
    assert(status(manager)["status"]=="idle");
    WeatherHttp::response=R"({"current_units":{"temperature_2m":"°C"},"current":{"time":1699999800,"temperature_2m":9,"weather_code":0}})";
    manager.tick(); runWorker(); readCard();
    assert(card["weather"]["city"]=="北京" && card["weather"]["temperature"]==9);

    // A failed geocode spends one request, a failed conditions fetch spends
    // two. Neither can surface the previous Beijing reading as Qujing.
    saveCity(manager,"qujing");
    const auto before=WeatherHttp::getCalls;
    WeatherHttp::geocoding="{}";
    manager.tick(); runWorker();
    assert(WeatherHttp::getCalls==before+1 && status(manager)["reason"]=="location_invalid");
    checkEmpty();
    WeatherHttp::geocoding=R"({"results":[{"name":"曲靖市","latitude":25.48938,"longitude":103.79847}]})";
    WeatherHttp::response=R"({"current":{"weather_code":2}})";
    String error;
    assert(manager.requestRead("local",error));
    manager.tick(); runWorker();
    assert(WeatherHttp::getCalls==before+3 && status(manager)["reason"]=="response_invalid");
    checkEmpty();
    assert(WeatherHttp::ends==WeatherHttp::getCalls);
}
int main() {
    RemoteResourceManager m;
    assert(describe(m)=="天气服务尚未就绪");
    m.mutex_=xSemaphoreCreateRecursiveMutex();
    assert(describe(m)=="天气服务尚未就绪");
    JsonDocument config;
    config["remoteChannels"].to<JsonArray>();
    auto w=config["weatherSources"].to<JsonArray>().add<JsonObject>();
    RemoteResourceModel::fixedWeather(w,JsonObjectConst());
    m.applyConfig(config.as<JsonVariantConst>());
    assert(describe(m).find("设置城市")!=std::string::npos);
    JsonDocument choices;
    m.appendChoices(choices["sources"].to<JsonArray>(),choices["controls"].to<JsonArray>());
    assert(choices["sources"].size()==1 && choices["controls"].size()==0);
    assert(choices["sources"][0]["type"]=="weather" && choices["sources"][0]["sourceRef"]=="weather.local");
    assert(choices["sources"][0]["available"]==false && choices["sources"][0]["unavailable"]==true);
    JsonDocument unavailable;
    assert(!m.getValue("weather.local",unavailable.to<JsonObject>()));
    assert(!m.getValue("weather.local.temperature",unavailable.to<JsonObject>()));
    RemoteResourceModel::setWeatherProvider(w,false);
    w["enabled"]=true; w["apiKey"]="not-for-output";
    m.applyConfig(config.as<JsonVariantConst>());
    m.appendChoices(choices["sources"].to<JsonArray>(),choices["controls"].to<JsonArray>());
    assert(choices["sources"].size()==2 && choices["sources"][1]["sourceRef"]=="weather.local.temperature");
    assert(describe(m).find("尚未获取")!=std::string::npos);
    weatherBusy=true;
    assert(describe(m).find("正忙")!=std::string::npos);
    weatherBusy=false;
    JsonDocument value;
    assert(m.getValue("weather.local",value.to<JsonObject>()));
    assert(value["quality"]=="unknown" && value["unit"].isNull());
    assert(value["weather"]["temperature"].isNull());
    // Waiting for NTP never starts a worker nor spends the 30-minute interval.
    m.tick(); assert(tasks==0 && fetches==0);
    auto out=status(m); assert(out["reason"]=="time_unsynced");
    assert(out["memory"]["lastAdmissionPhase"]=="tick_blocked");
    assert(out["memory"]["tickFree"]==100000U && out["memory"]["requiredFree"]==73192U);
    assert(out["automaticRetryAfterMs"].isNull());
    clockMs=1234; m.tick(); assert(tasks==0);
    clockUtc=1700000000; m.tick(); assert(tasks==1);
    String inFlightError; assert(!m.requestRead("local",inFlightError));
    assert(status(m)["pending"]==true);
    runWorker();
    out=status(m); assert(out["status"]=="ready" && out["automaticRetryAfterMs"]==1800000U);
    assert(m.getValue("weather.local",value.to<JsonObject>()) && value["unit"]=="°C");
    assert(value["weather"]["temperature"]==22);
    {
        auto& state=m.weather_.front();
        const auto sampled=state.updatedMs;
        assert(describe(m)=="上海，晴，气温22摄氏度");
        assert(!state.requested && !state.manualRequestSeen && !state.manualRequestPending);
        char tiny[5]={'x'};
        m.describeCurrentWeather(nullptr, 5);
        m.describeCurrentWeather(tiny, 0); assert(tiny[0]=='x');
        m.describeCurrentWeather(tiny, sizeof(tiny)); assert(!tiny[0]);
        state.updatedMs=clockMs-3600001U;
        assert(describe(m).find("过期")!=std::string::npos);
        state.updatedMs=0xfffffff0U;
        assert(describe(m).find("上海")!=std::string::npos);
        state.updatedMs=sampled;
        state.value.remove("temperature");
        assert(describe(m).find("不完整")!=std::string::npos);
        state.value["temperature"]=0;
        assert(describe(m).find("气温0摄氏度")!=std::string::npos);
        state.value["temperature"]=-1.5;
        assert(describe(m).find("气温-1.5摄氏度")!=std::string::npos);
        state.value["temperature"]=22;
        state.value["description"]="not-for-output";
        assert(describe(m).find("不完整")!=std::string::npos);
        state.value["description"]="晴";
        m.weatherMigration_["required"]=true;
        assert(describe(m).find("上海")==std::string::npos);
        m.weatherMigration_.clear();
        m.config_["weatherSources"].as<JsonArray>().add<JsonObject>();
        assert(describe(m).find("上海")==std::string::npos);
        m.config_["weatherSources"].remove(1);
    }
    assert(m.getValue("weather.local.temperature",value.to<JsonObject>()) && value["unit"]=="°C");
    assert(value["value"]==22);
    assert(out["manualRetryAfterMs"]==300000U && out["preview"]["temperature"]==22);
    assert(out["memory"]["lastAdmissionPhase"]=="request_completed");
    assert(out["memory"]["workerLargest"]==52000U && out["memory"]["requestLargest"]==48000U);
    assert(out["memory"]["releasedLargest"]==60000U);
    assert(out["memory"]["workerStackHighWaterBytes"]==2048U);
    clockMs+=1000; out=status(m); assert(out["automaticRetryAfterMs"]==1799000U);
    assert(out["manualRetryAfterMs"]==299000U);
    String error; assert(!m.requestRead("local",error));
    // Repeated unchanged saves preserve cached data and manual cooldown.
    m.applyConfig(config.as<JsonVariantConst>()); assert(m.weather_[0].known);
    assert(!m.requestRead("local",error));
    // Offline/OTA/low and fragmented memory block before worker allocation.
    clockMs+=1800000; auto* network=FastBeeFramework::getInstance()->getNetworkManager();
    network->connected=false; m.tick(); assert(tasks==1);
    out=status(m); assert(out["reason"]=="network_offline");
    network->connected=true; ota=true; m.tick(); assert(tasks==1);
    ota=false; freeMemory=73000; m.tick(); assert(tasks==1);
    freeMemory=100000; largestBlock=32000; m.tick(); assert(tasks==1);
    assert(status(m)["reason"]=="memory_unavailable");
    largestBlock=60000; m.tick(); assert(tasks==2); runWorker();
    // Transport error retains the valid cache; automatic 30s != manual cooldown.
    clockMs+=300000; assert(m.requestRead("local",error));
    fetchReason=Reason::Transport; m.tick(); runWorker();
    assert(describe(m)==message(Reason::Transport));
    assert(m.getValue("weather.local",value.to<JsonObject>()) && value["quality"]=="unknown");
    assert(value["weather"].isNull());
    out=status(m); assert(out["automaticRetryAfterMs"]==30000U);
    assert(out["manualRetryAfterMs"]==300000U && out["preview"]["temperature"]==22);
    clockMs+=1234; out=status(m); assert(out["automaticRetryAfterMs"]==28766U);
    assert(out["manualRetryAfterMs"]==298766U);
    assert(!m.requestRead("local",error));
    // A preflight race NTP failure recovers immediately, not after normal interval.
    clockMs+=28766; fetchReason=Reason::Time; m.tick(); runWorker();
    assert(status(m)["blocked"]==true);
    fetchReason=Reason::None; m.tick(); runWorker(); assert(status(m)["status"]=="ready");
    // Provider errors use the configured interval; they are not transport retries.
    clockMs+=1800000; fetchReason=Reason::Authentication; m.tick(); runWorker();
    out=status(m); assert(out["reason"]=="authentication");
    assert(describe(m)==message(Reason::Authentication));
    assert(out["automaticRetryAfterMs"]==1800000U);
    // Stale in-flight results are rejected by the production generation fence.
    const uint32_t prior=m.weather_[0].updatedMs;
    clockMs+=1800000; fetchReason=Reason::None; mutateManager=&m;
    m.tick(); runWorker(); assert(m.weather_[0].updatedMs==prior);
    taskSuccess=false; m.tick(); assert(status(m)["reason"]=="worker_unavailable");
    auto count=tasks; m.tick(); assert(tasks==count);
    clockMs+=30000; taskSuccess=true; m.tick(); runWorker();
    // Stack allocation can reduce the largest block below TLS admission. That
    // race must not recreate a worker on every tick with unchanged memory.
    clockMs+=1800000; fetchReason=Reason::Memory; m.tick(); runWorker();
    count=tasks; m.tick(); m.tick(); assert(tasks==count);
    clockMs+=30000; fetchReason=Reason::None; m.tick(); runWorker();
    // Timer wrap and uptime zero are valid samples, not missing timestamps.
    assert(manualRemaining(0,true,0,false,0)==300000U);
    assert(manualRemaining(15,true,0xfffffff0U,false,0)==300000U-31U);
    assert(remaining(0xfffffff0U,20U)==36U && due(20U,20U));
    for (Reason r : {Reason::Time,Reason::Memory,Reason::Offline,Reason::Transport}) {
        assert(failureDelay(1,r,1800000)==30000U);
        assert(failureDelay(6,r,1800000)==300000U);
    }
    // Provider codes are classified even when returned in a non-200 JSON body.
    JsonDocument body; body["status_code"]="AP010010";
    assert(RemoteResourceModel::providerFailure(body.as<JsonVariantConst>())==Reason::Location);
    body["status_code"]="AP010014";
    assert(RemoteResourceModel::providerFailure(body.as<JsonVariantConst>())==Reason::RateLimit);
    body["status_code"]="AP010003";
    assert(RemoteResourceModel::providerFailure(body.as<JsonVariantConst>())==Reason::Authentication);
    std::string json; serializeJson(status(m),json);
    assert(json.find("not-for-output")==std::string::npos && json.find("apiKey")==std::string::npos);
    // Production tick must admit the captured pre-stack heap, then retain the
    // worker's admission thresholds and stack headroom in its public status.
    RemoteResourceManager psramManager;
    psramManager.mutex_=xSemaphoreCreateRecursiveMutex();
    psramManager.applyConfig(config.as<JsonVariantConst>());
    tlsPsram=true; checkWorkerAdmission=true;
    freeMemory=39364; largestBlock=16383; count=tasks;
    psramManager.tick(); assert(tasks==count);
    out=status(psramManager);
    assert(out["memory"]["requiredFree"]==32192U && out["memory"]["requiredLargest"]==16384U);
    largestBlock=17396; freeMemory=32191;
    psramManager.tick(); assert(tasks==count);
    freeMemory=39364; psramManager.tick(); assert(tasks==count+1);
    freeMemory=30152; largestBlock=9204; runWorker();
    out=status(psramManager); assert(out["status"]=="ready" && out["tlsUsesPsram"]==true);
    assert(out["memory"]["tickLargest"]==17396U && out["memory"]["workerLargest"]==9204U);
    assert(out["memory"]["requiredLargest"]==8192U && out["memory"]["workerStackHighWaterBytes"]==2048U);
    clockMs+=1800000; freeMemory=32192; largestBlock=16384;
    psramManager.tick(); assert(tasks==count+2);
    freeMemory=24000; largestBlock=8191; runWorker();
    assert(status(psramManager)["reason"]=="memory_unavailable");
    assert(status(psramManager)["memory"]["lastAdmissionPhase"]=="worker_blocked");
    clockMs+=30000; freeMemory=39364; largestBlock=17396;
    psramManager.tick(); freeMemory=23999; largestBlock=9204; runWorker();
    assert(status(psramManager)["reason"]=="memory_unavailable");
    clockMs+=60000; tlsPsram=false; freeMemory=39364; largestBlock=17396; count=tasks;
    psramManager.tick(); assert(tasks==count);
    out=status(psramManager);
    assert(out["memory"]["requiredFree"]==73192U && out["memory"]["requiredLargest"]==32768U);
    // Empty installations follow the runtime switch. Toggling it is not a
    // user weather save and must not cause writes or discard a stored choice.
    freeMemory=100000; largestBlock=60000;
    auto& storage=ConfigStorage::getInstance();
    storage.protocol.to<JsonObject>();
    RemoteResourceManager defaults;
    assert(defaults.initialize() && defaults.automaticScreenWeather_);
    count=tasks;
    defaults.tick(); assert(tasks==count && defaults.weather_.empty());
    assert(storage.writes==1 && storage.protocol["weatherSources"].size()==0);
    screenEnabled=true; defaults.tick();
    assert(tasks==count+1 && defaults.weather_.size()==1);
    runWorker();
    JsonDocument screen;
    defaults.getScreenWeather(screen.to<JsonObject>());
    assert(screen["provider"]=="open-meteo" && screen["location"]=="beijing");
    assert(screen["enabled"]==true && screen["hasApiKey"]==false);
    assert(describe(defaults)=="上海，晴，气温22摄氏度");
    screenEnabled=false; defaults.tick();
    assert(defaults.weather_.empty() && storage.writes==1);
    screenEnabled=true; defaults.tick(); assert(tasks==count+2);
    screenEnabled=false; defaults.tick(); runWorker();
    assert(defaults.weather_.empty() && storage.writes==1);
    auto legacy=storage.protocol["weatherSources"].as<JsonArray>().add<JsonObject>();
    legacy["id"]="old"; legacy["provider"]="seniverse"; legacy["enabled"]=false; legacy["apiKey"]="";
    screenEnabled=true;
    assert(defaults.initialize() && !defaults.automaticScreenWeather_);
    defaults.tick(); defaults.getScreenWeather(screen.to<JsonObject>());
    assert(tasks==count+2 && screen["enabled"]==false && screen["id"]=="old" && screen["provider"]=="open-meteo");
    legacy["apiKey"]="not-for-output";
    assert(defaults.initialize()); defaults.getScreenWeather(screen.to<JsonObject>());
    assert(screen["provider"]=="seniverse" && screen["hasApiKey"]==true && screen["enabled"]==false);
    std::string publicData; serializeJson(screen,publicData);
    assert(publicData.find("not-for-output")==std::string::npos);
    checkCityChanges();
}
