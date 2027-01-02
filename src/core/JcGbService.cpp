#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_GB
#include "core/JcGbService.h"
#include "core/CameraSettingsStore.h"
#include "core/FeatureInstanceRegistry.h"
#include "core/RuntimeFeatureManager.h"
#include "network/NetworkManager.h"
#include "systems/ConfigTransaction.h"
#include "camera/NetworkLease.h"
#include "camera/boards/JcGbMedia.h"
#include "camera/gb/Endpoint.h"
#include "camera/gb/EspDigestCrypto.h"
#include <bootloader_random.h>
#include <esp_private/adc_share_hw_ctrl.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <atomic>
#include <mutex>

namespace FastBee::Camera::JcGb {
namespace {
using Endpoint = Gb::Endpoint<JcGbMedia>;
constexpr uint32_t stackBytes = 20 * 1024;
constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr uint32_t KiB = 1024;
uint64_t elapsedMs() { return uint64_t(esp_timer_get_time()) / 1000; }
uint32_t clockMs() { return static_cast<uint32_t>(elapsedMs()); }

struct Snapshot {
    uint64_t session = 0;
    uint32_t revision = 0, frames = 0, dropped = 0, stack = 0;
    bool registered = false, streaming = false, catalog = false, first = false, releasing = false;
    const char* reason = nullptr;
};

std::mutex snapshotLock;
Snapshot current;
bool interrupted = false;
std::atomic<bool> running{false}, closing{false}, invalid{false}, cleanup{false};
std::atomic<uint32_t> epoch{1}, dormant{0};
std::atomic<FeatureInstanceState> lifecycle{FeatureInstanceState::NotInitialized};

bool enabled() {
    return !closing.load() && !invalid.load() && RuntimeFeatureManager::instance().shouldEnable("jcGb");
}

void setIdle(const char* reason, uint32_t revision = 0) {
    std::lock_guard<std::mutex> guard(snapshotLock);
    current = {};
    current.reason = reason;
    current.revision = revision;
    interrupted = false;
}

// C6 RF is not a local entropy source. The P4 ADC pair must be reserved
// together, on the same task, before obtaining any SIP randomness.
struct Entropy {
    bool active = false;
    bool begin() {
        if (adc_lock_try_acquire(ADC_UNIT_1) != ESP_OK) return false;
        if (adc_lock_try_acquire(ADC_UNIT_2) != ESP_OK) {
            adc_lock_release(ADC_UNIT_1);
            return false;
        }
        bootloader_random_enable();
        active = true;
        return true;
    }
    ~Entropy() {
        if (!active) return;
        bootloader_random_disable();
        adc_lock_release(ADC_UNIT_2);
        adc_lock_release(ADC_UNIT_1);
    }
};

struct Session {
    ChannelSettings settings;
    uint32_t version = 0;
    ChannelNetwork peer;
    Gb::EspDigestCrypto crypto;

    bool valid() const { return epoch.load() == version && enabled(); }

    bool connected() const {
        const auto& c = settings.config;
        const auto now = networkLease().read(c.sipIp, c.mediaIp, elapsedMs());
        return now.authorized && now.generation == peer.generation;
    }

    // Poll the network manager only on the owner task and outside CSI
    // transactions. Disconnect events revoke the ticket immediately.
    void refresh(FBNetworkManager& network) {
        auto& lease = networkLease();
        const auto ticket = lease.ticket();
        auto read = network.acquireWorkerBudgetBaselineRead();
        if (!read || !network.networkTransitionAvailable() || network.getNetworkType() != NetworkType::NET_WIFI ||
            !network.isNetworkConnected() || WiFi.status() != WL_CONNECTED) {
            lease.revoke();
            return;
        }
        auto numeric = [](const IPAddress& ip) {
            return uint32_t(ip[0]) << 24 | uint32_t(ip[1]) << 16 | uint32_t(ip[2]) << 8 | uint32_t(ip[3]);
        };
        lease.publish(ticket, numeric(WiFi.localIP()), numeric(WiFi.subnetMask()), elapsedMs());
    }

    void run(FBNetworkManager& network) {
        version = epoch.load();
        {
            std::unique_lock<std::recursive_mutex> gate(ConfigTransaction::mutex(), std::try_to_lock);
            if (!gate || !valid()) return;
            CameraSettingsStore store;
            if (!store.load(settings, false) || (settings.config.peripheralId[0] &&
                    strcmp(settings.config.peripheralId, "jc-camera"))) {
                setIdle("CAMERA_SETTINGS_UNAVAILABLE");
                dormant.store(version);
                return;
            }
        }
        const auto& cfg = settings.config;
        setIdle(nullptr, settings.revision);
        if (!cfg.video) {
            dormant.store(version);
            return;
        }
        Entropy entropy;
        if (!entropy.begin()) return setIdle("CAMERA_ENTROPY_BUSY", settings.revision);
        std::unique_ptr<JcGbMedia> media(new (std::nothrow) JcGbMedia(settings.revision));
        if (!media) return setIdle("CAMERA_MEMORY", settings.revision);
        uint64_t nextToken = uint64_t(esp_random()) << 32;
        uint64_t active = 0, token = 0;
        uint32_t lastNet = clockMs() - 500, lastReport = clockMs() - 500;
        uint32_t paused = 0, since = 0, backoff = 1000;
        std::unique_ptr<Endpoint> endpoint;
        const char* problem = nullptr;
        bool rejected = false;
        while (valid()) {
            const auto now = clockMs();
            if (uint32_t(now - lastNet) >= 400) {
                lastNet = now;
                refresh(network);
            }
            if (!endpoint && uint32_t(now - since) >= paused && !media->releasing()) {
                peer = networkLease().read(cfg.sipIp, cfg.mediaIp, elapsedMs());
                if (!peer.authorized) {
                    problem = "CAMERA_NETWORK";
                    paused = 1000;
                    since = now;
                } else {
                    Endpoint::Profile profile{};
                    if (!media->profile(cfg, peer, profile)) {
                        problem = "CAMERA_PROFILE";
                        rejected = true;
                        break;
                    }
                    endpoint.reset(new (std::nothrow) Endpoint(*media, profile));
                    if (!endpoint) { problem = "CAMERA_MEMORY"; break; }
                    endpoint->watchPeer(this, [](const void* ptr) {
                        const auto& self = *static_cast<const Session*>(ptr);
                        return self.valid() && self.connected();
                    });
                    if (!endpoint->start(now, peer.generation, cfg.lease, cfg.heartbeat, esp_random())) {
                        problem = "CAMERA_BIND_REJECTED";
                    } else problem = nullptr;
                }
            }

            bool stop = false;
            {
                std::lock_guard<std::mutex> guard(snapshotLock);
                stop = interrupted && token && current.session == token;
                interrupted = false;
            }
            if (stop) media->halt(now);
            media->tick(now);
            if (endpoint) {
                if (endpoint->running()) {
                    endpoint->poll(now, peer.generation, connected(), settings.password, esp_random(), crypto);
                    if (endpoint->streaming() && valid())
                        endpoint->pump(peer.generation, connected(), uint64_t(esp_timer_get_time()) * 9 / 100, clockMs);
                }
                rejected = endpoint->authenticationFailed();
                if (rejected || endpoint->exhausted() || !endpoint->running() || media->failed()) {
                    if (rejected) problem = "CAMERA_AUTH_REJECTED";
                    else if (media->failed()) problem = "CAMERA_CAPTURE_FAILED";
                    else if (!problem) problem = "CAMERA_NETWORK";
                    // Terminal failures use the same teardown as an operator stop.
                    if (rejected || media->failed()) break;
                    endpoint->stop(clockMs(), connected());
                    endpoint.reset();
                    since = clockMs();
                    paused = backoff;
                    if (backoff < 30000) backoff *= 2;
                }
            }
            const auto id = endpoint ? endpoint->session() : 0;
            const bool registered = endpoint && endpoint->registered(clockMs());
            if (registered) backoff = 1000;
            if (id != active || uint32_t(now - lastReport) >= 250) {
                if (id != active) {
                    active = id;
                    token = id ? ++nextToken : 0;
                }
                lastReport = now;
                const auto stack = uxTaskGetStackHighWaterMark(nullptr);
                std::lock_guard<std::mutex> guard(snapshotLock);
                current = {token, settings.revision, media->frames(), media->dropped(), uint32_t(stack),
                           registered, id != 0, endpoint && endpoint->catalogSent(), id && media->first(), media->releasing(), problem};
                lifecycle.store(current.releasing ? FeatureInstanceState::CleanupPending :
                                id ? FeatureInstanceState::Busy : FeatureInstanceState::Running);
            }
            vTaskDelay(pdMS_TO_TICKS(endpoint ? 10 : 100) + (pdMS_TO_TICKS(10) == 0));
        }

        lifecycle.store(FeatureInstanceState::CleanupPending);
        cleanup.store(true);
        if (endpoint) {
            // Only the registration teardown is allowed after intent changes.
            endpoint->watchPeer(this, [](const void* ctx) { return static_cast<const Session*>(ctx)->connected(); });
            const auto started = clockMs();
            if (endpoint->beginUnregister(started, connected())) {
                while (endpoint->pollUnregister(clockMs(), connected(), settings.password, crypto)
                       == Endpoint::Logout::Pending) {
                    media->tick(clockMs());
                    // Leave room for worker cleanup within shutdown()'s one-second budget.
                    if (closing.load() && uint32_t(clockMs() - started) >= 750) break;
                    vTaskDelay(pdMS_TO_TICKS(10) + (pdMS_TO_TICKS(10) == 0));
                }
            }
            endpoint.reset();
        }
        media->halt(clockMs());
        setIdle(problem, settings.revision);
        while (media->releasing()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            media->tick(clockMs());
        }
        cleanup.store(false);
        if (rejected) dormant.store(version);
    }
};

void worker(void* data) {
    {
        std::unique_ptr<Session> owner(new (std::nothrow) Session);
        if (owner) owner->run(*static_cast<FBNetworkManager*>(data));
        else setIdle("CAMERA_MEMORY");
    }
    networkLease().revoke();
    lifecycle.store(FeatureInstanceState::Stopped);
    running.store(false);
    vTaskDelete(nullptr);
}
}  // namespace

void settingsChanged(bool verified) {
    invalid.store(!verified);
    ++epoch;
}

void maintain(FBNetworkManager& network) {
    static const FeatureInstanceObserver observer{"jcGb", [](const void*) {
        return FeatureInstanceSnapshot::lifecycle(lifecycle.load());
    }, &lifecycle};
    static const bool observed = FeatureInstanceRegistry::instance().registerObserver(&observer);
    if (!observed || !enabled()) {
        dormant.store(0);
        return;
    }
    if (running.load() || dormant.load() == epoch.load()) return;
    static uint32_t lastStart = 0;
    const auto now = clockMs();
    if (lastStart && uint32_t(now - lastStart) < 5000) return;
    lastStart = now;
    if (heap_caps_get_free_size(internal) < stackBytes + 96 * KiB ||
        heap_caps_get_largest_free_block(internal) < stackBytes + 16 * KiB ||
        heap_caps_get_free_size(external) < 8 * 1024 * KiB ||
        heap_caps_get_largest_free_block(external) < 3 * 1024 * KiB) {
        return setIdle("CAMERA_MEMORY");
    }
    if (running.exchange(true)) return;
    lifecycle.store(FeatureInstanceState::Initialized);
    if (closing.load() || xTaskCreatePinnedToCore(worker, "jc_gb", stackBytes, &network,
                                                 tskIDLE_PRIORITY + 2, nullptr, 0) != pdPASS) {
        lifecycle.store(FeatureInstanceState::Stopped);
        running.store(false);
        setIdle("CAMERA_WORKER_BUDGET");
    }
}

bool shutdown() {
    closing.store(true);
    for (unsigned i = 0; running.load() && i < 50; ++i) vTaskDelay(pdMS_TO_TICKS(20));
    return !running.load();
}

bool requestStop(uint64_t session) {
    std::lock_guard<std::mutex> guard(snapshotLock);
    if (!session || session != current.session || !current.streaming || !running.load()) return false;
    interrupted = true;
    return true;
}

void status(JsonDocument& out) {
    Snapshot s;
    {
        std::lock_guard<std::mutex> guard(snapshotLock);
        s = current;
    }
    const bool requested = RuntimeFeatureManager::instance().isUserEnabled("jcGb");
    const bool active = enabled() && running.load() && !cleanup.load();
    out["requested"] = requested;
    out["available"] = !invalid.load();
    out["active"] = active;
    out["registered"] = active && s.registered;
    out["catalogSent"] = active && s.catalog;
    out["streaming"] = active && s.streaming;
    out["firstFrameSent"] = active && s.first;
    out["frames"] = s.frames;
    out["dropped"] = s.dropped;
    out["cameraStackFree"] = s.stack;
    out["freeInternal"] = heap_caps_get_free_size(internal);
    out["largest"] = heap_caps_get_largest_free_block(internal);
    out["psram"] = heap_caps_get_free_size(external);
    out["cleanupPending"] = s.releasing || cleanup.load() || (!active && running.load());
    char number[21];
    snprintf(number, sizeof(number), "%lu", static_cast<unsigned long>(s.revision));
    out["appliedRevision"] = number;
    if (active && s.streaming && s.session) {
        snprintf(number, sizeof(number), "%llu", static_cast<unsigned long long>(s.session));
        out["session"] = number;
    }
    out["reason"] = invalid.load() ? "CAMERA_READBACK" : s.reason;
}
}  // namespace FastBee::Camera::JcGb
#endif
