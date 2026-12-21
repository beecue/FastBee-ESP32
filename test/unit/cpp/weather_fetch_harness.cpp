#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <ctime>
#include "protocols/RemoteResourceModel.h"
using namespace FastBee::WeatherSchedule;
static bool tlsPsram=false;
namespace FastBee { namespace TlsMemory { inline bool ensureAllocator() { return true; } inline bool usesPsram() { return tlsPsram; } }}
static uint32_t clockMs=1000;
static time_t clockUtc=1700000000;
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
static bool ota=false;
static bool otaBusy() { return ota; }
#include "weather_http_mock.h"
using namespace WeatherHttp;
int main() {
    JsonDocument source, normalized;
    source["provider"]="seniverse"; source["apiKey"]="a&b"; source["location"]="shanghai";
    source["url"]="https://untrusted.test";
    Reason reason=Reason::None; Diagnostics memory;
    auto fetch=[&]() { normalized.clear(); return fetchWeather(source.as<JsonObjectConst>(),normalized,reason,memory); };
    assert(fetch()); assert(memory.phase==std::string("request_completed") && memory.requestFree==100000U); assert(normalized["temperature"]==23 && normalized["humidity"].isNull());
    assert(sentUrl.startsWith("https://api.seniverse.com/v3/weather/now.json?key=a%26b"));
    assert(sentUrl.indexOf("language=zh-Hans&unit=c")>=0);
    clockUtc=0; assert(!fetch() && reason==Reason::Time && getCalls==1);
    assert(memory.phase==std::string("worker_blocked") && memory.workerLargest==60000U);
    assert(memory.requiredFree==65000U && memory.requiredLargest==32768U);
    clockUtc=1700000000; freeMemory=64999; assert(!fetch() && reason==Reason::Memory && getCalls==1);
    freeMemory=100000; largestBlock=32767; assert(!fetch() && reason==Reason::Memory && getCalls==1);
    largestBlock=60000; ota=true; assert(!fetch() && reason==Reason::Ota && getCalls==1); ota=false;
    auto* net=FastBeeFramework::getInstance()->getNetworkManager();
    net->connected=false; assert(!fetch() && reason==Reason::Offline && getCalls==1);
    net->connected=true; net->type=NetworkType::NET_4G;
    assert(!fetch() && reason==Reason::UnsupportedTransport && getCalls==1); net->type=NetworkType::NET_WIFI;
    // Replay the device's post-stack memory through the actual HTTP fetch path.
    tlsPsram=true; freeMemory=30152; largestBlock=9204;
    assert(fetch() && getCalls==2);
    assert(memory.requiredFree==24000U && memory.requiredLargest==8192U);
    assert(memory.workerFree==30152U && memory.workerLargest==9204U);
    freeMemory=24000; largestBlock=8192; assert(fetch() && getCalls==3);
    largestBlock=8191; assert(!fetch() && reason==Reason::Memory && getCalls==3);
    largestBlock=9204; freeMemory=23999; assert(!fetch() && reason==Reason::Memory && getCalls==3);
    tlsPsram=false; freeMemory=30152; assert(!fetch() && reason==Reason::Memory && getCalls==3);
    freeMemory=65000; largestBlock=32768; assert(fetch() && getCalls==4);
    freeMemory=100000; largestBlock=60000;
    httpStatus=-1; assert(!fetch() && reason==Reason::Transport);
    httpStatus=302; assert(!fetch() && reason==Reason::Provider);
    httpStatus=403; response=R"({"status_code":"AP010014","status":"private echoed key"})";
    assert(!fetch() && reason==Reason::RateLimit);
    response=R"({"status_code":"AP010003"})"; assert(!fetch() && reason==Reason::Authentication);
    httpStatus=404; response=R"({"status_code":"AP010010"})"; assert(!fetch() && reason==Reason::Location);
    httpStatus=429; response="not-json"; assert(!fetch() && reason==Reason::RateLimit);
    httpStatus=200; announced=8193; assert(!fetch() && reason==Reason::Response); announced=-1;
    response=std::string(8193,'a'); assert(!fetch() && reason==Reason::Response);
    response="{}"; incomplete=true; assert(!fetch() && reason==Reason::Response); incomplete=false;
    slow=true; assert(!fetch() && reason==Reason::Response); slow=false;
    response="malformed"; assert(!fetch() && reason==Reason::Response);
    source["provider"]="open-meteo";
    // The stored Seniverse key must remain local when switching providers.
    const std::string conditions=R"({"current_units":{"temperature_2m":"°C"},"current":{"time":1699999800,"temperature_2m":-1.5,"weather_code":61,"is_day":1,"relative_humidity_2m":70}})";
    response=conditions;
    for (const auto* city:{"beijing","北京","北京市"}) {
        source["location"]=city;
        const auto before=getCalls;
        assert(fetch() && getCalls==before+1);
        assert(sentUrl.startsWith("https://api.open-meteo.com/v1/forecast?latitude=39.9075&longitude=116.3972&"));
        assert(sentUrl.indexOf("timeformat=unixtime")>0 && sentUrl.indexOf("weather_code")>0);
        assert(normalized["city"]=="北京" && normalized["condition"]=="rain" && normalized["description"]=="小雨");
        assert(normalized["temperature"]==-1.5 && normalized["humidity"]==70 && normalized["weatherCode"]==61);
    }
    source["location"]="上海";
    geocoding=R"({"results":[{"name":"上海","latitude":31.22222,"longitude":121.45806}]})";
    auto before=getCalls;
    assert(fetch() && getCalls==before+2 && normalized["city"]=="上海");
    assert(searchUrl.indexOf("name=%E4%B8%8A%E6%B5%B7&count=1&language=zh")>0);
    assert(sentUrl.indexOf("latitude=31.22222&longitude=121.45806")>0);
    source["location"]="shanghai";
    assert(fetch() && searchUrl.indexOf("name=shanghai&")>0);
    before=getCalls;
    dropAfterSearch=true;
    assert(!fetch() && reason==Reason::Memory && getCalls==before+1);
    dropAfterSearch=false; largestBlock=60000;
    geocoding=R"({"results":[{"name":"上海","latitude":91,"longitude":121}]})";
    assert(!fetch() && reason==Reason::Location);
    geocoding="{}"; assert(!fetch() && reason==Reason::Location);
    source["location"]="北京";
    JsonDocument sample; assert(!deserializeJson(sample,conditions));
    const auto change=[&](const char* field, auto value) {
        assert(!deserializeJson(sample,conditions));
        sample["current"][field]=value;
        response.clear(); serializeJson(sample,response);
        return fetch();
    };
    assert(!change("time",1700000301) && reason==Reason::Response);
    assert(!change("time",1699996399) && reason==Reason::Response);
    assert(!change("time",nullptr));
    assert(!change("temperature_2m",nullptr) && !change("temperature_2m",123));
    assert(!change("weather_code",100) && !change("weather_code",nullptr));
    assert(change("weather_code",0) && normalized["condition"]=="sunny");
    assert(change("weather_code",95) && normalized["condition"]=="thunder");
    assert(change("weather_code",73) && normalized["condition"]=="snow");
    assert(change("temperature_2m",0) && normalized["temperature"]==0);
    sample["current_units"]["temperature_2m"]="°F";
    response.clear(); serializeJson(sample,response);
    assert(!fetch() && reason==Reason::Response);
    httpStatus=429; assert(!fetch() && reason==Reason::RateLimit);
    httpStatus=302; assert(!fetch() && reason==Reason::Provider);
    source["provider"]="other"; before=getCalls;
    assert(!fetch() && reason==Reason::Provider && getCalls==before);
    assert(ends==getCalls);
}
