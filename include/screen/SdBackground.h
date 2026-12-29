#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_SD_BACKGROUND
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "peripherals/SDCardManager.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>

namespace FastBee::Screen {

// One screen owner, one reusable reader. No pointer to the renderer, display
// or its stack escapes to the reader. It never calls update/paint/status.
class SdBackground {
    static constexpr uint32_t stackBytes = 8192U, loadMs = 30000U, busyMs = 2000U, refreshMs = 3000U;
    struct Reader {
        TaskHandle_t task = nullptr; // screen thread only
        SdMedia::Source binding{SdMedia::Kind::Background};
        uint16_t width = 0, height = 0;
        std::atomic<bool> cancel{false}, completed{false}, probe{false}, contended{false};
        std::atomic<uint8_t*> published{nullptr};
        std::atomic<size_t> allocated{0};
        const char* error = nullptr; // protected by completed
    };
    static Reader& slot() {
        static Reader reader;
        return reader;
    }
public:
    SdBackground() = default;
    SdBackground(const SdBackground&) = delete;
    SdBackground& operator=(const SdBackground&) = delete;
    ~SdBackground() { reset(); }
    static const char* status() { return state_.load(); }
    // The configuration owner can withdraw an admission even if it is
    // re-enabled before the screen polls again. Never touch UI-owned memory.
    static void requestStop() { revoked_.store(true); }
    size_t bytes() const { return slot().allocated.load(); }

    // Same cooperative reaping rule as LogRouteHandler. Keep the slot reserved
    // until all I/O and destructors are done AND the task suspended itself.
    // Only the screen thread calls this function. Never kill a running task.
    static bool drained() {
        auto& job = slot();
        if (!job.task) return true;
        if (!job.cancel.load() || !job.completed.load() || eTaskGetState(job.task) != eSuspended)
            return false;
        vTaskDelete(job.task);
        job.task = nullptr;
        if (auto* late = job.published.exchange(nullptr)) heap_caps_free(late);
        job.allocated.store(0);
        if (!strcmp(state_.load(), "cleanup_pending")) state_.store("idle");
        return true;
    }

    void reset() { retire(nullptr); }

    bool poll(uint32_t now, uint16_t width, uint16_t height, bool sleeping) {
        if (revoked_.load()) {
            const bool redraw = retire(nullptr);
            revoked_.store(false); // cancel remains set through the last I/O and reap
            return redraw;
        }
        if (!RuntimeFeatureManager::instance().shouldEnable("sdBackground")) return retire(nullptr);
        if (!active_) {
            if (!drained()) return false;
            if (failure_) { state_.store(failure_); return false; }
            if (sleeping) return retire(nullptr);
            if (deferred_ && now - busyAt_ >= busyMs) return retire("SD_BACKGROUND_BUSY");
            if (!deferred_ && now - tick_ < 250U) { state_.store("idle"); return false; }
            tick_ = now;
            return start(now, width, height);
        }
        auto& job = slot();
        if (sleeping) return retire(nullptr);
        if (job.completed.load()) return retire(revoked_.load() ? nullptr :
            (job.error ? job.error : "SD_BACKGROUND_READ"));
        if (width != job.width || height != job.height) return retire("SD_BACKGROUND_CHANGED");
        if (!SDCardManager::getInstance().mediaCurrent(job.binding)) return retire("SD_BACKGROUND_UNAVAILABLE");
        if (!pixels_) {
            if (now - tick_ >= loadMs) return retire("SD_BACKGROUND_TIMEOUT");
            pixels_ = job.published.exchange(nullptr);
            if (!pixels_) return false;
            // The worker will never read or free this allocation again.
            if (revoked_.load()) return retire(nullptr);
            if (!SDCardManager::getInstance().mediaCurrent(job.binding)) return retire("SD_BACKGROUND_UNAVAILABLE");
            tick_ = now;
            state_.store("ready");
            return true;
        }
        if (job.probe.load()) {
            if (now - tick_ >= busyMs)
                return retire(job.contended.load() ? "SD_BACKGROUND_BUSY" : "SD_BACKGROUND_TIMEOUT");
        } else if (now - tick_ >= refreshMs) {
            tick_ = now;
            job.probe.store(true);
        }
        return false;
    }

    void paint(uint16_t* stripe, size_t offset, size_t count) const {
        const size_t pixels = bytes()/2;
        if (pixels_ && offset <= pixels && count <= pixels - offset)
            memcpy(stripe, pixels_ + 2 * offset, 2 * count);
    }

private:
    bool retire(const char* reason) {
        auto& job = slot();
        if (active_) job.cancel.store(true);
        const bool redraw = pixels_ != nullptr;
        if (pixels_) {
            heap_caps_free(pixels_);
            pixels_ = nullptr;
            job.allocated.store(0);
        }
        active_ = deferred_ = false;
        failure_ = reason;
        const bool done = drained();
        state_.store(reason ? reason : done ? "idle" : "cleanup_pending");
        return redraw;
    }

    // The only card admission on the UI task is a zero-wait identity bind.
    // Do not start even a header read against a later mount or replacement.
    bool start(uint32_t now, uint16_t width, uint16_t height) {
        auto& job = slot();
        if (MemoryBudget::dram8Free() < 53248U || MemoryBudget::dram8Largest() < 20480U)
            return retire("SD_BACKGROUND_MEMORY");
        bool busy = false;
        job.binding = {SdMedia::Kind::Background};
        if (!SDCardManager::getInstance().bindMedia(job.binding, &busy)) {
            if (!busy) return retire("SD_BACKGROUND_UNAVAILABLE");
            if (!deferred_) busyAt_ = now;
            deferred_ = true;
            state_.store("loading");
            return false;
        }
        job.width = width;
        job.height = height;
        job.error = nullptr;
        job.cancel.store(false);
        job.contended.store(false);
        job.probe.store(false);
        job.completed.store(false);
        if (xTaskCreate(worker, "sdBackground", stackBytes, &job, 1, &job.task) != pdPASS) {
            job.task = nullptr;
            return retire("SD_BACKGROUND_MEMORY");
        }
        active_ = true;
        deferred_ = false;
        state_.store("loading");
        return false;
    }

    static const char* read(Reader& job, SdMedia::Source& source, uint32_t at,
                            uint8_t* out, size_t n, uint32_t start, uint32_t limit) {
        auto& card = SDCardManager::getInstance();
        const uint32_t waiting = millis();
        for (;;) {
            if (job.cancel.load() || revoked_.load()) return "cancelled";
            if (uint32_t(millis() - start) >= limit)
                return job.contended.load() ? "SD_BACKGROUND_BUSY" : "SD_BACKGROUND_TIMEOUT";
            if (!card.mediaCurrent(source)) return "SD_BACKGROUND_UNAVAILABLE";
            if (!MemoryBudget::hasWebStreamingHeadroom(MemoryBudget::dram8Free(), MemoryBudget::dram8Largest()))
                return "SD_BACKGROUND_MEMORY";
            bool busy = false;
            job.contended.store(false);
            const bool ok = card.readMedia(source, at, out, n, &busy);
            job.contended.store(busy);
            if (job.cancel.load() || revoked_.load()) return "cancelled";
            if (uint32_t(millis() - start) >= limit) return busy ? "SD_BACKGROUND_BUSY" : "SD_BACKGROUND_TIMEOUT";
            if (ok) return card.mediaCurrent(source) ? nullptr : "SD_BACKGROUND_UNAVAILABLE";
            if (!busy) return at ? "SD_BACKGROUND_READ" : "SD_BACKGROUND_UNAVAILABLE";
            // Only retry when absolutely no file I/O began.
            if (uint32_t(millis() - waiting) >= busyMs) return "SD_BACKGROUND_BUSY";
            delay(15);
        }
    }

    static const char* load(Reader& job, SdMedia::Source& source, uint32_t& expected, uint8_t*& pixels) {
        const uint32_t started = millis();
        uint8_t header[SdMedia::HeaderBytes];
        if (auto error = read(job, source, 0, header, sizeof(header), started, loadMs)) return error;
        if (!SdMedia::image(header, source.bytes, job.width, job.height)) return "SD_BACKGROUND_FORMAT";
        expected = SdMedia::le32(header + 8);
        const size_t size = source.bytes - sizeof(header);
        constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        constexpr size_t reserve = 256U * 1024U;
        if (heap_caps_get_free_size(caps) < size + reserve || heap_caps_get_largest_free_block(caps) < size)
            return "SD_BACKGROUND_MEMORY";
        pixels = static_cast<uint8_t*>(heap_caps_malloc(size, caps));
        if (!pixels) return "SD_BACKGROUND_MEMORY";
        job.allocated.store(size);
        if (heap_caps_get_free_size(caps) < reserve) return "SD_BACKGROUND_MEMORY";
        uint32_t hash = SdMedia::InitialHash;
        for (size_t offset = 0; offset < size;) {
            if (offset) delay(15); // yield the shared bus between bounded chunks
            const size_t n = size - offset < SdMedia::MaxChunk ? size - offset : SdMedia::MaxChunk;
            if (auto error = read(job, source, sizeof(header) + offset, pixels + offset, n, started, loadMs))
                return error;
            hash = SdMedia::updateHash(hash, pixels + offset, n);
            offset += n;
        }
        return hash == expected ? nullptr : "SD_BACKGROUND_CHECKSUM";
    }

    static const char* run(Reader& job) {
        auto source = job.binding;
        uint8_t* pixels = nullptr;
        uint32_t expected = 0;
        const auto error = load(job, source, expected, pixels);
        if (error || job.cancel.load() || revoked_.load() || !SDCardManager::getInstance().mediaCurrent(source)) {
            if (pixels) heap_caps_free(pixels);
            job.allocated.store(0);
            return error ? error : "SD_BACKGROUND_UNAVAILABLE";
        }
        // One-way ownership transfer. A cancellation racing this store is
        // collected by drained(), even after the renderer was destroyed.
        job.published.store(pixels);
        while (!job.cancel.load() && !revoked_.load()) {
            if (!job.probe.load()) { delay(25); continue; }
            uint8_t header[SdMedia::HeaderBytes];
            if (auto problem = read(job, source, 0, header, sizeof(header), millis(), busyMs))
                return problem;
            if (!SdMedia::image(header, source.bytes, job.width, job.height) ||
                SdMedia::le32(header + 8) != expected) return "SD_BACKGROUND_CHANGED";
            job.probe.store(false);
        }
        return nullptr;
    }

    static void worker(void* arg) {
        auto& job = *static_cast<Reader*>(arg);
        job.error = run(job);
        job.completed.store(true);
        for (;;) vTaskSuspend(nullptr);
    }

    inline static std::atomic<const char*> state_{"idle"};
    inline static std::atomic<bool> revoked_{false};
    uint8_t* pixels_ = nullptr;
    const char* failure_ = nullptr;
    uint32_t tick_ = 0, busyAt_ = 0;
    bool active_ = false, deferred_ = false;
};

} // namespace FastBee::Screen
#endif
