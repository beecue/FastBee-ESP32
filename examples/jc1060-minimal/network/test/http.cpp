// Host-only request/response harness for the actual AP HTTP handlers.
#include "network.h"
#include <algorithm>
#include <cassert>
#include <map>
#include <string>

using esp_err_t = int;
using httpd_handle_t = void*;
using socklen_t = unsigned;
enum { ESP_OK, ESP_FAIL, AF_INET, HTTP_GET, HTTP_POST };
struct sockaddr {};
struct sockaddr_in { int sin_family; struct { uint32_t s_addr; } sin_addr; };
uint32_t local = Jc::Net::apIp, peer = local + 1;
int getsockname(int, sockaddr* addr, socklen_t*) {
    *reinterpret_cast<sockaddr_in*>(addr) = {AF_INET, {local}};
    return 0;
}
int getpeername(int, sockaddr* addr, socklen_t*) {
    *reinterpret_cast<sockaddr_in*>(addr) = {AF_INET, {peer}};
    return 0;
}
uint32_t ntohl(uint32_t ip) { return ip; }
struct httpd_req_t {
    int method = HTTP_POST;
    const char* uri = "/control";
    std::map<std::string,std::string> headers = {
        {"Host","192.168.4.1"}, {"Origin","http://192.168.4.1"}, {"Content-Type","application/octet-stream"}
    };
    std::string body = "L", result, status;
    size_t content_len = 1, received = 0;
    bool noStore = false;
};
int httpd_req_to_sockfd(httpd_req_t*) { return 1; }
int httpd_req_get_hdr_value_str(httpd_req_t* r, const char* key, char* value, size_t len) {
    auto it = r->headers.find(key);
    if (it == r->headers.end() || it->second.size() >= len) return ESP_FAIL;
    std::memcpy(value, it->second.c_str(), it->second.size()+1);
    return ESP_OK;
}
size_t httpd_req_get_hdr_value_len(httpd_req_t* r, const char* key) { return r->headers[key].size(); }
int httpd_resp_set_status(httpd_req_t* r, const char* status) { r->status = status; return ESP_OK; }
int httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
int httpd_resp_set_hdr(httpd_req_t* r, const char* k, const char* v) {
    if (!std::strcmp(k, "Cache-Control") && !std::strcmp(v, "no-store")) r->noStore = true;
    return ESP_OK;
}
int httpd_resp_sendstr(httpd_req_t* r, const char* data) { r->result = data; return ESP_OK; }
int httpd_req_recv(httpd_req_t* r, char* dst, size_t len) {
    if (!len || r->received >= r->body.size()) return -1;
    *dst = r->body[r->received++];
    return 1;
}
int64_t esp_timer_get_time() { return 0; }
struct httpd_config_t {
    int (*open_fn)(void*, int);
    int stack_size, max_open_sockets, max_uri_handlers, recv_wait_timeout, send_wait_timeout;
    bool lru_purge_enable;
};
#define HTTPD_DEFAULT_CONFIG() {}
struct httpd_uri_t { const char* uri; int method; int (*handler)(httpd_req_t*); };
int routes;
int httpd_start(void** p, httpd_config_t* c) { *p = &routes; return c->open_fn(*p, 1); }
int httpd_stop(void*) { routes = 0; return 0; }
int httpd_register_uri_handler(void*, httpd_uri_t* uri) {
    if (uri->method == HTTP_POST) assert(!std::strcmp(uri->uri, "/control"));
    ++routes;
    return 0;
}
#include "management.cpp"
const char page[] = "page";
const char script[] = "script";
unsigned submissions = 0;
namespace Jc::Net {
bool submit(const Request&) { return ++submissions != 2; }
Metrics snapshot() { return {}; }
}

int main() {
    using namespace Jc::Net;
    assert(startWeb() && routes == 4);
    for (int i = 0; i < 10; ++i) {
        httpd_req_t r;
        if (i == 0) local = 0x0a000001;
        if (i == 1) peer = 0x0a000002;
        if (i == 2) r.headers.erase("Origin");
        if (i == 3) r.headers["Origin"] = "http://jc.test.invalid";
        if (i == 4) r.headers["Host"] = "jc.test.invalid";
        if (i == 5) r.headers["Transfer-Encoding"] = "chunked";
        if (i == 6) r.headers["Content-Type"] = "text/plain";
        if (i == 7) r.content_len = maxBody + 1;
        if (i == 8) r.content_len = 2;
        if (i == 9) r.uri = "/control?x";
        assert(serve(&r) != ESP_OK && !submissions);
        local = apIp;
        peer = local + 1;
    }
    httpd_req_t r;
    r.body = std::string("J") + char(1) + 'x' + std::string(12, 'y');
    r.content_len = r.body.size();
    assert(!serve(&r) && r.noStore && r.status == "202 Accepted" && r.result == "queued");
    httpd_req_t again;
    assert(!serve(&again) && again.noStore && again.status == "409 Conflict");
    httpd_req_t status;
    status.uri = "/status";
    status.method = HTTP_GET;
    status.content_len = 0;
    assert(!serve(&status) && status.noStore && status.result.find("ssid") == std::string::npos &&
           status.result.find("password") == std::string::npos && submissions == 2);
    assert(stopWeb() && !routes && startWeb() && stopWeb());
    std::puts("PASS AP HTTP: 10 rejection paths, bytewise body, busy, no-store, redaction, restart");
}
