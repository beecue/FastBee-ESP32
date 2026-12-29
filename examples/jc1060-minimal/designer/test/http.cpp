// Offline only. Reuse the AP HTTP fixture with the exact staged request handlers.
#include "http.inc"
#include "service.h"
#include <cstdlib>
#include <fstream>
#include <iterator>

using StaticSemaphore_t = unsigned;
using SemaphoreHandle_t = unsigned*;
enum { MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2 };
static bool denyLock, denyHeap;
static size_t freeBlock = 2000000;
static unsigned largest = 60000, outstanding, frames;
namespace FastBee {
struct MemoryBudget {
    static unsigned dram8Largest() { return largest; }
    static unsigned dram8Free() { return 150000; }
};
}
int pdMS_TO_TICKS(int n) { return n; }
unsigned* xSemaphoreCreateMutexStatic(unsigned* p) { return p; }
bool xSemaphoreTake(unsigned* p, int) { return !denyLock && !*p && ++*p; }
void xSemaphoreGive(unsigned* p) { assert(*p == 1); --*p; }
void vSemaphoreDelete(unsigned* p) { assert(!*p); }
size_t heap_caps_get_largest_free_block(unsigned flags) { assert(flags == 3); return freeBlock; }
void* heap_caps_malloc(size_t n, unsigned flags) {
    assert(flags == 3);
    if (denyHeap) return nullptr;
    ++outstanding;
    return std::malloc(n);
}
void heap_caps_free(void* p) { assert(p && outstanding); --outstanding; std::free(p); }
int esp_wifi_sta_get_rssi(int*) { return ESP_FAIL; }
namespace Jc::Design {
void render(uint16_t*, const Scene&, int, const Values&) { ++frames; }
}
#include "service.cpp"
#include "preset.inc"

int main() {
    using namespace Jc::Net;
    namespace D = Jc::Design;
    freeBlock = 1200000;
    assert(!D::begin());
    freeBlock = 2000000;
    largest = 32767;
    assert(!D::begin());
    largest = 60000;
    denyHeap = true;
    assert(!D::begin() && !outstanding);
    denyHeap = false;
    assert(D::begin() && !D::begin() && outstanding == 1);
    assert(startWeb() && routes == 6);
    const char* path = "/api/screen-panel/config";
    auto read = [&]() {
        httpd_req_t r;
        r.uri = path;
        r.method = HTTP_GET;
        r.content_len = 0;
        assert(!serve(&r) && r.noStore && r.status == "200 OK");
        return r.result;
    };
    const auto original = read();
    assert(original.find("\"revision\":1,\"renderedRevision\":0,\"storage\":\"psram\",\"persisted\":false") != std::string::npos);
    httpd_req_t post;
    post.uri = path;
    post.headers["Content-Type"] = "application/json";
    post.body = std::string("{\"expectedRevision\":1,\"config\":") + schemaJson + "}";
    const auto offset = post.body.find("\"brightnessPercent\":40");
    assert(offset != std::string::npos);
    post.body.replace(offset, 22, "\"brightnessPercent\":55");
    const auto value = post.body.find("\"actionValue\":40");
    assert(value != std::string::npos);
    post.body.replace(value, 16, "\"actionValue\":55");
    post.content_len = post.body.size();
    for (int i = 0; i < 12; ++i) {
        auto r = post;
        if (i == 0) local = 0x0a000001;
        if (i == 1) peer = 0x0a000002;
        if (i == 2) r.headers.erase("Origin");
        if (i == 3) r.headers["Origin"] = "http://jc.test.invalid";
        if (i == 4) r.headers["Host"] = "jc.test.invalid";
        if (i == 5) r.headers["Transfer-Encoding"] = "chunked";
        if (i == 6) r.headers["Content-Type"] = "text/plain";
        if (i == 7) r.content_len = D::maxPost + 1;
        if (i == 8) ++r.content_len;
        if (i == 9) r.uri = "/api/screen-panel/config?x";
        if (i == 10) r.content_len = 0;
        if (i == 11) r.method = HTTP_GET;
        assert(serve(&r) != ESP_OK && !submissions);
        local = apIp;
        peer = local+1;
        assert(read() == original);
    }
    auto rejected = post;
    rejected.body.back() = '!';
    assert(!serve(&rejected) && rejected.status.find("422") == 0 && read() == original);
    auto timeout = post;
    denyLock = true;
    assert(!serve(&timeout) && timeout.status.find("503") == 0 && read() == original);
    denyLock = false;
    auto valid = post;
    assert(!serve(&valid) && valid.received == valid.content_len && valid.status == "200 OK" && valid.noStore);
    const auto saved = read();
    assert(valid.result == saved && saved.find("\"revision\":2,\"renderedRevision\":0") != std::string::npos);
    assert(saved.find("\"brightnessPercent\":55") != std::string::npos && D::changed());
    assert(!serve(&post) && post.status.find("409") == 0 && read() == saved);
    for (size_t i = 0; i < post.received; ++i) assert(!D::requestBuffer()[i]);
    D::retain();
    uint16_t pixel = 0;
    assert(D::frame(&pixel) && frames == 1 && D::brightness() == 55 && !D::changed() && read() == saved);
    D::completed();
    assert(read().find("\"revision\":2,\"renderedRevision\":2") != std::string::npos);
    D::panelDone();
    assert(read() == saved && stopWeb() && !routes && !submissions);
    D::release();
    assert(outstanding == 1);
    D::release();
    assert(!outstanding);
    assert(D::begin() && startWeb() && read() == original && stopWeb());
    D::release();
    assert(!outstanding);
    std::puts("PASS T08 AP HTTP: 12 invalid requests, 422/503/409, POST and GET, refresh, release, cold restart");
}
