#include "network.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include <cstdio>
#include <initializer_list>

extern const char page[] asm("_binary_index_html_start");
extern const char script[] asm("_binary_app_js_start");

namespace Jc::Net {
namespace {
httpd_handle_t server = nullptr;

esp_err_t apOnly(httpd_handle_t, int fd) {
    sockaddr_in local{}, peer{};
    socklen_t size = sizeof(local);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&local), &size) || local.sin_family != AF_INET ||
        getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) || peer.sin_family != AF_INET)
        return ESP_FAIL;
    return apPeer(ntohl(local.sin_addr.s_addr), ntohl(peer.sin_addr.s_addr)) ? ESP_OK : ESP_FAIL;
}

bool header(httpd_req_t* req, const char* name, const char* expected) {
    char value[48]{};
    return httpd_req_get_hdr_value_str(req, name, value, sizeof(value)) == ESP_OK &&
           std::strcmp(value, expected) == 0;
}

esp_err_t respond(httpd_req_t* req, const char* status, const char* type, const char* data) {
    if (httpd_resp_set_status(req, status) != ESP_OK || httpd_resp_set_type(req, type) != ESP_OK ||
        httpd_resp_set_hdr(req, "Cache-Control", "no-store") != ESP_OK ||
        httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff") != ESP_OK ||
        httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer") != ESP_OK ||
        httpd_resp_set_hdr(req, "Content-Security-Policy",
            "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; connect-src 'self'; "
            "base-uri 'none'; frame-ancestors 'none'; form-action 'none'") != ESP_OK) return ESP_FAIL;
    return httpd_resp_sendstr(req, data);
}

esp_err_t control(httpd_req_t* req) {
    if (!header(req, "Origin", "http://192.168.4.1") ||
        !header(req, "Content-Type", "application/octet-stream") || !req->content_len ||
        req->content_len > maxBody || httpd_req_get_hdr_value_len(req, "Transfer-Encoding")) return ESP_FAIL;
    uint8_t body[maxBody]{};
    size_t n = 0;
    const int64_t until = esp_timer_get_time() + 3 * second;
    while (n < req->content_len && esp_timer_get_time() < until) {
        int chunk = httpd_req_recv(req, reinterpret_cast<char*>(body + n), req->content_len - n);
        if (chunk <= 0) break;
        n += size_t(chunk);
    }
    Request next;
    bool ok = n == req->content_len && decode(body, n, JC_NETWORK_STAGE == 7, next);
    wipe(body, sizeof(body));
    if (!ok) return ESP_FAIL;
    bool accepted = submit(next);
    next.clear();
    return respond(req, accepted ? "202 Accepted" : "409 Conflict", "text/plain", accepted ? "queued" : "busy");
}

esp_err_t serve(httpd_req_t* req) {
    if (apOnly(server, httpd_req_to_sockfd(req)) != ESP_OK || !header(req, "Host", "192.168.4.1") ||
        std::strchr(req->uri, '?')) return ESP_FAIL;
    if (req->method == HTTP_POST) return control(req);
    if (req->content_len) return ESP_FAIL;
    if (!std::strcmp(req->uri, "/")) return respond(req, "200 OK", "text/html; charset=utf-8", page);
    if (!std::strcmp(req->uri, "/app.js"))
        return respond(req, "200 OK", "application/javascript; charset=utf-8", script);
    const auto m = snapshot();
    char json[512];
    int size = std::snprintf(json, sizeof(json),
        "{\"stage\":%d,\"cp\":\"2.%u.%u\",\"wifi\":\"%s\",\"online\":%d,\"active\":%d,\"retries\":%u,"
        "\"mqtt\":\"%s\",\"ack\":%d,\"echo\":%d,\"rounds\":%u,\"left\":%u,\"dram\":%u,"
        "\"largest\":%u,\"low\":%u,\"psram\":%u,\"stack\":%u}",
        JC_NETWORK_STAGE, m.minor, m.patch, m.wifi, m.ipReady, m.active, m.retries, m.mqtt,
        m.ack, m.echo, m.rounds, m.left, m.dram, m.largest, m.low, m.psram, m.stack);
    if (size < 0 || size >= int(sizeof(json))) return ESP_FAIL;
    return respond(req, "200 OK", "application/json", json);
}
}  // namespace

bool startWeb() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.open_fn = apOnly;
    config.stack_size = 6144;
    config.max_open_sockets = 3;
    config.max_uri_handlers = 4;
    config.recv_wait_timeout = config.send_wait_timeout = 2;
    config.lru_purge_enable = true;
    if (httpd_start(&server, &config) != ESP_OK) return false;
    for (auto path : {"/", "/app.js", "/status", "/control"}) {
        httpd_uri_t handler{};
        handler.uri = path;
        handler.method = std::strcmp(path, "/control") == 0 ? HTTP_POST : HTTP_GET;
        handler.handler = serve;
        if (httpd_register_uri_handler(server, &handler) != ESP_OK) return false;
    }
    return true;
}

bool stopWeb() {
    if (!server) return true;
    if (httpd_stop(server) != ESP_OK) return false;
    server = nullptr;
    return true;
}
}  // namespace Jc::Net
