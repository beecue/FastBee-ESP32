"""Exercise the firmware CSI service with an offline clock, session and radio."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]

HARNESS = r'''
#include <cassert>
#include <cstring>
#include <string>
#include "network/WifiCsiSampler.h"
#include "core/FeatureInstanceRegistry.h"

struct String : std::string {
    using std::string::string;
    bool isEmpty() const { return empty(); }
};
uint32_t now = UINT32_MAX - 6000;
uint32_t millis() { return now; }
uint32_t esp_random() { return 77; }
bool psramFound() { return true; }
size_t esp_psram_get_size() { return 8U << 20; }
struct {
    unsigned getFlashChipSize() const { return 16U << 20; }
    unsigned getPsramSize() const { return 8U << 20; }
} ESP;

enum { IPv4, WIFI_MODE_STA, WL_CONNECTED, WIFI_SCAN_RUNNING };
struct IP {
    uint32_t v;
    int type() const { return IPv4; }
    operator uint32_t() const { return v; }
};
struct {
    IP localIP() const { return {0x0a000001}; }
    uint32_t subnetMask() const { return 0xffffff00; }
    int getMode() const { return WIFI_MODE_STA; }
    int status() const { return WL_CONNECTED; }
    int scanComplete() const { return -2; }
} WiFi;
class AsyncWebServerRequest {
public:
    bool forwarded = false, local = true, cookie = true, same = true;
    const AsyncWebServerRequest* client() const { return this; }
    bool hasHeader(const char*) const { return forwarded; }
    unsigned params() const { return 0; }
    IP localIP() const { return WiFi.localIP(); }
    IP remoteIP() const { return {local ? 0x0a000002u : 0x0b000002u}; }
    String header(const char* key) const {
        return !strcmp(key, "Host") ? "device" : (same ? "http://device" : "");
    }
} req;

enum class NetworkType { NET_WIFI };
class AuthManager {
public:
    uint64_t current = 9;
    bool valid = true, ota = false;
    String cookieName = "test";
    const AuthManager& getSecurityConfig() const { return *this; }
    static String extractSessionIdFromCookie(AsyncWebServerRequest* r, const String&) {
        return r->cookie ? "mock" : "";
    }
    bool isSessionActorActive(uint64_t actor) const { return valid && actor == 9; }
    bool busyForWifiTrial() const { return ota; }
    NetworkType getNetworkType() const { return NetworkType::NET_WIFI; }
} manager;
#include <ArduinoJson.h>
struct Login { bool success; uint64_t outputActor; String sessionId; };
class WebHandlerContext {
public:
    AuthManager *authManager = &manager, *networkManager = &manager, *otaManager = &manager;
    bool requireSameOrigin(AsyncWebServerRequest*) { return true; }
    Login authenticateRequest(AsyncWebServerRequest*) { return {manager.valid, manager.current, "mock"}; }
    int status = 0;
    uint32_t id = 0;
    std::string state;
    void sendError(AsyncWebServerRequest*, int code, const char*) { status = code; }
    void sendSuccess(AsyncWebServerRequest*, const JsonDocument& data) {
        status = 200;
        id = data["id"].as<uint32_t>();
        state = data["state"].as<const char*>();
        if (state == "insufficient") assert(data["reason"] == "sparse" && data["windowMs"] == 20000);
        else assert(data["reason"].isNull());
    }
} web;

namespace FastBee {
struct RuntimeFeatureManager {
    bool enabled = true;
    bool configReadBlocked() const { return false; }
    bool shouldEnable(const char*) const { return enabled; }
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager x; return x; }
};
struct MemoryBudget {
    static inline unsigned available = 49152, largest = 16384;
    static unsigned dram8Free() { return available; }
    static unsigned dram8Largest() { return largest; }
};
namespace WifiCsiSampler {
    bool on = false, canStop = true, link = true;
    bool start(uint32_t, uint32_t duration) { assert(duration); return on = link; }
    bool renew(uint32_t, uint32_t duration) { return on && duration; }
    bool poll(uint32_t) { return on && link; }
    void revoke() { on = false; }
    bool stop() { revoke(); return canStop; }
    Snapshot snapshot() {
        if (on) return {"insufficient", 4, 0, 5000, "sparse", 20000};
        return {"stopped", 0, 0, 0};
    }
}
}
#include "network/WifiCsiService.cpp"
namespace Service = FastBee::WifiCsiService;
namespace Sampler = FastBee::WifiCsiSampler;
int post(const char* action, unsigned id = 0, bool confirmed = true) {
    JsonDocument body;
    body["action"] = action;
    if (id) body["id"] = id;
    else body["confirmed"] = confirmed;
    web.status = 0;
    Service::handle(web, &req, body.as<JsonVariantConst>());
    return web.status;
}
void tick(uint32_t elapsed = 1000) { now += elapsed; Service::maintain(web, true); }
unsigned run() {
    assert(post("start") == 200 && web.id && web.state == "starting" && !Sampler::on);
    tick();
    assert(Sampler::on);
    return web.id;
}
int main() {
    Service::registerObserver();
    assert(post("start", 0, false) == 400 && post("renew") == 400);
    req.forwarded = true; assert(post("start") == 403); req.forwarded = false;
    req.local = false; assert(post("start") == 403); req.local = true;
    req.cookie = false; assert(post("start") == 403); req.cookie = true;
    req.same = false; assert(post("start") == 403); req.same = true;
    auto& features = FastBee::RuntimeFeatureManager::instance();
    features.enabled = false; assert(post("start") == 409); features.enabled = true;
    manager.ota = true; assert(post("start") == 409); manager.ota = false;
    assert(FastBee::WifiTrialRadio::beginScan() && !FastBee::WifiTrialRadio::beginScan() && post("start") == 409);
    FastBee::WifiTrialRadio::endScan();
    auto id = run();
    assert(post("start") == 409 && post("stop", id + 1) == 409);
    manager.current = 10;
    assert(post("renew", id) == 409 && post("stop", id) == 409 && Sampler::on);
    manager.current = 9;
    tick(4000);
    assert(post("renew", id) == 200 && web.state == "insufficient");
    tick(15000);
    assert(!FastBee::WifiTrialRadio::reserved() && !Sampler::on && post("renew", id) == 409);
    const auto next = run();
    assert(next != id && post("stop", id) == 409);
    assert(post("stop", next) == 200 && web.state == "stopping" && !Sampler::on);
    Sampler::canStop = false;
    tick();
    assert(FastBee::WifiTrialRadio::reserved() && post("start") == 409);
    Sampler::canStop = true;
    tick();
    assert(!FastBee::WifiTrialRadio::reserved());
    run(); manager.valid = false; tick(); assert(!Sampler::on); manager.valid = true;
    run(); Sampler::link = false; tick(); assert(!Sampler::on); Sampler::link = true;
    run(); assert(!FastBee::WifiTrialRadio::beginScan() && !Sampler::on); tick();
    run(); FastBee::MemoryBudget::available--; tick(); assert(!Sampler::on);
    FastBee::MemoryBudget::available++;
    // 总量充足但连续块不足时，拒绝启动，运行中的续期也必须撤销并等待清理完成。
    auto& largest = FastBee::MemoryBudget::largest;
    --largest;
    assert(post("start") == 409 && !FastBee::WifiTrialRadio::reserved());
    ++largest;
    id = run();
    --largest;
    assert(post("renew", id) == 409 && !Sampler::on && FastBee::WifiTrialRadio::reserved());
    Sampler::canStop = false;
    tick();
    ++largest;
    assert(FastBee::WifiTrialRadio::reserved() && post("start") == 409);
    Sampler::canStop = true;
    tick();
    assert(!FastBee::WifiTrialRadio::reserved() && post("renew", id) == 409);
    run(); Service::maintain(web, false); assert(!FastBee::WifiTrialRadio::reserved());
    run(); features.enabled = false; tick(); assert(!FastBee::WifiTrialRadio::reserved());
}
'''


class CsiServiceTest(unittest.TestCase):
    def test_local_session_and_exclusion(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        headers = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"), None)
        if not compiler or not headers:
            self.skipTest("Requires C++17 and installed ArduinoJson")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="wifi-csi-service-") as work:
            folder = Path(work)
            for name in ("core/FeatureFlags.h", "core/RuntimeFeatureManager.h", "core/MemoryBudget.h",
                         "network/WebHandlerContext.h", "network/NetworkManager.h", "network/OTAManager.h",
                         "security/AuthManager.h", "WiFi.h", "esp_random.h", "esp_psram.h"):
                path = folder / name
                path.parent.mkdir(exist_ok=True)
                path.touch()
            source = folder / "main.cpp"
            source.write_text(HARNESS, encoding="utf-8")
            binary = source.with_suffix(".exe")
            subprocess.run([compiler, "-std=c++17", "-DFASTBEE_ENABLE_WIFI_CSI=1", "-DFASTBEE_ENABLE_OTA=1",
                            "-I", str(folder), "-I", str(ROOT / "include"), "-I", str(headers.parent),
                            "-I", str(ROOT / "src"), str(source), "-o", str(binary)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)
