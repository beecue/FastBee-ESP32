#pragma once

#include "FeatureInstanceRegistry.h"
#include "MemoryBudget.h"
#include "camera/PsRtp.h"
#include "camera/Uplink.h"
#include "camera/CaptureHealth.h"
#include "camera/LocalPreview.h"

namespace FastBee::Camera {

// Watermarks for a measured transition, including the reserve for existing
// workloads. DMA and internal RAM can overlap, so check each independently.
struct Resources {
    uint32_t internal, largest, dmaBlock, psram, psramBlock, stack;
    bool meets(const Resources& floor) const {
        return floor.internal && floor.largest && floor.dmaBlock && floor.psram &&
               floor.psramBlock && floor.stack && internal >= floor.internal &&
               largest >= floor.largest && dmaBlock >= floor.dmaBlock &&
               psram >= floor.psram && psramBlock >= floor.psramBlock && stack >= floor.stack;
    }
};

enum class Stage : uint8_t { Capture, Detection, Encoder };
enum class FrameResult : uint8_t { Unavailable, Ready, Timeout, Invalid, EncoderError, DriverError };

struct AccessUnit {
    const uint8_t* data = nullptr;
    size_t bytes = 0;
};

struct FrameStep {
    FrameResult frame = FrameResult::Unavailable;
    bool offeredToMux = false;
    PsRtp::Result media = PsRtp::Result::Interrupted;
};

// One serialized owner per board. A driver must implement bounded start(stage),
// release(stage) and admit(stage, afterAllocation). A failed start can have
// partial allocations. release returns false while frames or DMA are outstanding.
template<class Driver, class Features>
class CameraService {
public:
    static CameraService& instance(Driver& driver, Features& features) {
        // Both references must have static lifetime, like the registered observer.
        static CameraService owner(driver, features);
        return owner;
    }

    bool observe() {
        static const FeatureInstanceObserver observer{"camera", [](const void* context) {
            auto& self = *static_cast<const CameraService*>(context);
            return FeatureInstanceSnapshot::lifecycle(self.state_.load(std::memory_order_acquire));
        }, this};
        observed_ = FeatureInstanceRegistry::instance().registerObserver(&observer);
        return observed_;
    }

    // A binding token is minted by the peripheral owner for a validated,
    // enabled instance. A stale callback must never change the current binding.
    bool bind(uint64_t revision) {
        if (!revision || revision <= revision_ || owned_ || session_ || !observed_ ||
            !driver_.verified(revision)) return false;
        revision_ = revision;
        bound_ = true;
        return true;
    }

    uint8_t takeHealthEvents() {
        const uint8_t pending = healthEvents_;
        healthEvents_ = 0;
        return pending;
    }

    void unbind(uint32_t now) {
        health_.standby();
        healthEvents_ = 0;
        bound_ = false;
        disable(now);
    }

#if FASTBEE_ENABLE_CAMERA_PERSON
    bool arm(uint64_t revision, uint32_t now) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        if (!ready(revision) || retiringDetector()) return false;
#else
        if (!ready(revision) || session_) return false;
#endif
        if (armed_) return true;
        if (!acquireCapture(now) || !acquire(Stage::Detection)) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            settle(now);
#else
            health_.abandonAttempt();
            disable(now);
#endif
            return false;
        }
        armed_ = true;
        publish();
        return true;
    }
#endif

#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    bool retiringDetector() const { return !armed_ && holds(Stage::Detection); }
    bool retiringEncoder() const { return !session_ && holds(Stage::Encoder); }
    void disarm(uint32_t now) {
        armed_ = false;
        settle(now);
    }
#endif

    uint64_t nextSessionId() const { return link_.nextId(); }
    bool available(uint64_t revision) const { return ready(revision); }

    // SIP standby owns a socket and endpoint even with no frames or DMA.
    void signalling(bool active) {
        signalling_ = active;
        publish();
    }

    Uplink::Result invite(uint64_t revision, uint64_t id, uint32_t now) {
        tick(now);
        if (!ready(revision)) return Uplink::Result::Rejected;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        if (retiringEncoder()) return Uplink::Result::Rejected;
#endif
        const auto result = link_.invite(id, now, session_ || admitted(Stage::Encoder, false));
        if (result == Uplink::Result::Accepted) session_ = id;
        return result;
    }

    bool answer(uint64_t id, uint32_t now) {
        return enabled() && link_.answer(id, now);
    }

    // The caller supplies a monotonic 90 kHz timestamp and schedules this
    // only on demand. Never let a stale task pull frames from a new session.
    template<class Clock, class Sink>
    FrameStep pump(uint64_t revision, uint64_t id, uint64_t pts, Clock clock, Sink&& sink) {
        const uint32_t now = clock();
        tick(now);
        if (!ready(revision)) return {};
        bool live = session_ && link_.canSend(session_, now);
        if (id != (live ? session_ : 0)) return {};
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        // A rejected consumer must not tear down an unrelated capture or
        // starve local frames while the peer is still waiting for ACK.
        if (armed_ && !admitted(Stage::Detection, true)) disarm(now);
        if (live && !admitted(Stage::Encoder, true)) {
            stop(id, now);
            live = false;
        }
        if (!live && !armed_) {
            if (!localPreview().wanted() || !ready(revision)) return {};
            if (!acquireCapture(now)) {
                settle(now);
                return {};
            }
            publish();
        }
        if (!admitted(Stage::Capture, true)) {
#else
        if (live && !admitted(Stage::Encoder, true)) {
            stop(id, now);
            return {};
        }
        if (!live && !armed_) return {};
        if (!admitted(armed_ ? Stage::Detection : Stage::Capture, true)) {
#endif
            disable(now);
            return {};
        }
        AccessUnit unit;
        FrameStep step;
        step.frame = driver_.next(live, armed_, pts, unit);
        const auto completed = clock();
        if (step.frame == FrameResult::DriverError) {
            record(health_.fail(attempt_));
            disable(completed);
        } else if (health_.current(attempt_) && (step.frame == FrameResult::Ready ||
                   step.frame == FrameResult::EncoderError)) {
            record(health_.frame(attempt_, completed));
        } else {
            record(health_.missed(attempt_, completed));
        }
        if (!health_.current(attempt_)) {
            if (step.frame != FrameResult::DriverError) disable(completed);
            return step;
        } else if (step.frame == FrameResult::EncoderError) {
            stop(id, clock());
        } else if (live && step.frame == FrameResult::Ready) {
            // The raw frame has already been returned. Only the encoded
            // buffer is borrowed during this synchronous, bounded write.
            step.offeredToMux = true;
            step.media = send(revision, id, unit.data, unit.bytes, pts, clock, sink);
        }
        return step;
    }

    bool ack(uint64_t id, uint32_t now, uint32_t ssrc, uint8_t payload,
             uint16_t sequence, uint32_t timestamp) {
        if (!enabled() || !link_.ack(id, now)) return false;
        if (!mux_.start(ssrc, payload, sequence, timestamp) ||
            !acquireCapture(now) || !acquire(Stage::Encoder)) {
#if !(FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM))
            if (!armed_) health_.abandonAttempt();
#endif
            stop(id, now);
            return false;
        }
        publish();
        return true;
    }

    template<class Clock, class Sink>
    PsRtp::Result send(uint64_t revision, uint64_t id, const uint8_t* frame,
                       size_t bytes, uint64_t pts, Clock clock, Sink&& sink) {
        if (!ready(revision) || !link_.canSend(id, clock())) return PsRtp::Result::Interrupted;
        return mux_.send(frame, bytes, pts, [&](const uint8_t* packet, size_t length) {
            return ready(revision) && link_.canSend(id, clock()) && sink(packet, length);
        });
    }

    bool cancel(uint64_t id, uint32_t now) {
        if (!link_.cancel(id, now)) return false;
        endSession(now);
        return true;
    }

    bool stop(uint64_t id, uint32_t now) {
        if (!link_.stop(id, now)) return false;
        endSession(now);
        return true;
    }

    void disable(uint32_t now) {
        armed_ = false;
        if (session_) link_.stop(session_, now);
        drain(now);
    }

    void tick(uint32_t now) {
        if (stuck_) return;
        if (!enabled()) {
            health_.standby();
            healthEvents_ = 0;
            if (session_ || owned_ || draining_) disable(now);
            return;
        }
        if (draining_) drain(now);
        else if (link_.tick(now) == Uplink::Phase::Draining) endSession(now);
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        else if (owned_) settle(now);
#endif
    }

    bool detecting() const { return armed_ && enabled(); }
    bool owns(uint64_t revision, uint64_t id) const {
        return id && id == session_ && ready(revision);
    }
    bool needsRestart() const { return stuck_; }

private:
    CameraService(Driver& driver, Features& features) : driver_(driver), features_(features) {}

    bool enabled() const {
        return observed_ && bound_ && !stuck_ && features_.shouldEnable("camera") &&
               driver_.verified(revision_);
    }
    bool ready(uint64_t revision) const {
        return revision == revision_ && !draining_ && enabled();
    }

    bool admitted(Stage stage, bool allocated) const {
        if (!driver_.admit(stage, allocated)) return false;
        const auto available = driver_.resources();
        // Keep the original internal 8-bit and TLS reserves in addition to
        // the measured limits of the selected profile and load combination.
        return available.meets(driver_.floor(stage, allocated)) &&
               MemoryBudget::hasWebStreamingHeadroom(available.internal, available.largest) &&
               (!features_.shouldEnable("mqtts") ||
                MemoryBudget::canAttemptMqtts(available.internal, available.largest,
                                              driver_.tlsUsesPsram()));
    }

    void record(CaptureHealth::Event event) {
        switch (event) {
            case CaptureHealth::Event::InitFailed: healthEvents_ |= 1U << 5; break;
            case CaptureHealth::Event::CaptureError: healthEvents_ |= 1U << 6; break;
            case CaptureHealth::Event::Recovered: healthEvents_ |= 1U << 7; break;
            case CaptureHealth::Event::None: break;
        }
    }

    bool acquireCapture(uint32_t now) {
        if (owned_ & (1U << static_cast<unsigned>(Stage::Capture))) return health_.current(attempt_);
        if (!enabled() || !admitted(Stage::Capture, false)) return false;
        // Candidate policy for M2: three seconds without valid frames, three
        // consecutive frames for recovery. Admission failures are not faults.
        attempt_ = health_.begin(now, 3000, 3);
        if (!attempt_) return false;
        owned_ |= 1U << static_cast<unsigned>(Stage::Capture);
        if (!driver_.start(Stage::Capture)) {
            record(health_.fail(attempt_));
            return false;
        }
        if (health_.initialized(attempt_, now) && enabled() && admitted(Stage::Capture, true)) return true;
        health_.abandonAttempt();
        return false;
    }

    bool acquire(Stage stage) {
        const unsigned bit = 1U << static_cast<unsigned>(stage);
        if (owned_ & bit) return true;
        if (!enabled() || !admitted(stage, false)) return false;
        owned_ |= bit;
        return driver_.start(stage) && enabled() && admitted(stage, true);
    }

    bool release(Stage stage) {
        const unsigned bit = 1U << static_cast<unsigned>(stage);
        if (!(owned_ & bit)) return true;
        if (!driver_.release(stage)) return false;
        if (stage == Stage::Capture && health_.current(attempt_)) health_.standby();
        owned_ &= ~bit;
        return true;
    }

    void endSession(uint32_t now) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        // Revoke the media ID immediately. A pending encoder release blocks
        // new invitations but cannot stop detection or the preview.
        mux_.stop();
        link_.released(session_);
        session_ = 0;
        settle(now);
#else
        drain(now);
#endif
    }

#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    bool holds(Stage stage) const { return owned_ & (1U << static_cast<unsigned>(stage)); }

    void settle(uint32_t now) {
        // Ownership bits outlive demand. Poll asynchronous releases from
        // the single owner until the driver confirms they are safe to reuse.
        if (!armed_) release(Stage::Detection);
        if (!session_) release(Stage::Encoder);
        if (!armed_ && !(session_ && holds(Stage::Encoder)) && holds(Stage::Capture) &&
            (!health_.current(attempt_) || !localPreview().wanted())) {
            if (!release(Stage::Capture)) {
                // A shared DMA release failure is not a per-consumer fault.
                disable(now);
                return;
            }
        }
        publish();
    }
#endif

    void drain(uint32_t now) {
        if (stuck_) return;
        mux_.stop();
        if (!draining_) {
            draining_ = true;
            since_ = now;
        }
        if (now - since_ >= 5000 || link_.tick(now) == Uplink::Phase::Stuck) {
            stuck_ = true;
        } else if (release(Stage::Encoder) &&
                   (armed_ || (release(Stage::Detection) && release(Stage::Capture)))) {
            if (session_) link_.released(session_);
            session_ = 0;
            draining_ = false;
        }
        publish();
    }

    void publish() {
        bool pending = draining_;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        pending |= retiringDetector() || retiringEncoder();
#endif
        state_.store(pending ? FeatureInstanceState::CleanupPending :
                     (owned_ || signalling_) ? FeatureInstanceState::Running : FeatureInstanceState::Stopped,
                     std::memory_order_release);
    }

    Driver& driver_;
    Features& features_;
    CaptureHealth health_;
    uint64_t attempt_ = 0;
    uint8_t healthEvents_ = 0;
    Uplink link_;
    PsRtp mux_;
    std::atomic<FeatureInstanceState> state_{FeatureInstanceState::Stopped};
    uint64_t revision_ = 0, session_ = 0;
    uint32_t since_ = 0;
    unsigned owned_ = 0;
    bool observed_ = false, bound_ = false, armed_ = false, draining_ = false, stuck_ = false;
    bool signalling_ = false;
};

}  // namespace FastBee::Camera
