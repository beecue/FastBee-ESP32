// Inside the same T07 AP-only handler. No additional listener or STA management.
esp_err_t screenConfig(httpd_req_t* req) {
    if (req->method == HTTP_POST) {
        if (!header(req, "Origin", "http://192.168.4.1") ||
            !header(req, "Content-Type", "application/json") ||
            httpd_req_get_hdr_value_len(req, "Transfer-Encoding") || !req->content_len ||
            req->content_len > Design::maxPost) return ESP_FAIL;
        char* input = Design::requestBuffer();
        const auto deadline = esp_timer_get_time() + 4 * second;
        size_t n = 0;
        while (n < req->content_len && esp_timer_get_time() < deadline) {
            int got = httpd_req_recv(req, input+n, req->content_len-n);
            if (got <= 0) break;
            n += size_t(got);
        }
        auto result = n == req->content_len ? Design::save(n) : Design::Result::Invalid;
        wipe(input, n);
        if (n != req->content_len) return ESP_FAIL;
        if (result != Design::Result::Ok) {
            const char* code = result == Design::Result::Conflict ? "409 Conflict" :
                               result == Design::Result::Full ? "503 Service Unavailable" : "422 Unprocessable Content";
            return respond(req, code, "application/json", "{\"accepted\":false}");
        }
    } else if (req->content_len) return ESP_FAIL;
    const char* data = Design::readback();
    return data ? respond(req, "200 OK", "application/json", data) : ESP_FAIL;
}
