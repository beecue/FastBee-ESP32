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
        std::lock_guard<std::mutex> guard(lock_);
        const auto now = clock();
        if (now >= until_ || now - captured_ > 1100) image_.reset();
        until_ = now + 2500;
        return std::move(image_);
    }

    bool wanted() {
        std::lock_guard<std::mutex> guard(lock_);
        if (clock() < until_) return true;
        image_.reset();
        return false;
    }

    void clear() {
        std::lock_guard<std::mutex> guard(lock_);
        until_ = 0;
        ++epoch_;
        limited_.store(false);
        image_.reset();
    }

    bool limited() const { return limited_.load(); }

    // Called only by the owner after successful QBUF, before RGB conversion.
    void offer(const uint8_t* rgb, size_t bytes) {
        if (!rgb || bytes != 4 * Bytes) return;
        Image sample;
        uint32_t epoch;
        const auto now = clock();
        {
            std::lock_guard<std::mutex> guard(lock_);
            if (now >= until_ || now - captured_ < 500 || now < retry_) return;
            // request() moves the only queued reference to HTTP. While a
            // sender holds it, neither overwrite it nor allocate a second one.
            // Otherwise refresh the queued frame before a slow poll can find
            // it stale. The resize stays outside the lock.
            if (held_.load() && !image_) return;
            sample = std::move(image_);
            epoch = epoch_;
        }
        if (!sample) {
            const bool room = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= 9U * 1024 * 1024 &&
                              heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= 5U * 1024 * 1024;
            auto* memory = room ? static_cast<uint8_t*>(heap_caps_malloc(Bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
            if (!memory) {
                limited_.store(true);
                retry_ = now + 1000;
                return;
            }
            limited_.store(false);
            held_.store(true);
            sample.reset(memory, [this](uint8_t* p) {
                heap_caps_free(p);
                held_.store(false);
            });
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
            image_ = std::move(sample);
        }
    }

private:
    static int64_t clock() { return esp_timer_get_time() / 1000; }
    std::mutex lock_;
    std::atomic<bool> held_{false};
    std::atomic<bool> limited_{false};
    int64_t retry_ = 0; // written only by the capture worker
    uint32_t epoch_ = 0;
    int64_t until_ = 0, captured_ = 0;
    Image image_;
};
// A namespace-scope RAII object adds a guarded constructor to every unit
// that includes Slot.h. Only the trial owner and its route need this object.
inline LocalPreview& localPreview() {
    static LocalPreview instance;
    return instance;
}

}  // namespace FastBee::Camera
#endif
