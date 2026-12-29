"""Exercise the production status cache, reader and rejection paths on the host."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "test/unit"))
from test_feature_network_fixed_json import SerializerFixtureBase
from test_sensor_publication import definition


class StatusCacheRetirementTests(SerializerFixtureBase):
    @classmethod
    def setUpClass(cls):
        route = "src/network/handlers/SystemRouteHandler.cpp"
        header = "include/network/handlers/SystemRouteHandler.h"
        cls.prepare((), (route, header, "include/network/JsonFragmentsResponse.h",
                         "test/unit/test_status_cache_retirement.py"))
        source = (ROOT / route).read_text(encoding="utf-8")
        declarations = (ROOT / header).read_text(encoding="utf-8")
        cache = declarations[declarations.index("struct ResponseCache {"):
                             declarations.index("void handleSystemInfo(")]
        handler = definition(source, "void SystemRouteHandler::handleSystemStatus(")
        # Only replace device-specific field collection. Retain the production
        # factory call, overflow check, serialization and all cache transitions.
        begin = handler.index('    wrapper["success"]')
        end = handler.index("    if (wrapper.overflowed())", begin)
        handler = handler[:begin] + '    wrapper["generation"] = builds;\n' + handler[end:]
        (cls.temp / "ESPAsyncWebServer.h").write_text(r"""
#pragma once
struct AsyncAbstractResponse {
    virtual ~AsyncAbstractResponse() = default;
    virtual bool _sourceValid() const = 0;
    virtual size_t _fillBuffer(uint8_t*, size_t) = 0;
    void addHeader(const char*, const char*) {}
    int _code = 0;
    std::string _contentType;
    size_t _contentLength = 0;
    bool _sendContentLength = false;
};
""", encoding="utf-8")
        harness = HARNESS.replace("@READER@", definition(source, "class CachedStatusReader"))
        harness = harness.replace("@CACHE@", cache).replace("@HANDLER@", handler)
        path = cls.temp / "status_cache.cpp"
        path.write_text(harness, encoding="utf-8")
        cls.binary = cls.compile(str(path), "status-cache-retirement",
                                 ["-DARDUINOJSON_ENABLE_ARDUINO_STRING=0"])

    def test_hit_then_expiry_releases_old_body_before_dom(self):
        self.check(self.binary, "expiry")

    def test_guard_invalidates_fresh_body(self):
        self.check(self.binary, "critical")

    def test_feature_mask_change_invalidates_cache_before_ttl(self):
        self.check(self.binary, "features")

    def test_reader_survives_expiry_and_releases_on_last_byte(self):
        self.check(self.binary, "slow")

    def test_overflow_drops_stale_body_and_next_request_recovers(self):
        self.check(self.binary, "overflow")


HARNESS = r"""
#include "serializer_trace_allocator.h"
#include "network/JsonFragmentsResponse.h"

@READER@;

struct AsyncWebServerRequest {
    std::unique_ptr<AsyncAbstractResponse> response;
    int code = 0;
    void send(AsyncAbstractResponse* body) { response.reset(body); code = body->_code; }
    std::string take(size_t limit) {
        uint8_t buf[64];
        assert(response && limit <= sizeof(buf));
        size_t count = response->_fillBuffer(buf, limit);
        assert(count <= limit);
        return std::string(reinterpret_cast<char*>(buf), count);
    }
};
namespace HandlerUtils {
void sendJsonError(AsyncWebServerRequest* request, int code, const char*, int = 0) {
    request->code = code;
}
}
enum class MemoryGuardLevel { NORMAL, CRITICAL };
struct HealthMonitor {
    MemoryGuardLevel level = MemoryGuardLevel::NORMAL;
    MemoryGuardLevel getMemoryGuardLevel() const { return level; }
};
struct FastBeeFramework {
    HealthMonitor monitor;
    static FastBeeFramework* getInstance() { static FastBeeFramework fw; return &fw; }
    HealthMonitor* getHealthMonitor() { return &monitor; }
};
struct SystemRouteHandler {
    @CACHE@
    SystemRouteHandler* ctx = this;
    void noteWebRequestActivity() {}
    void handleSystemStatus(AsyncWebServerRequest*);
};
static SystemRouteHandler route;
static SerializerTraceAllocator allocator(100);
static unsigned builds = 0;
static unsigned long nowMs = 100;
static std::weak_ptr<String> previous;
static bool slow = false;
namespace FastBee {
struct RuntimeFeatureManager {
    uint32_t enabledMask = 1;
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager current; return current; }
    const RuntimeFeatureManager& captureUserConfig() const { return *this; }
};
JsonDocument makeJsonDocument() {
    // At allocation time the reader may own the old bytes, the cache may not.
    assert(!route._statusCache.valid && !route._statusCache.json);
    assert(previous.use_count() == (slow ? 1 : 0));
    ++builds;
    return JsonDocument(&allocator);
}
}
#define millis() nowMs
@HANDLER@
#undef millis

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string mode = argv[1];
    const std::string body = "{\"generation\":1}";
    AsyncWebServerRequest first;
    route.handleSystemStatus(&first);
    assert(first.code == 200 && first.response->_contentLength == body.size());
    previous = route._statusCache.json;
    slow = mode == "slow";
    const size_t prefix = slow ? 3 : body.size();
    assert(first.take(prefix) == body.substr(0, prefix));

    nowMs += route.STATUS_CACHE_TTL - 1;
    AsyncWebServerRequest hit;
    route.handleSystemStatus(&hit);
    assert(hit.code == 200 && hit.take(64) == body && builds == 1);
    if (mode == "critical")
        FastBeeFramework::getInstance()->monitor.level = MemoryGuardLevel::CRITICAL;
    else if (mode == "features")
        FastBee::RuntimeFeatureManager::instance().enabledMask |= uint32_t{1} << 31;
    else
        ++nowMs;  // exactly TTL, relative to the original build

    if (mode == "overflow") {
        allocator.limit = allocator.calls;
        AsyncWebServerRequest rejected;
        route.handleSystemStatus(&rejected);
        assert(rejected.code == 503 && !rejected.response && builds == 2);
        assert(previous.expired() && !route._statusCache.valid && !route._statusCache.json);
        assert(allocator.live.empty());
        allocator.limit += 100;
    }
    AsyncWebServerRequest fresh;
    route.handleSystemStatus(&fresh);
    assert(fresh.code == 200 && builds == (mode == "overflow" ? 3U : 2U));
    assert(fresh.take(64) == "{\"generation\":" + std::to_string(builds) + "}");
    assert(route._statusCache.valid && allocator.live.empty());
    if (mode == "features") {
        AsyncWebServerRequest stable;
        route.handleSystemStatus(&stable);
        assert(stable.code == 200 && stable.take(64) == "{\"generation\":2}" && builds == 2);
        FastBee::RuntimeFeatureManager::instance().enabledMask = 1;
        AsyncWebServerRequest reverted;
        route.handleSystemStatus(&reverted);
        assert(reverted.code == 200 && reverted.take(64) == "{\"generation\":3}" && builds == 3);
    }
    if (slow) {
        assert(!previous.expired());
        assert(first.take(64) == body.substr(prefix));
    }
    assert(previous.expired());
}
"""


if __name__ == "__main__":
    unittest.main()
