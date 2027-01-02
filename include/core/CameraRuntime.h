#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "core/CameraChannel.h"
#include "core/CameraSlotOwner.h"
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
#include <mutex>
#endif

namespace FastBee::Camera {

// Only the framework supervisor reads RuntimeFeatureManager. The camera task
// observes a bounded snapshot and expires it if the framework stops refreshing it.
template<class Platform>
class CameraContext {
public:
    CameraContext(Platform& port, const ChannelSettings& settings)
        : port_(port), settings_(settings) {}

    bool current(uint32_t revision) const { return loaded_ && settings_.revision == revision; }
    bool canRemove(const char* id) const { return port_.rulesAllowRemoval(id); }
    uint32_t clock() const { return uint32_t(port_.micros() / 1000); }
    ChannelNetwork snapshot() const {
        const auto& cfg = settings_.config;
        if (!cfg.video || !shouldEnable("camera") || !port_.entropyReady()) return {};
        return port_.network().read(cfg.sipIp, cfg.mediaIp, port_.micros() / 1000);
    }
    bool frameDue(uint64_t& pts) {
        const auto now = port_.micros();
        // Avoid catch-up bursts and keep a single monotonic 90 kHz epoch.
        if (now < due_) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        due_ = now + 100000;
#else
        due_ = now + 66667;
#endif
        pts = (now / 100) * 9 + (now % 100) * 9 / 100;
        return true;
    }
    Resources resources() const { return port_.resources(); }
    bool admit(size_t bytes, bool allocated) const {
        const auto r = resources();
        return r.meets(port_.terminalFloor(allocated)) &&
               (allocated || r.largest >= bytes) && reserves(r);
    }
    bool reserves(const Resources& r) const {
        return MemoryBudget::hasWebStreamingHeadroom(r.internal, r.largest) &&
               (!mqtts_.load() || MemoryBudget::canAttemptMqtts(r.internal, r.largest, port_.tlsUsesPsram()));
    }
    bool shouldEnable(const char* name) const {
        if (!std::strcmp(name, "mqtts")) return mqtts_.load();
        // Sample the deadline before the clock. A concurrent refresh between
        // the two loads must not look like a wrap of the monotonic counter.
        const uint32_t refreshed = refreshed_.load();
        return !std::strcmp(name, "camera") && enabled_.load() && !retired_.load() &&
               gate_.load() == Gate::Follow && !cancel_.load() &&
               uint32_t(clock() - refreshed) < 1500;
    }
    void holdForDisable(bool requested) {
        gate_.store(requested ? Gate::DisablePending : Gate::Disabled);
        cancel_.store(true);
    }
    bool unsavedDisable() const { return gate_.load() == Gate::DisablePending; }
    void featureSaved(bool enabled) { gate_.store(enabled ? Gate::Follow : Gate::Disabled); }
    void supervise(bool enabled, bool mqtts, bool running) {
        // A fast off/on sequence cannot revive the session being drained.
        if (!running) cancel_.store(false);
        else if (!enabled) cancel_.store(true);
        refresh(enabled, mqtts);
    }
    void refresh(bool enabled, bool mqtts) {
        mqtts_.store(mqtts);
        enabled_.store(enabled);
        refreshed_.store(clock());
    }
    void retire() { retired_.store(true); }
    bool retired() const { return retired_.load(); }
    bool loaded_ = false; // published once at boot, before any task can start
#if FASTBEE_ENABLE_CAMERA_PERSON
    uint8_t person(uint64_t token, ChannelStatus& status) {
        return port_.person(token, status);
    }
#endif

private:
    Platform& port_;
    const ChannelSettings& settings_;
    enum class Gate : uint8_t { Follow, DisablePending, Disabled };
    std::atomic<Gate> gate_{Gate::Follow};
    std::atomic<bool> enabled_{false}, mqtts_{true}, retired_{false}, cancel_{false};
    std::atomic<uint32_t> refreshed_{0};
    uint64_t due_ = 0;
};

// The worker may be inside a frame read or inference when HTTP asks for
// status. Never block HTTP or take an action from a previous observation.
class CameraReadback {
public:
    void publish(const ChannelStatus& value, uint64_t now) {
        if (busy_.test_and_set(std::memory_order_acquire)) return;
        status_ = value;
        sampled_ = now;
        busy_.clear(std::memory_order_release);
    }
    bool read(ChannelStatus& value, uint64_t now, uint32_t& ageMs) const {
        if (busy_.test_and_set(std::memory_order_acquire)) return false;
        const bool valid = status_.active && now >= sampled_ && now - sampled_ < 500;
        if (valid) {
            value = status_;
            ageMs = uint32_t(now - sampled_);
        }
        busy_.clear(std::memory_order_release);
        return valid;
    }
private:
    mutable std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
    ChannelStatus status_{};
    uint64_t sampled_ = 0;
};

// One static composition per board. A worker is created only for a current,
// enabled binding with a channel demand. All blocking driver calls stay out
// of the framework and HTTP tasks. A worker always drains its own resources.
template<class Driver, class Platform, class Crypto, class Socket = Gb::Udp>
class CameraRuntime {
    using Context = CameraContext<Platform>;
    using Service = CameraService<Driver, Context>;
    using Channel = CameraChannel<Service, Context, Crypto, Socket>;
    using Base = CameraSlotOwner<Service, Channel>;

    class Owner final : public Base {
    public:
        explicit Owner(CameraRuntime& app) : Base(app.service_, app.channel_), app_(app) {}
        void boot() override {
            auto& a = app_;
            if (a.booted_) return;
            a.booted_ = true;
            a.context_.loaded_ = a.port_.load(a.settings_) && a.service_.observe();
        }
        bool supportsConcurrent() const override {
#if FASTBEE_ENABLE_CAMERA_PERSON
            return app_.port_.supportsConcurrent();
#else
            return false;
#endif
        }
        bool needsSta() const override {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            std::lock_guard<std::mutex> guard(app_.settingsLock_);
#endif
            return app_.context_.loaded_ && app_.settings_.config.video && !this->pendingRestart();
        }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
        // All writers hold ConfigTransaction. Keep a single verified draft,
        // owned by the worker until the old endpoint has released its views.
        bool canStage(const ChannelSettings& old, const ChannelSettings& draft) const override {
            auto& a = app_;
            std::lock_guard<std::mutex> guard(a.settingsLock_);
            return supportsConcurrent() && !a.staged_ && !a.context_.retired() && !a.stuck_.load() &&
                   a.context_.loaded_ && !this->pendingRestart() && old.revision &&
                   old.revision == a.settings_.revision && this->eventBound(draft.config.peripheralId) &&
                   !std::strcmp(a.settings_.config.peripheralId, draft.config.peripheralId);
        }
        uint32_t appliedRevision() const override {
            std::lock_guard<std::mutex> guard(app_.settingsLock_);
            return app_.settings_.revision;
        }
        void stageVerified(std::unique_ptr<ChannelSettings> next) override {
            std::lock_guard<std::mutex> guard(app_.settingsLock_);
            app_.staged_ = std::move(next);
            app_.pending_.store(true);
        }
        bool applyStaged(uint32_t now) override {
            auto& a = app_;
            if (!a.pending_.load()) return false;
            // The sole consumer reads the immutable draft after acquire.
            // Keep it published during cleanup so a second save cannot race.
            const auto& old = a.settings_.config;
            const auto& next = a.staged_->config;
            const bool video = old.video != next.video || !old.sameAccount(next) ||
                std::strcmp(old.name, next.name) || std::strcmp(old.channel, next.channel) ||
                std::strcmp(old.mediaIp, next.mediaIp) || old.sipPort != next.sipPort ||
                old.rtpPort != next.rtpPort || old.firstMediaPort != next.firstMediaPort ||
                old.lastMediaPort != next.lastMediaPort || old.lease != next.lease ||
                old.heartbeat != next.heartbeat || std::strcmp(a.settings_.password, a.staged_->password);
            const bool person = old.person != next.person || old.hours != next.hours || old.threshold != next.threshold;
            a.channel_.reconfigure(now, video, person);
            if (person) a.port_.requestPersonReset();
            if (old.video != next.video) a.port_.updateVideo(next.video);
            {
                std::lock_guard<std::mutex> guard(a.settingsLock_);
                a.settings_ = *a.staged_;
                a.staged_.reset();
                a.pending_.store(false);
            }
            return true;
        }
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        bool canPreview() const override {
            auto& a = app_;
#if FASTBEE_ENABLE_CAMERA_PERSON
            std::lock_guard<std::mutex> guard(a.settingsLock_);
#endif
            const auto& cfg = a.settings_.config;
            return a.context_.loaded_ && a.settings_.revision && !this->pendingRestart() &&
                   !a.stuck_.load() && a.context_.shouldEnable("camera") &&
                   this->eventBound(cfg.peripheralId) && !cfg.validate(FASTBEE_ENABLE_CAMERA_PERSON) &&
                   !a.settings_.modeError(supportsConcurrent());
        }
#endif
        void supervise(bool enabled, bool mqtts) override {
            auto& a = app_;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
            const auto stamp = a.context_.clock();
            const uint32_t gap = stamp - a.lastSupervised_;
            if (enabled && a.wasEnabled_ && gap > a.maxSupervisorMs_.load())
                a.maxSupervisorMs_.store(gap);
            a.wasEnabled_ = enabled;
            a.lastSupervised_ = stamp;
#endif
            a.context_.supervise(enabled, mqtts, a.running_.load());
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            if (!enabled) localPreview().clear();
            const bool wantsPreview = localPreview().wanted();
#else
            constexpr bool wantsPreview = false;
#endif
            if (a.running_.load() || a.stuck_.load() || !a.context_.shouldEnable("camera") ||
                !a.context_.loaded_ || this->pendingRestart()) return;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            std::unique_lock<std::mutex> guard(a.settingsLock_);
            const bool staged = bool(a.staged_);
#else
            constexpr bool staged = false;
#endif
            const auto& cfg = a.settings_.config;
            if (a.settings_.modeError(supportsConcurrent())) return;
            if (!a.settings_.revision || !(cfg.video || cfg.person || wantsPreview || staged) ||
                cfg.validate(FASTBEE_ENABLE_CAMERA_PERSON) || !this->eventBound(cfg.peripheralId)) return;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            guard.unlock();
#endif
            const auto now = a.context_.clock();
            if (a.reason_.load() && now - a.attempt_ < 30000) return;
            a.attempt_ = now;
            const auto r = a.context_.resources();
            if (!a.context_.reserves(r) || !a.port_.workerAllowed(r)) {
                a.reason_.store("CAMERA_WORKER_BUDGET");
                return;
            }
            bool expected = false;
            if (!a.running_.compare_exchange_strong(expected, true)) return;
            if (!a.context_.shouldEnable("camera")) {
                a.running_.store(false);
                return;
            }
            a.reason_.store(nullptr);
            if (!a.port_.launch(&CameraRuntime::work, &a)) {
                a.reason_.store("CAMERA_WORKER_UNAVAILABLE");
                a.running_.store(false);
            }
        }
        void holdForDisable(bool requested) override {
#if FASTBEE_ENABLE_CAMERA_PERSON
            if (requested) app_.disarm_.store(true);
#endif
            app_.context_.holdForDisable(requested);
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            localPreview().clear();
#endif
        }
        void featureSaved(bool enabled) override { app_.context_.featureSaved(enabled); }
        bool disableComplete() const override { return !app_.running_.load() && !app_.stuck_.load(); }
        bool releaseStuck() const override { return app_.stuck_.load(); }
        bool shutdown() override {
            app_.context_.retire();
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            localPreview().clear();
#endif
            return disableComplete();
        }
        bool beginSettingsWrite() override {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            if (app_.pending_.load()) return false;
#endif
            return !app_.context_.retired() && Base::beginSettingsWrite();
        }
        bool snapshot(ChannelStatus& out) const override {
            if (!Base::snapshot(out)) return false;
            return sanitize(out);
        }
        bool diagnostics(ChannelStatus& out, uint32_t& ageMs) const override {
            ageMs = 0;
            if (snapshot(out)) return true;
            if (!app_.running_.load() || this->pendingRestart() || app_.stuck_.load() ||
                !app_.context_.shouldEnable("camera") ||
                !app_.readback_.read(out, app_.port_.micros() / 1000, ageMs)) return false;
            return sanitize(out);
        }
        bool sanitize(ChannelStatus& out) const {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            std::lock_guard<std::mutex> guard(app_.settingsLock_);
            if (out.eventRevision && out.eventRevision != app_.settings_.revision) return false;
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL
            out.maxSupervisorMs = app_.maxSupervisorMs_.load();
            out.workerStarts = app_.workerStarts_.load();
            out.cameraStackFree = app_.stackFree_.load();
            out.cameraDmaBlock = app_.dmaBlock_.load();
#endif
            const bool enabled = app_.context_.shouldEnable("camera");
            if (app_.settings_.config.video) {
                const auto net = app_.context_.snapshot();
                out.networkStale = !net.authorized || !net.generation || net.generation != out.networkGeneration;
                if (out.networkStale) {
                    out.registered = out.streaming = out.catalogSent = out.firstFrameSent = false;
                    out.session = 0;
                }
            }
            if (!enabled) {
                out.detecting = false;
                out.publishSource = 0;
            }
            const auto now = app_.port_.micros() / 1000;
            if (!out.detecting || now >= out.presenceValidUntil) {
                out.presence = -1;
                out.presenceSeconds = 0;
                out.presenceValidUntil = 0;
            }
            if (out.countValidUntil && now >= out.countValidUntil) {
                out.count = 0;
                out.remaining = 0;
            }
            if (app_.stuck_.load()) out.reason = "CAMERA_RELEASE_STUCK";
            else if (app_.context_.unsavedDisable()) out.reason = "CAMERA_DISABLE_NOT_SAVED";
            else if (!app_.context_.loaded_) out.reason = "CAMERA_SETTINGS_UNAVAILABLE";
            else if (!this->pendingRestart()) {
                if (const char* issue = app_.settings_.modeError(supportsConcurrent())) out.reason = issue;
                else if (const char* reason = app_.reason_.load()) out.reason = reason;
            }
            return true;
        }
        bool requestStop(uint64_t session) override {
            ChannelStatus status;
            return snapshot(status) && status.streaming && status.session == session && Base::requestStop(session);
        }
        bool eventCurrent(const UartEventOrigin& origin, std::string_view id = {}) const override {
            if (!app_.context_.shouldEnable("camera") || !Base::eventCurrent(origin, id)) return false;
            if (origin.cameraSource > static_cast<unsigned>(Event::InitFailed)) return true;
            ChannelStatus status;
            return snapshot(status) && status.presence >= 0 &&
                   (origin.cameraSource != static_cast<unsigned>(Event::CountReached) + 1 || status.count) &&
                   Base::eventCurrent(origin, id);
        }
    private:
        CameraRuntime& app_;
    };

public:
    CameraRuntime(Driver& driver, Platform& port, Crypto& crypto)
        : port_(port), context_(port, settings_), service_(Service::instance(driver, context_)),
          channel_(service_, context_, crypto, settings_), owner_(*this) {}
    SlotOwner& owner() { return owner_; }

private:
    static void work(void* ptr) {
        auto& a = *static_cast<CameraRuntime*>(ptr);
        const auto available = a.context_.resources();
        if (!a.context_.reserves(available) || !a.port_.workerReady(available)) {
            a.reason_.store("CAMERA_WORKER_BUDGET");
            a.running_.store(false);
            return;
        }
#if FASTBEE_ENABLE_CAMERA_PERSON
        // A disable while idle has no worker to consume it until the next start.
        if (a.disarm_.exchange(false)) a.port_.resetPerson();
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        if (a.workerStarts_.load() != UINT32_MAX) ++a.workerStarts_;
        auto sampledAt = a.context_.clock() - 1000U;
#if FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
        uint32_t entropyCheck = a.context_.clock();
#endif
#endif
        for (;;) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL
            const uint32_t stamp = a.context_.clock();
#if FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            if (a.settings_.config.video && !a.port_.entropyReady() && stamp - entropyCheck >= 30000 &&
                !a.owner_.pendingRestart() && a.context_.shouldEnable("camera")) {
                entropyCheck = stamp;
                a.port_.updateVideo(true);
            }
#endif
            if (stamp - sampledAt >= 1000) {
                const auto r = a.context_.resources();
                a.stackFree_.store(r.stack);
                a.dmaBlock_.store(r.dmaBlock);
                sampledAt = stamp;
            }
#endif
            const bool ticked = a.owner_.tick(a.context_.clock(), a.port_.sink());
            if (a.service_.needsRestart()) {
                a.stuck_.store(true);
                a.reason_.store("CAMERA_RELEASE_STUCK");
                break;
            }
            ChannelStatus status;
            const bool sampled = a.owner_.snapshot(status);
            if (sampled) a.readback_.publish(status, a.port_.micros() / 1000);
            if (sampled && !status.active) {
                if (!ticked && status.reason && !std::strcmp(status.reason, "CAMERA_BIND_REJECTED")) {
                    a.reason_.store(status.reason);
                    break;
                }
                const bool unbound = a.owner_.canExitWorker();
                bool done = !a.context_.shouldEnable("camera") || unbound;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
                const auto& cfg = a.settings_.config;
                done |= !cfg.person && !cfg.video && !localPreview().wanted();
                if (done) localPreview().clear();
#endif
                if (done) {
                    a.channel_.endWorker();
#if FASTBEE_ENABLE_CAMERA_PERSON
                    // Preserve the current period across supervisor or resource outages.
                    if (a.disarm_.exchange(false) || unbound) a.port_.resetPerson();
#endif
                    break;
                }
            }
            a.port_.yieldWorker();
        }
        a.running_.store(false);
    }

    Platform& port_;
    ChannelSettings settings_{};
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
    std::mutex settingsLock_;
    std::unique_ptr<ChannelSettings> staged_;
    std::atomic<bool> pending_{false};
#endif
    Context context_;
    Service& service_;
    Channel channel_;
    Owner owner_;
    CameraReadback readback_;
    std::atomic<bool> running_{false}, stuck_{false};
#if FASTBEE_ENABLE_CAMERA_PERSON
    std::atomic<bool> disarm_{false};
#endif
    std::atomic<const char*> reason_{nullptr};
    bool booted_ = false;
    uint32_t attempt_ = 0;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    // Single supervisor writer. These counters never grant resource admission.
    uint32_t lastSupervised_ = 0;
    bool wasEnabled_ = false;
    std::atomic<uint32_t> maxSupervisorMs_{0}, workerStarts_{0}, stackFree_{0}, dmaBlock_{0};
#endif
};

}  // namespace FastBee::Camera
#endif
