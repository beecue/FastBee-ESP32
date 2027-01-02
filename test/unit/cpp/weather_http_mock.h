#pragma once

// The production fetch logic runs unchanged against a controlled HTTP stream.
// Both the transport checks and the scheduler's city-switch cases use it.
namespace WeatherHttp {
constexpr int HTTPC_DISABLE_FOLLOW_REDIRECTS=0;
class Stream {
public:
    virtual ~Stream()=default;
    virtual size_t write(uint8_t)=0;
    virtual size_t write(const uint8_t*,size_t)=0;
    virtual int available()=0;
    virtual int read()=0;
    virtual int peek()=0;
    virtual void flush()=0;
};
static const uint8_t certificateRange[]={1,2};
#define x509_crt_bundle_start certificateRange
#define x509_crt_bundle_end (certificateRange+1)
static bool caConfigured=false;
struct NetworkClient {};
struct WiFiClientSecure : NetworkClient {
    void setCACertBundle(const uint8_t* begin,size_t length) { assert(begin==certificateRange && length==1); caConfigured=true; }
    void setHandshakeTimeout(unsigned seconds) { assert(seconds==10); }
};
static std::string response=R"({"results":[{"location":{"name":"上海"},"now":{"text":"晴","code":"0","temperature":"23"}}]})";
static int httpStatus=200, announced=-1;
static bool incomplete=false, slow=false;
static unsigned getCalls=0, ends=0;
static String sentUrl;
static std::string geocoding;
static String searchUrl;
static bool dropAfterSearch=false;
static void (*beforeConditionsReturn)()=nullptr;
struct HTTPClient {
    bool begin(NetworkClient&,const String& url) {
        sentUrl=url;
        if (!sentUrl.startsWith("https://api.seniverse.com/")) {
            assert(sentUrl.indexOf("a%26b")<0 && sentUrl.indexOf("a&b")<0 && sentUrl.indexOf("key=")<0);
        }
        return true;
    }
    void setConnectTimeout(unsigned ms) { assert(ms==5000); }
    void setTimeout(unsigned ms) { assert(ms==8000); }
    void setFollowRedirects(int mode) { assert(mode==HTTPC_DISABLE_FOLLOW_REDIRECTS); }
    void setReuse(bool reuse) { assert(!reuse); }
    void addHeader(const char*,const char*) {}
    int GET() { assert(caConfigured); ++getCalls; return httpStatus; }
    int getSize() { return announced; }
    int writeToStream(Stream* stream) {
        if (slow) clockMs+=16000;
        const bool search=sentUrl.startsWith("https://geocoding-api.open-meteo.com/v1/search?");
        if (search) {
            searchUrl=sentUrl;
            if (dropAfterSearch) largestBlock=1024;
        }
        if (!search && beforeConditionsReturn) {
            auto callback=beforeConditionsReturn;
            beforeConditionsReturn=nullptr;
            callback();
        }
        const auto& body=search ? geocoding : response;
        size_t count=stream->write(reinterpret_cast<const uint8_t*>(body.data()),body.size());
        return incomplete ? -1 : static_cast<int>(count);
    }
    void end() { ++ends; }
};
#include "fetch.inc"
#undef x509_crt_bundle_start
#undef x509_crt_bundle_end
} // namespace WeatherHttp
