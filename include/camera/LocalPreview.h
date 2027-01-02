#pragma once

#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <atomic>
#include <memory>
#include <mutex>

namespace FastBee::Camera {

// A single consumer borrows an immutable PSRAM image. Neither the HTTP thread
// nor the sender ever sees a CSI buffer or waits for a camera operation.
class LocalPreview {
public:
    static constexpr size_t Bytes = 320 * 240 * 2;
    using Image = std::shared_ptr<uint8_t>;

    Image request() {
        Buffer frame;
        uint32_t epoch;
        {
            std::lock_guard<std::mutex> guard(lock_);
            const auto now = clock();
            if (now >= until_) {
                expire();
                // Only an outstanding allocation backoff carries into a new lease.
                limited_.store(now < retry_);
            } else if (ready_ && now - captured_ > 1100) {
                // Age applies to a pending frame, not empty storage returned by HTTP.
                buffer_.reset();
                ready_ = false;
            }
            until_ = now + 2500;
            if (!ready_) return {};
            ready_ = false;
            loaned_ = true;
            epoch = epoch_;
            frame = std::move(buffer_);
        }
        // Only the last HTTP reader can return the allocation. A returned
        // buffer has no publishable frame until a full downsample completes.
        return Image(frame.release(), [this, epoch](uint8_t* p) {
            Buffer returned(p);
            std::lock_guard<std::mutex> guard(lock_);
            if (epoch == epoch_ && clock() < until_) buffer_ = std::move(returned);
            else returned.reset();
            loaned_ = false;
        });
    }

    bool wanted() {
        std::lock_guard<std::mutex> guard(lock_);
        if (clock() < until_) return true;
        expire();
        return false;
    }

    void clear() {
        std::lock_guard<std::mutex> guard(lock_);
        expire();
        limited_.store(false);
    }

    bool limited() const { return limited_.load(); }

    // Called only by the owner after successful QBUF, before RGB conversion.
    void offer(const uint8_t* rgb, size_t bytes) {
        if (!rgb || bytes != 4 * Bytes) return;
        Buffer sample;
        uint32_t epoch;
        bool refresh;
        const auto now = clock();
        {
            std::lock_guard<std::mutex> guard(lock_);
            if (now >= until_ || now - captured_ < 500 || now < retry_ || loaned_) return;
            refresh = ready_;
            ready_ = false;
            sample = std::move(buffer_);
            epoch = epoch_;
        }
        if (!refresh) {
            // Recheck the original allocation gates even for returned storage.
            const bool room = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= 9U * 1024 * 1024 &&
                              heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= 5U * 1024 * 1024;
            if (room && !sample)
                sample.reset(static_cast<uint8_t*>(heap_caps_malloc(Bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            if (!room || !sample) {
                std::lock_guard<std::mutex> guard(lock_);
                if (epoch_ == epoch && clock() < until_) {
                    limited_.store(true);
                    retry_ = now + 1000;
                }
                return;
            }
        }
        auto* raw = sample.get();
        for (size_t y = 0; y < 240; ++y) {
            const auto* src = rgb + y * 2560;
            auto* dst = raw + y * 640;
            for (size_t x = 0; x < 320; ++x) {
                dst[2*x] = src[4*x];
                dst[2*x+1] = src[4*x+1];
            }
        }
        std::lock_guard<std::mutex> guard(lock_);
        if (epoch_ == epoch && clock() < until_) {
            captured_ = now;
            buffer_ = std::move(sample);
            ready_ = true;
            limited_.store(false);
        }
    }

private:
    struct Free {
        void operator()(uint8_t* p) const { heap_caps_free(p); }
    };
    using Buffer = std::unique_ptr<uint8_t, Free>;

    void expire() {
        if (until_) ++epoch_;
        until_ = 0;
        ready_ = false;
        buffer_.reset();
    }

    static int64_t clock() { return esp_timer_get_time() / 1000; }
    std::mutex lock_;
    bool ready_ = false, loaned_ = false;
    std::atomic<bool> limited_{false};
    int64_t retry_ = 0; // Keep the allocation backoff across rapid reentry.
    uint32_t epoch_ = 0;
    int64_t until_ = 0, captured_ = 0;
    Buffer buffer_;
};
// A namespace-scope RAII object adds a guarded constructor to every unit
// that includes Slot.h. Only the trial owner and its route need this object.
inline LocalPreview& localPreview() {
    static LocalPreview instance;
    return instance;
}

}  // namespace FastBee::Camera
#endif
