#pragma once

#if FASTBEE_ENABLE_CAMERA_PERSON
#include "camera/Presence.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(CONFIG_PEDESTRIAN_DETECT_PICO_S8_V1) && CONFIG_PEDESTRIAN_DETECT_PICO_S8_V1
#include <pedestrian_detect.hpp>
#endif

namespace FastBee::Camera::P4 {

// The camera owner alone updates presence and the latest pending sample.
// Hand over a separate buffer for asynchronous inference after returning the
// CSI frame. Both clocks use the monotonic capture epoch, including on misses.
class PersonDetector {
public:
    static constexpr unsigned Side = 224;
    static constexpr size_t Bytes = Side * Side * 2;
    static constexpr uint64_t MinIntervalMs = 500; // At most two samples/sec.
    static constexpr unsigned Width = 640, Height = 480;
    enum class Fault : uint8_t { None, Model, Timeout };
    struct Result {
        bool valid = false;
        uint8_t events = 0;
        Fault fault = Fault::None; // This attempt only. No frame is not an error.
    };

    PersonDetector() = default;
    PersonDetector(const PersonDetector&) = delete;
    PersonDetector& operator=(const PersonDetector&) = delete;

    bool start(uint64_t revision, uint8_t* buffer, size_t bytes, uint32_t hours,
               uint32_t threshold, uint32_t staleMs, bool concurrentVerified = false) {
        if (sample_ || !revision || !buffer || (reinterpret_cast<uintptr_t>(buffer) & 63) ||
            bytes != Bytes || staleMs <= MinIntervalMs ||
            !presence_.configure(hours, threshold, staleMs)) return false;
        if (revision_ != revision) {
            presence_.disarm();
            fault_ = Fault::None;
        }
        sample_ = buffer;
        revision_ = revision;
        staleMs_ = staleMs;
        concurrent_ = concurrentVerified;
        presence_.arm();
        return true;
    }

    bool canStream() const { return !sample_ || concurrent_; }
    bool active() const { return sample_ != nullptr; }
    const Presence& presence() const { return presence_; }
    // Keep one diagnostic between samples so a faster status poll cannot hide it.
    const char* faultReason() const {
        if (fault_ == Fault::Model) return "CAMERA_PERSON_MODEL_ERROR";
        if (fault_ == Fault::Timeout) return "CAMERA_PERSON_TIMEOUT";
        return nullptr;
    }

    // RGB565LE is also an ESP-DL input type. Use pixel centers and sample
    // the complete frame, with no full-size RGB888 copy or frame queue.
    bool offer(const uint8_t* frame, size_t bytes, uint64_t pts90k) noexcept {
        if (!sample_ || !frame || bytes != Width * Height * 2 || running_) return false;
        const auto src = reinterpret_cast<uintptr_t>(frame), dst = reinterpret_cast<uintptr_t>(sample_);
        if (src < dst ? dst - src < bytes : src - dst < Bytes) return false;
        const auto now = pts90k / 90;
        if (sampled_ && (now <= captured_ || now - captured_ < MinIntervalMs)) return false;
        for (unsigned y = 0; y < Side; ++y) {
            const auto* row = frame + ((2 * y + 1) * Height / (2 * Side)) * Width * 2;
            auto* out = sample_ + y * Side * 2;
            for (unsigned x = 0; x < Side; ++x) {
                const auto offset = ((2 * x + 1) * Width / (2 * Side)) * 2;
                out[x * 2] = row[offset];
                out[x * 2 + 1] = row[offset + 1];
            }
        }
        captured_ = now;
        pending_ = sampled_ = true;
        return true;
    }

    void discard() { pending_ = false; }

    void tick(uint64_t now) {
        if (pending_ && (now < captured_ || now - captured_ >= staleMs_)) {
            discard();
            fail(Fault::Timeout, now);
        } else presence_.tick(now);
    }

    template<class Infer, class Clock>
    Result process(uint64_t revision, Infer&& infer, Clock clock) {
        if (running_ || !sample_ || revision != revision_) return {};
        const uint64_t start = clock();
        if (!pending_) {
            tick(start);
            return {};
        }
        discard();
        if (start < captured_ || start - captured_ >= staleMs_) return fail(Fault::Timeout, start);
        running_ = true;
        bool occupied = false;
        const bool valid = infer(sample_, occupied);
        running_ = false;
        return complete(captured_, start, clock(), valid, occupied);
    }

#if FASTBEE_HIWONDER_CAMERA_TRIAL
    struct Job {
        uint8_t* pixels = nullptr;
        uint64_t captured = 0, started = 0;
        uint32_t durationUs = 0;
        bool valid = false, occupied = false;
    };
    bool pending() const { return pending_; }

    // One slot in flight and one latest slot, never a queue of old frames.
    // Only the camera owner calls submit and collect. No pixel copy on swap.
    bool submit(Job& job, uint64_t now) {
        tick(now);
        if (!pending_ || !job.pixels || running_) return false;
        uint8_t* spare = job.pixels;
        job.pixels = sample_;
        job.captured = captured_;
        sample_ = spare;
        discard();
        return true;
    }
    Result collect(const Job& job, uint64_t now) {
        return complete(job.captured, job.started, now, job.valid, job.occupied);
    }
#endif

    // A transient capture/budget failure drops the frame and the presence
    // baseline, but is not a user disarm. Do not count another entry on retry.
    bool stop(bool preservePeriod = false) {
        if (running_) return false;
        if (sample_) {
            volatile uint8_t* p = sample_;
            for (size_t i = 0; i < Bytes; ++i) p[i] = 0;
        }
        sample_ = nullptr;
        pending_ = sampled_ = concurrent_ = false;
        if (preservePeriod) presence_.invalidate();
        else {
            presence_.disarm();
            fault_ = Fault::None;
        }
        return true;
    }

private:
    Result complete(uint64_t captured, uint64_t start, uint64_t now, bool valid, bool occupied) {
        if (start < captured || now < start || now - captured >= staleMs_) return fail(Fault::Timeout, now);
        if (!valid) return fail(Fault::Model, now);
        fault_ = Fault::None;
        // Classify entry in the period of capture, even when inference
        // straddles the deadline. Never dispatch an expired threshold.
        auto events = presence_.sample(captured, occupied);
        presence_.tick(now);
        if (!presence_.count()) events &= ~Presence::CountReached;
        return {true, events};
    }
    Result fail(Fault reason, uint64_t now) {
        // A failed inference may already have a newer, valid sample waiting.
        fault_ = reason;
        presence_.invalidate();
        presence_.tick(now);
        return {false, 0, reason};
    }

    Presence presence_;
    Fault fault_ = Fault::None;
    uint8_t* sample_ = nullptr;
    uint64_t revision_ = 0, captured_ = 0;
    uint32_t staleMs_ = 0;
    bool pending_ = false, sampled_ = false, running_ = false, concurrent_ = false;
};

// An empty list is meaningful only when both health checks succeed.
template<class Infer, class Health>
bool checkPedestrianResult(Infer infer, bool& occupied, Health healthy) {
    if (!healthy()) return false;
    const auto& results = infer();
    if (!healthy()) return false;
    occupied = !results.empty();
    return true;
}

#if defined(CONFIG_PEDESTRIAN_DETECT_PICO_S8_V1) && CONFIG_PEDESTRIAN_DETECT_PICO_S8_V1
// espressif/pedestrian_detect 0.3.3, esp-dl 3.3.14. The board owner must
// preload PICO_S8_V1 and provide the model health check.
template<class Health>
bool inferPedestrian(PedestrianDetect& model, uint8_t* sample, bool& occupied, Health healthy) {
    if (!sample) return false;
    dl::image::img_t image{};
    image.data = sample;
    image.width = image.height = PersonDetector::Side;
    image.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE;
    return checkPedestrianResult([&]() -> decltype(auto) { return model.run(image); }, occupied, healthy);
}
#endif

}  // namespace FastBee::Camera::P4
#endif
