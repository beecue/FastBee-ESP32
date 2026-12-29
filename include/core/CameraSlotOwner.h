#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "camera/Slot.h"
#include "core/CameraService.h"
#include "core/SensorConfigEpoch.h"

namespace FastBee::Camera {

// One static owner per CameraService. Channel supplies the existing
// configuration/rule reference check (false on uncertainty), a bounded
// poll(id, binding, now) returning ChannelStatus, and idempotent close(now)
// for the endpoint. Only tick may access the service or network. No callback
// may re-enter the peripheral manager. Place the owner in internal memory.
template<class Service, class Channel>
class CameraSlotOwner : public SlotOwner {
public:
    CameraSlotOwner(Service& service, Channel& channel) : service_(service), channel_(channel) {}

    bool pendingRestart() const { return stale_.load(std::memory_order_acquire); }

    bool eventBound(std::string_view peripheral) const override {
        // Frame capture can hold lock_ for the duration of inference. Only
        // attach/detach change id_ or retiring_, and take both locks in order.
        // Event dispatch still needs the live generation under lock_.
        Guard guard(bindingLock_);
        return guard && !retiring_ && id_[0] && peripheral == id_;
    }

    bool canExitWorker() const {
        Guard guard(lock_);
        return guard && !busy() && (retiring_ || !id_[0] || pendingRestart());
    }

    bool eventCurrent(const UartEventOrigin& origin, std::string_view peripheral = {}) const override {
        Guard guard(lock_);
        return guard && currentLocked(origin, peripheral);
    }

    void recordPublish(const UartEventOrigin& origin, bool success) override {
        Guard guard(lock_);
        if (!guard || !currentLocked(origin)) return;
        publishOrigin_ = origin;
        published_ = success;
    }

    bool attach(const char* id) override {
        Guard guard(lock_);
        if (!guard) return false;
        Guard binding(bindingLock_);
        if (!binding || retiring_ || !valid(id)) return false;
        if (id_[0]) return std::strcmp(id_, id) == 0;
        if (revision_ == UINT64_MAX) return false;
        std::memcpy(id_, id, std::strlen(id) + 1);
        ++revision_;
        resetStatus("CAMERA_BIND_PENDING");
        return true;
    }

    bool detach(const char* id) override {
        Guard guard(lock_);
        if (!guard) return false;
        Guard binding(bindingLock_);
        if (!binding || !valid(id)) return false;
        if (!id_[0]) return true;
        if (std::strcmp(id_, id)) return false;
        if (busy()) {
            // Keep the peripheral reserved until the worker has stopped the
            // endpoint and returned all buffers. A retry can then detach it.
            retiring_ = true;
            eventGeneration_ = 0;
            return false;
        }
        retiring_ = false;
        id_[0] = 0;
        resetStatus("CAMERA_UNBOUND");
        return true;
    }

    bool canRemove(const char* id) const override {
        Guard guard(lock_);
        return guard && valid(id) && (!id_[0] || std::strcmp(id_, id) == 0) &&
               !busy() && !writing_.load(std::memory_order_acquire) &&
               !stale_.load(std::memory_order_acquire) && channel_.canRemove(id);
    }

    bool snapshot(ChannelStatus& out) const override {
        Guard guard(lock_);
        if (!guard) return false;
        out = status_;
        if (currentLocked(publishOrigin_)) {
            out.publishSource = publishOrigin_.cameraSource;
            out.published = published_;
        }
        if (pendingRestart()) out.reason = "CAMERA_RESTART_REQUIRED";
        return true;
    }

    bool requestStop(uint64_t session) override {
        Guard guard(lock_);
        if (!guard || retiring_ || !session || stop_ || !status_.streaming || status_.session != session)
            return false;
        stop_ = session;
        return true;
    }

    bool beginSettingsWrite() override {
        Guard guard(lock_);
        if (!guard || retiring_ || busy() || writing_.load(std::memory_order_acquire)) return false;
        writing_.store(true, std::memory_order_release);
        eventGeneration_ = 0;
        return true;
    }

    void finishSettingsWrite(bool changed) override {
        // Even an unconfirmed commit may have reached flash. Do not reuse
        // the old account or destination until the new record is reloaded.
        if (changed) stale_.store(true, std::memory_order_release);
        writing_.store(false, std::memory_order_release);
    }

#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
    // Called only on the worker, under the same guard as polling and event routing.
    virtual bool applyStaged(uint32_t) { return false; }
#endif

    // Call on every owner cycle, even offline or after feature disable.
    // A failed try-lock defers work until the next cycle, never waits.
    using EventSink = void (*)(const char*, uint32_t, const UartEventOrigin&);
    bool tick(uint32_t now, EventSink sink = nullptr) {
        Guard guard(lock_);
        if (!guard) return false;
        if (writing_.load(std::memory_order_acquire)) return false;
        if (stale_.load(std::memory_order_acquire)) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            // An unconfirmed commit must retire any old authority even when
            // the original endpoint was live at the time of the save.
            if (observed_ && !stopped()) {
                channel_.close(now);
                service_.disable(now);
                service_.tick(now);
            }
#endif
            resetStatus("CAMERA_RESTART_REQUIRED");
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
            status_.active = observed_ && !stopped();
#endif
            return true;
        }
        if (!observed_) {
            if (!service_.observe()) {
                resetStatus("CAMERA_OBSERVER_UNAVAILABLE");
                return false;
            }
            observed_ = true;
        }
        if (bound_ && (retiring_ || !id_[0] || bound_ != revision_)) {
            channel_.close(now);
            service_.unbind(now);
            bound_ = 0;
        }
        service_.tick(now);
        if (retiring_) {
            resetStatus(service_.needsRestart() ? "CAMERA_RELEASE_STUCK" :
                        stopped() ? "CAMERA_DETACH_RETRY" : "CAMERA_CLEANUP_PENDING");
            status_.active = !stopped();
            return true;
        }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
        if (applyStaged(now)) {
            eventGeneration_ = 0;
            status_ = {};
        }
#endif
        if (!id_[0]) {
            resetStatus("CAMERA_UNBOUND");
            return true;
        }
        if (!bound_) {
            if (!service_.bind(revision_)) {
                resetStatus("CAMERA_BIND_REJECTED");
                return false;
            }
            bound_ = revision_;
        }
        if (stop_) {
            const uint64_t session = stop_;
            stop_ = 0;
            if (service_.owns(bound_, session)) service_.stop(session, now);
        }
        if (!service_.available(bound_)) {
            channel_.close(now);
            resetStatus(service_.needsRestart() ? "CAMERA_RELEASE_STUCK" :
                        stopped() ? "CAMERA_INACTIVE" : "CAMERA_CLEANUP_PENDING");
            status_.active = !stopped();
            return true;
        }
        const uint32_t epoch = SensorConfigEpoch::current();
        const auto previous = status_.eventRevision;
        const bool detecting = status_.detecting;
        const auto presence = status_.presence;
        const auto count = status_.count;
        const auto eventsSeen = status_.eventCount;
        const auto lastMask = status_.eventMask;
        status_ = channel_.poll(id_, bound_, now);
        if (status_.eventRevision && status_.eventRevision == previous) {
            status_.eventCount = eventsSeen;
            status_.eventMask = lastMask;
        }
        if (status_.eventRevision && status_.events) {
            status_.eventMask = status_.events;
            if (status_.eventCount < UINT32_MAX) ++status_.eventCount;
        }
        status_.detecting = service_.detecting();
        if (!status_.streaming || !service_.owns(bound_, status_.session)) {
            status_.streaming = false;
            status_.session = 0;
            status_.firstFrameSent = false;
        }
        status_.active = status_.active || status_.registered || status_.streaming ||
                         status_.detecting || !stopped();
        if (previous != status_.eventRevision || detecting != status_.detecting ||
            presence != status_.presence || count != status_.count || (status_.events & 0xe0))
            eventGeneration_ = 0;
        if (!eventGeneration_ && status_.eventRevision && sequence_ != UINT32_MAX) {
            eventGeneration_ = ++sequence_;
            sources_ = 0;
        }
        const uint8_t events = status_.events;
        sources_ |= events;
        status_.events = 0;
        if (sink && events && eventGeneration_ && eventPeripheral(id_)) {
            auto origin = UartEventOrigin::captured(epoch, eventGeneration_);
            const uint32_t count = status_.count;
            char peripheral[sizeof(id_)]{};
            std::memcpy(peripheral, id_, sizeof(peripheral));
            // Never hold the owner guard while acquiring rule/config locks.
            guard.release();
            for (unsigned i = 0; i < static_cast<unsigned>(Event::Invalid); ++i) {
                if (!(events & (1U << i))) continue;
                char eventId[EventIdBytes];
                origin.cameraSource = static_cast<uint8_t>(i + 1);
                if (makeEvent(eventId, peripheral, static_cast<Event>(i)) && eventCurrent(origin, peripheral))
                    sink(eventId, count, origin);
            }
        }
        return true;
    }

private:
    bool currentLocked(const UartEventOrigin& origin, std::string_view peripheral = {}) const {
        if (retiring_ || !origin.required || !origin.cameraSource || !eventGeneration_ ||
            !SensorConfigEpoch::matches(origin.configEpoch) ||
            origin.receiveGeneration != eventGeneration_ || !id_[0] || bound_ != revision_ ||
            (!peripheral.empty() && peripheral != id_)) return false;
        const auto event = static_cast<Event>(origin.cameraSource - 1);
        return eventSupported(event) && (sources_ & (1U << static_cast<unsigned>(event))) &&
               (event >= Event::InitFailed || status_.detecting) &&
               channel_.eventConfigCurrent(status_.eventRevision);
    }

    struct Guard {
        std::atomic_flag& flag;
        bool held;
        explicit Guard(std::atomic_flag& f) : flag(f), held(!f.test_and_set(std::memory_order_acquire)) {}
        ~Guard() { release(); }
        void release() {
            if (held) flag.clear(std::memory_order_release);
            held = false;
        }
        explicit operator bool() const { return held; }
    };

    static bool valid(const char* id) {
        if (!id || !*id) return false;
        for (size_t i = 1; i <= 64; ++i) if (!id[i]) return true;
        return false;
    }

    static bool stopped() {
        return FeatureInstanceRegistry::instance().observe("camera").state == FeatureInstanceState::Stopped;
    }

    bool busy() const { return status_.active || stop_ || (observed_ && !stopped()); }

    void resetStatus(const char* reason) {
        eventGeneration_ = 0;
        status_ = {};
        status_.reason = reason;
        stop_ = 0;
    }

    Service& service_;
    Channel& channel_;
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    mutable std::atomic_flag bindingLock_ = ATOMIC_FLAG_INIT;
    std::atomic<bool> writing_{false}, stale_{false};
    ChannelStatus status_{};
    char id_[65]{};
    uint64_t revision_ = 0, bound_ = 0, stop_ = 0;
    uint32_t sequence_ = 0, eventGeneration_ = 0;
    UartEventOrigin publishOrigin_{};
    uint8_t sources_ = 0;
    bool published_ = false;
    bool observed_ = false, retiring_ = false;
};

}  // namespace FastBee::Camera
#endif
