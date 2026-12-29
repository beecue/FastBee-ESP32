#include "network/WifiCsiService.h"

#if FASTBEE_ENABLE_WIFI_CSI
#include "network/WifiCsiLease.h"
#include "network/WifiTrialRadio.h"
#include "network/WifiCsiSampler.h"
#include "network/WebHandlerContext.h"
#include "network/NetworkManager.h"
#include "network/OTAManager.h"
#include "core/FeatureInstanceRegistry.h"
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "security/AuthManager.h"
#include <WiFi.h>
#include <atomic>
#include <esp_psram.h>
#include <esp_random.h>

namespace FastBee::WifiCsiService {
namespace {

std::atomic<uint32_t> epoch{0};
std::atomic_flag occupied = ATOMIC_FLAG_INIT;
// 不等待、不自旋。互斥期间不发送 HTTP 响应，撤权路径也不等待维护任务。
struct TryLock {
    const bool acquired = !occupied.test_and_set();
    ~TryLock() { if (acquired) occupied.clear(); }
};

Lease lease{};
bool sampling = false;
uint32_t sequence = 0;

FeatureInstanceSnapshot observe(const void*) {
    TryLock lock;
    if (!lock.acquired) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Busy);
    if (!lease.id) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Stopped);
    if (!lease.actor || !lease.validFor(millis(), epoch.load()) ||
        (sampling && !strcmp(WifiCsiSampler::snapshot().state, "stopped")))
        return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::CleanupPending);
    return FeatureInstanceSnapshot::lifecycle(sampling ? FeatureInstanceState::Running : FeatureInstanceState::Busy);
}

bool localStation(AsyncWebServerRequest* request) {
    const auto* client = request->client();
    if (!client || request->hasHeader("Forwarded") || request->hasHeader("X-Forwarded-For") ||
        request->hasHeader("X-Forwarded-Host") || request->hasHeader("X-Real-IP")) return false;
    const String host = request->header("Host");
    const String origin = request->header("Origin");
    if (host.isEmpty() || (origin != "http://" + host && origin != "https://" + host)) return false;
    const auto local = WiFi.localIP();
    const auto peer = client->remoteIP();
    const uint32_t mask = WiFi.subnetMask();
    return local.type() == IPv4 && peer.type() == IPv4 && uint32_t(local) && uint32_t(peer) && mask &&
           client->localIP() == local && ((uint32_t(peer) ^ uint32_t(local)) & mask) == 0;
}

const char* blocked(WebHandlerContext& ctx) {
    auto& manager = RuntimeFeatureManager::instance();
    if (manager.configReadBlocked() || !manager.shouldEnable("wifiCsi"))
        return "请先在功能配置中允许 WiFi 感知并检查资源准入";
    if (!ctx.networkManager || ctx.networkManager->getNetworkType() != NetworkType::NET_WIFI ||
        WiFi.getMode() != WIFI_MODE_STA || WiFi.status() != WL_CONNECTED ||
        WiFi.scanComplete() == WIFI_SCAN_RUNNING) return "需要已连接且未扫描的 STA 网络";
#if FASTBEE_ENABLE_OTA
    if (!ctx.otaManager || ctx.otaManager->busyForWifiTrial()) return "升级服务未就绪或正在使用";
#endif
    if (MemoryBudget::dram8Free() < 48u * 1024 || MemoryBudget::dram8Largest() < 16u * 1024)
        return "内部内存或连续块不足";
    return nullptr;
}

struct Reply {
    uint32_t id = 0;
    uint32_t remaining = 0;
    WifiCsiSampler::Snapshot summary{"starting", 0, 0, 0};
};

const char* execute(WebHandlerContext& ctx, uint64_t actor, bool start, bool stop, uint32_t id, Reply& reply) {
    TryLock lock;
    if (!lock.acquired) return "感知服务忙，请重新确认";
    if (start) {
        const uint32_t revision = epoch.load();
        if (ESP.getFlashChipSize() != 16u * 1024 * 1024 || !psramFound() ||
            esp_psram_get_size() != 8u * 1024 * 1024 || !ESP.getPsramSize())
            return "需要 S3-F16R8 和可用的外部内存";
        if (!WifiTrialRadio::reserve()) return "扫描、感知或清理正在进行";
        const char* error = blocked(ctx);
        if (error || revision != epoch.load()) {
            WifiTrialRadio::release();
            return error ? error : "感知已取消";
        }
        // id 仅区分本次启动与迟到的续期，授权始终绑定登录会话。
        if (!sequence) sequence = esp_random();
        if (!++sequence) ++sequence;
        const uint32_t now = millis();
        lease = {actor, sequence, revision, now, now};
        reply.id = lease.id;
        reply.remaining = Lease::TotalMs;
        return nullptr;
    }
    if (!lease.owns(actor, id)) return "感知已结束或会话不匹配，请重新确认";
    reply.id = id;
    if (stop) {
        cancel();
        reply.summary.state = "stopping";
        return nullptr;
    }
    const char* error = blocked(ctx);
    const uint32_t now = millis();
    if (error || !sampling || !lease.validFor(now, epoch.load())) {
        cancel();
        return error ? error : "感知未就绪或已结束，请检查网络和功能配置";
    }
    lease.renewed = now;
    if (!WifiCsiSampler::renew(now, lease.validFor(now, epoch.load()))) {
        cancel();
        return "连接已变化或感知已结束";
    }
    reply.remaining = lease.remaining(now);
    reply.summary = WifiCsiSampler::snapshot();
    return nullptr;
}

} // namespace

void registerObserver() {
    static const FeatureInstanceObserver observer{"wifiCsi", observe, nullptr};
    FeatureInstanceRegistry::instance().registerObserver(&observer);
}

void cancel() {
    ++epoch;
    WifiCsiSampler::revoke();
}

void maintain(WebHandlerContext& ctx, bool webRunning) {
    if (!WifiTrialRadio::reserved()) return;
    TryLock lock;
    if (!lock.acquired || !lease.id) return;
    if (webRunning && lease.actor && lease.validFor(millis(), epoch.load()) && !blocked(ctx) && ctx.authManager &&
        static_cast<AuthManager*>(ctx.authManager)->isSessionActorActive(lease.actor)) {
        const uint32_t now = millis();
        const uint32_t duration = lease.validFor(now, epoch.load());
        if (duration && (sampling ? WifiCsiSampler::poll(now) : WifiCsiSampler::start(now, duration)) &&
            lease.validFor(millis(), epoch.load())) {
            sampling = true;
            return;
        }
    }
    // 任何步骤失败都禁止重入。下一次维护仅重试清理，绝不自动开始新一轮。
    sampling = false;
    lease.actor = 0;
    if (WifiCsiSampler::stop()) {
        lease = {};
        WifiTrialRadio::release();
    }
}

void handle(WebHandlerContext& ctx, AsyncWebServerRequest* request, JsonVariantConst body) {
    if (!ctx.requireSameOrigin(request)) return;
    if (!ctx.authManager || !localStation(request)) {
        ctx.sendError(request, 403, "仅限同网段的本地 WiFi 管理页");
        return;
    }
    const auto auth = ctx.authenticateRequest(request);
    if (!auth.success || !auth.outputActor || auth.sessionId.isEmpty() ||
        AuthManager::extractSessionIdFromCookie(request,
            static_cast<AuthManager*>(ctx.authManager)->getSecurityConfig().cookieName) != auth.sessionId) {
        ctx.sendError(request, 403, "请先登录设备");
        return;
    }
    const JsonObjectConst object = body.as<JsonObjectConst>();
    const bool start = object["action"] == "start";
    const bool stop = object["action"] == "stop";
    const uint32_t id = object["id"].is<uint32_t>() ? object["id"].as<uint32_t>() : 0;
    if (request->params() || object.size() != 2 ||
        (start ? (!object["confirmed"].is<bool>() || !object["confirmed"].as<bool>())
               : (!id || (!stop && object["action"] != "renew")))) {
        ctx.sendError(request, 400, "需要明确确认启动或提供本次感知编号");
        return;
    }
    Reply reply;
    if (const char* error = execute(ctx, auth.outputActor, start, stop, id, reply)) {
        ctx.sendError(request, 409, error);
        return;
    }
    JsonDocument data;
    data["id"] = reply.id;
    data["state"] = reply.summary.state;
    if (reply.summary.reason) data["reason"] = reply.summary.reason;
    data["samples"] = reply.summary.samples;
    data["windowMs"] = reply.summary.windowMs;
    data["dropped"] = reply.summary.dropped;
    data["gapMs"] = reply.summary.gapMs;
    data["remainingMs"] = reply.remaining;
    if (data.overflowed()) {
        cancel();
        ctx.sendError(request, 503, "感知摘要内存不足");
        return;
    }
    ctx.sendSuccess(request, data);
}

} // namespace FastBee::WifiCsiService
#endif
