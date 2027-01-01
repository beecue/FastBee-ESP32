// Run the actual monitor handler against a capture-free HTTP transport.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>

static bool ready, enabled=true, memory=true, alloc=true, auth=true, developer=true;
static uint32_t grant, now=1;
uint32_t millis() {return now;}
namespace FastBee {
namespace Camera::JcStill {
constexpr size_t sharedBytes=320*180*2;
uint32_t shareId() {return grant;}
bool copyShared(uint8_t* dst,size_t len) {std::memset(dst,0x42,len); return ready;}
}
struct RuntimeFeatureManager {
    static RuntimeFeatureManager instance(){return {};}
    bool shouldEnable(const char* key){return enabled && !std::strcmp(key,"screenPanel");}
};
namespace MemoryBudget {
int dram8Free(){return 1;}
int dram8Largest(){return 1;}
bool hasWebStreamingHeadroom(int,int){return memory;}
}
}
enum {MALLOC_CAP_SPIRAM=1,MALLOC_CAP_8BIT=2,WL_CONNECTED=1};
void* heap_caps_malloc(size_t n,int){return alloc ? new uint8_t[n] : nullptr;}
void heap_caps_free(uint8_t* p){
    for(size_t i=0;i<FastBee::Camera::JcStill::sharedBytes;i++) assert(!p[i]);
    delete[] p;
}
struct String:std::string {
    using std::string::string;
    explicit String(uint32_t n):std::string(std::to_string(n)){}
    bool isEmpty() const{return empty();}
};
struct IPAddress {
    uint32_t v;
    operator uint32_t()const{return v;}
    String toString()const{return "10.0.0.2";}
};
struct Link {
    IPAddress remote{0x0a000003};
    IPAddress localIP(){return {0x0a000002};}
    IPAddress remoteIP(){return remote;}
    IPAddress subnetMask(){return {0xffffff00};}
    int status(){return WL_CONNECTED;}
} WiFi;
using Fill=std::function<size_t(uint8_t*,size_t,size_t)>;
struct Response {
    int code;
    Fill fill;
    std::map<String,String> headers;
    void addHeader(String k,String v){headers[k]=v;}
};
struct AsyncWebServerRequest {
    std::map<String,String> headers{{"Host","10.0.0.2"},{"Origin","http://10.0.0.2"},{"X-FastBee-View","start"}};
    std::unique_ptr<Response> sent;
    int code=0,body=0,query=0;
    Link* client(){return &WiFi;}
    String header(String k){return headers[k];}
    bool hasHeader(String k){return headers.count(k);}
    int contentLength(){return body;}
    int params(){return query;}
    Response* beginResponse(int code){return new Response{code,{},{}};}
    Response* beginResponse(const char*,size_t n,Fill fill){
        assert(n==FastBee::Camera::JcStill::sharedBytes);
        return new Response{200,fill,{}};
    }
    void send(Response* r){sent.reset(r);code=r->code;}
};
struct WebHandlerContext {
    bool requireAuth(AsyncWebServerRequest* r){if(!auth)r->code=401;return auth;}
    bool requireDeveloperMode(AsyncWebServerRequest* r){if(!developer)r->code=403;return developer;}
    void sendError(AsyncWebServerRequest* r,int error,const char*){r->code=error;}
};
#include "monitor.inc"
int main(){
    WebHandlerContext c;
    AsyncWebServerRequest r;
    auto run=[&](int expected){r.code=0;readMonitorFrame(&c,&r);assert(r.code==expected);};
    auth=false;run(401);auth=true;developer=false;run(403);developer=true;
    WiFi.remote.v=0x0a000101;run(403);WiFi.remote.v=0x0a000003;
    r.headers["Origin"]="http://outside";run(403);r.headers["Origin"]="http://10.0.0.2";
    r.headers["Forwarded"]="x";run(403);r.headers.erase("Forwarded");
    r.body=1;run(400);r.body=0;r.query=1;run(400);r.query=0;
    run(409);grant=15;enabled=false;run(409);enabled=true;
    memory=false;run(503);memory=true;alloc=false;run(503);alloc=true;
    run(202);assert(r.sent->headers["X-FastBee-View"]=="15");r.sent.reset();
    r.headers["X-FastBee-View"]="14";run(409);r.headers["X-FastBee-View"]="15";
    ready=true;run(429);now+=500;run(200);
    assert(r.sent->headers["Cache-Control"]=="private, no-store");
    uint8_t b[32]{};
    assert(r.sent->fill(b,sizeof b,0)==32 && b[0]==0x42);
    assert(r.sent->fill(b,sizeof b,Still::sharedBytes-1)==1);
    now+=500;run(429);grant=16;assert(!r.sent->fill(b,sizeof b,32));
    r.sent.reset();run(409);r.headers["X-FastBee-View"]="start";run(200);
    now+=3001;assert(!r.sent->fill(b,sizeof b,0));
    r.sent.reset();assert(!sendingFrame);

    // A frame accepted exactly at rollover must still start a full cooldown.
    now=UINT32_MAX-349;run(200);r.sent.reset();
    now=UINT32_MAX;run(429);
    now=0;run(200);r.sent.reset();
    now=1;run(429);
    now=349;run(429);
    now=350;run(200);r.sent.reset();
    // Waiting for the first post-grant frame is rate limited as well.
    now=UINT32_MAX-100;ready=false;run(202);r.sent.reset();
    now=248;run(429);
    now=249;ready=true;run(200);r.sent.reset();
    assert(!sendingFrame);
}
