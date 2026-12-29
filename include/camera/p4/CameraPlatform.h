#pragma once

#if FASTBEE_ENABLE_CAMERA && defined(ESP_PLATFORM)
// Arduino declares INADDR_NONE as an IPAddress before lwIP defines its macro.
#include <Arduino.h>
#include "camera/gb/EspDigestCrypto.h"
#include "camera/p4/CsiSource.h"
#include "core/CameraRuntime.h"
#include "core/CameraSettingsStore.h"
#include "peripherals/drivers/P4CameraDriver.h"
#include "systems/ConfigTransaction.h"
#if FASTBEE_ENABLE_PERIPH_EXEC
#include "core/PeriphExecManager.h"
#endif
#include <esp_heap_caps.h>
#include <soc/soc_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace FastBee::Camera::P4 {

// Only a reviewed board profile may supply these values. A zero watermark
// never authorizes an allocation. The CSI source owns a dedicated SCCB bus.
struct CameraLimits {
    bool verified = false, exclusiveCsi = false, writableRgb565LE = false;
    bool tlsPsram = false;
    bool (*startEntropy)() = nullptr;
    void (*stopEntropy)() = nullptr;
    uint32_t workerBytes = 0;
    Resources worker{}, terminal[2]{}, stages[3][2]{};
#if FASTBEE_ENABLE_CAMERA_PERSON
    // Model adapters own allocation failure handling and inference health.
    bool (*startModel)() = nullptr;
    bool (*infer)(uint8_t*, bool&) = nullptr;
    bool (*stopModel)() = nullptr;
    bool concurrentVerified = false; // Measured capture + detection + encoding on this board.
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    bool concurrentTrial = false; // Opt in only for this isolated hardware trial.
#endif
#endif
};

template<class Wiring>
class CameraPlatform {
public:
    explicit CameraPlatform(const CameraLimits& limits) : limits_(limits) {}
    bool verified(uint64_t revision) const {
        return revision && limits_.verified && limits_.exclusiveCsi && limits_.writableRgb565LE;
    }
    static uint64_t micros() { return uint64_t(esp_timer_get_time()); }
    static NetworkLease& network() { return networkLease(); }
    bool entropyReady() const { return entropy_.load(); }
    // Worker only. The same task must release the ADC locks that it acquired.
    bool updateVideo(bool enabled) {
        video_ = enabled;
        if (!enabled) {
            if (entropy_.exchange(false)) limits_.stopEntropy();
            return true;
        }
        if (!entropyReady() && limits_.startEntropy && limits_.stopEntropy)
            entropy_.store(limits_.startEntropy());
        return entropyReady();
    }
    bool tlsUsesPsram() const { return limits_.tlsPsram; }
    bool rgb565LEVerified() const { return limits_.writableRgb565LE; }
    const char* devicePath() const { return source_.devicePath(); }
    bool openSlot() { return verified(1) && source_.openSlot(); }
    bool closeSlot() { return source_.closeSlot(); }

    static Resources resources() {
        constexpr auto dram = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        return {heap_caps_get_free_size(dram), heap_caps_get_largest_free_block(dram),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                heap_caps_get_free_size(external), heap_caps_get_largest_free_block(external),
                uint32_t(uxTaskGetStackHighWaterMark(nullptr))};
    }
    bool workerAllowed(const Resources& r) const {
        Resources candidate = r;
        candidate.stack = limits_.workerBytes;
        return verified(1) && limits_.workerBytes && limits_.workerBytes <= 65536 &&
               candidate.meets(limits_.worker) && r.largest >= limits_.workerBytes &&
               r.internal - limits_.worker.internal >= limits_.workerBytes;
    }
    bool workerReady(const Resources& r) const {
        if (!verified(1) || !r.meets(limits_.worker)) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        // SIP and the encoder still require entropy. Local users do not.
        return true;
#else
        return !video_ || entropyReady();
#endif
    }
    Resources terminalFloor(bool allocated) const { return limits_.terminal[allocated]; }
    Resources floor(Stage stage, bool allocated) const {
        return limits_.stages[static_cast<unsigned>(stage)][allocated];
    }
    bool admit(Stage stage, bool allocated) const {
        if (!verified(1)) return false;
        const auto available = resources();
        if (!available.meets(floor(stage, allocated))) return false;
        // ESP-IDF 5.5.4 heap_align_hw.c treats external DMA as an alignment
        // request during allocation. A raw heap query with both capability
        // bits matches no region. Preserve DMA on the actual allocations.
        static_assert(SOC_PSRAM_DMA_CAPABLE, "P4 CSI requires external DMA");
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON
        if (stage == Stage::Detection) {
            if (allocated) return detectionHealthy();
            // Preserve the complete pre-model floor after both sample slots
            // and the dedicated task stack have been allocated.
            const auto pre = floor(stage, false);
            return !sample_ && available.largest >= InferenceStack &&
                   available.internal - pre.internal >= InferenceStack + 2048 &&
                   available.psramBlock >= SampleBytes && available.psram - pre.psram >= SampleBytes;
        }
#endif
        if (stage == Stage::Encoder)
            return entropyReady() && (allocated ? encoded_ != nullptr :
                !encoded_ && available.psramBlock >= H264Encoder::FrameBytes);
        if (stage != Stage::Capture) return true;
        if (allocated) return captureInput_ != nullptr;
        return !captureInput_ && available.psramBlock >= CaptureBytes;
    }

    uint8_t* reserveCapture(size_t bytes, size_t alignment) {
        if (captureInput_ || bytes != CaptureBytes || alignment != 64) return nullptr;
        captureInput_ = static_cast<uint8_t*>(heap_caps_aligned_alloc(alignment, bytes, CaptureCaps));
        return captureInput_;
    }
    bool releaseCapture() {
        if (captureInput_) heap_caps_free(captureInput_);
        captureInput_ = nullptr;
        return true;
    }

    uint8_t* reserveEncoder(size_t bytes, size_t alignment) {
        if (encoded_ || bytes != H264Encoder::FrameBytes || alignment != 64) return nullptr;
        encoded_ = static_cast<uint8_t*>(heap_caps_aligned_alloc(
            alignment, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
        return encoded_;
    }
    bool releaseEncoder() {
        if (encoded_) heap_caps_free(encoded_);
        encoded_ = nullptr;
        return true;
    }

    bool load(ChannelSettings& cfg) {
        std::lock_guard<std::recursive_mutex> lock(ConfigTransaction::mutex());
        CameraSettingsStore store;
        if (!store.load(cfg, false)) return false;
        video_ = cfg.config.video;
#if FASTBEE_ENABLE_CAMERA_PERSON
        config_ = &cfg.config;
#endif
        return true;
    }

    static bool rulesAllowRemoval(const char* id) {
#if FASTBEE_ENABLE_PERIPH_EXEC
        return PeriphExecManager::getInstance().cameraRulesAllowRemoval(id);
#else
        (void)id;
        return false; // cannot establish absence of persisted rules
#endif
    }

    using Sink = void (*)(const char*, uint32_t, const UartEventOrigin&);
    static Sink sink() {
#if FASTBEE_ENABLE_PERIPH_EXEC
        return &PeriphExecManager::cameraEvent;
#else
        return nullptr;
#endif
    }
    bool launch(void (*work)(void*), void* arg) {
        if (!workerAllowed(resources()) || launching_.exchange(true)) return false;
        work_ = work;
        arg_ = arg;
        const auto result = xTaskCreate([](void* ptr) {
            auto* port = static_cast<CameraPlatform*>(ptr);
            port->updateVideo(port->video_);
            port->work_(port->arg_);
            if (port->entropy_.exchange(false)) port->limits_.stopEntropy();
            port->launching_.store(false);
            vTaskDelete(nullptr);
        }, "camera", limits_.workerBytes, this, tskIDLE_PRIORITY + 1, nullptr);
        if (result != pdPASS) launching_.store(false);
        return result == pdPASS;
    }
    static void yieldWorker() { vTaskDelay(pdMS_TO_TICKS(10) + 1); }

#if FASTBEE_ENABLE_CAMERA_PERSON
    bool supportsConcurrent() const {
#if !FASTBEE_HIWONDER_CAMERA_TRIAL
        if (!entropyReady()) return false;
#endif
        // A configuration capability must be queryable before the worker
        // acquires entropy. The network and encoder gates remain independent.
        return (limits_.concurrentVerified
#if FASTBEE_HIWONDER_CAMERA_TRIAL
                || limits_.concurrentTrial
#endif
               ) && verified(1) &&
               limits_.startModel && limits_.infer && limits_.stopModel;
    }
    PersonDetector& personDetector() { return detector_; }
    void resetPerson() { detector_.stop(); }
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    void requestPersonReset() {
        if (sample_) resetRequested_ = true;
        else resetPerson();
    }
#endif
    bool startDetection() {
        if (!config_ || !limits_.startModel || !limits_.infer || !limits_.stopModel || sample_) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        if (!admit(Stage::Detection, false)) return false;
#endif
        sample_ = static_cast<uint8_t*>(heap_caps_aligned_alloc(
            64, SampleBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!sample_) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        if (!detector_.start(binding_, sample_, PersonDetector::Bytes, config_->hours, config_->threshold,
                             StaleMs, supportsConcurrent())) return false;
        job_ = {sample_ + PersonDetector::Bytes};
        stopInference_.store(false);
        stackFree_.store(0);
        lastValid_ = UINT64_MAX;
        lastInferenceUs_ = failures_ = 0;
        loadingSince_ = micros() / 1000;
        phase_.store(Phase::Loading);
        if (xTaskCreate([](void* ptr) {
                static_cast<CameraPlatform*>(ptr)->runInference();
                vTaskDelete(nullptr);
            }, "camera-person", InferenceStack, this, tskIDLE_PRIORITY + 1, nullptr) == pdPASS) return true;
        phase_.store(Phase::Off);
        return false;
#else
        return limits_.startModel() &&
            detector_.start(binding_, sample_, PersonDetector::Bytes, config_->hours, config_->threshold,
                            StaleMs, supportsConcurrent());
#endif
    }
    bool stopDetection() {
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        // The driver already cleared the pending slot. The task may still
        // own the other slot or be inside a model constructor/destructor.
        stopInference_.store(true);
        if (phase_.load() != Phase::Off) return false;
        if (job_.pixels) {
            volatile uint8_t* p = job_.pixels;
            for (size_t i = 0; i < PersonDetector::Bytes; ++i) p[i] = 0;
            job_.pixels = nullptr;
        }
        if (resetRequested_) {
            resetPerson();
            resetRequested_ = false;
        }
#else
        if (sample_ && !limits_.stopModel()) return false;
#endif
        if (sample_) heap_caps_free(sample_);
        sample_ = nullptr;
        return true;
    }
    uint8_t person(uint64_t token, ChannelStatus& status) {
        auto clock = [] { return micros() / 1000; };
        if (!detector_.active() || !limits_.infer || token != binding_) {
            if (!status.reason) status.reason = "CAMERA_PERSON_UNAVAILABLE";
            return 0;
        }
#if !FASTBEE_HIWONDER_CAMERA_TRIAL
        const auto result = detector_.process(token, limits_.infer, clock);
#else
        PersonDetector::Result result;
        auto phase = phase_.load();
        const auto at = clock();
        if (phase == Phase::Done && !stopInference_.load()) {
            result = detector_.collect(job_, at);
            if (result.valid) {
                if (samplesValid_ != UINT32_MAX) ++samplesValid_;
                lastInferenceUs_ = job_.durationUs;
                lastValid_ = job_.captured;
                failures_ = 0;
            } else ++failures_;
            phase = Phase::Ready;
            phase_.store(phase);
        }
        if (phase == Phase::Ready && !stopInference_.load() && failures_ < 3 && detector_.submit(job_, at))
            phase_.store(Phase::Queued);
        if (!status.reason && (phase == Phase::Loading || phase == Phase::Off || phase == Phase::Stuck))
            status.reason = "CAMERA_PERSON_UNAVAILABLE";
        if (!status.reason && phase == Phase::Queued && at - job_.captured >= StaleMs)
            status.reason = "CAMERA_PERSON_TIMEOUT";
        status.samplesValid = samplesValid_;
        status.lastInferenceUs = lastInferenceUs_;
        status.modelStarts = modelStarts_.load();
        status.inferenceStackFree = stackFree_.load();
        status.inferencePending = detector_.pending();
        status.inferenceSampleAgeMs = at >= lastValid_ && at - lastValid_ < UINT32_MAX ?
            static_cast<uint32_t>(at - lastValid_) : UINT32_MAX;
#endif
        const auto now = clock();
        detector_.tick(now);
        if (!status.reason) status.reason = detector_.faultReason();
        const auto& presence = detector_.presence();
        status.count = presence.count();
        status.countValidUntil = status.count ? now + presence.remaining(now) : 0;
        status.remaining = presence.remaining(now) / 1000;
        status.presenceValidUntil = presence.validUntil();
        status.presenceSeconds = presence.seconds(now);
        if (status.presenceValidUntil > now)
            status.presence = presence.state() == Presence::State::Occupied ? 1 : 0;
        return result.valid ? result.events : 0;
    }
    void bindDetector(uint64_t revision) { binding_ = revision; }
#endif

private:
    static constexpr uint32_t CaptureCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    static constexpr size_t CaptureBytes = H264Encoder::Width * H264Encoder::Height * 2U;
    uint8_t* captureInput_ = nullptr;
    const CameraLimits& limits_;
    CsiSource<Wiring> source_;
    uint8_t* encoded_ = nullptr;
    bool video_ = false;
    std::atomic<bool> launching_{false}, entropy_{false};
    void (*work_)(void*) = nullptr;
    void* arg_ = nullptr;
#if FASTBEE_ENABLE_CAMERA_PERSON
    const ChannelConfig* config_ = nullptr;
    uint64_t binding_ = 0;
    PersonDetector detector_;
    uint8_t* sample_ = nullptr;
    static constexpr uint32_t StaleMs = 3000;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    static constexpr uint32_t InferenceStack = 32 * 1024;
    static constexpr size_t SampleBytes = 2 * PersonDetector::Bytes;
    enum class Phase : uint32_t { Off, Loading, Ready, Queued, Done, Stuck };
    std::atomic<Phase> phase_{Phase::Off};
    std::atomic<bool> stopInference_{false};
    std::atomic<uint32_t> stackFree_{0}, modelStarts_{0};
    PersonDetector::Job job_{};
    uint64_t lastValid_ = UINT64_MAX, loadingSince_ = 0;
    uint32_t samplesValid_ = 0, lastInferenceUs_ = 0;
    uint8_t failures_ = 0;
    bool resetRequested_ = false;

    bool detectionHealthy() const {
        const auto phase = phase_.load();
        const auto now = micros() / 1000;
        return !stopInference_.load() && phase != Phase::Off && phase != Phase::Stuck && failures_ < 3 &&
               (phase != Phase::Loading || now - loadingSince_ < 15000) &&
               (phase != Phase::Queued || now - job_.captured < 2 * StaleMs);
    }

    // The task never touches CSI, the pending sample, presence, SIP or settings.
    // Queued publishes job pixels to the worker. Done hands them back to the
    // camera owner. Only Off allows the owner to free either slot or restart.
    void runInference() {
        if (!stopInference_.load() && limits_.startModel()) {
            if (modelStarts_.load() != UINT32_MAX) ++modelStarts_;
            stackFree_.store(uxTaskGetStackHighWaterMark(nullptr));
            phase_.store(Phase::Ready);
            while (!stopInference_.load()) {
                if (phase_.load() == Phase::Queued) {
                    const auto started = micros();
                    job_.started = started / 1000;
                    job_.occupied = false;
                    job_.valid = job_.started >= job_.captured && job_.started - job_.captured < StaleMs &&
                                 limits_.infer(job_.pixels, job_.occupied);
                    job_.durationUs = static_cast<uint32_t>(micros() - started);
                    stackFree_.store(uxTaskGetStackHighWaterMark(nullptr));
                    phase_.store(Phase::Done);
                }
                yieldWorker();
            }
        }
        phase_.store(limits_.stopModel() ? Phase::Off : Phase::Stuck);
    }
#else
    static constexpr size_t SampleBytes = PersonDetector::Bytes;
#endif
#endif
};

template<class Wiring>
SlotOwner* cameraOwner(const CameraLimits& limits) {
    if (!limits.verified || !limits.exclusiveCsi || !limits.writableRgb565LE) return nullptr;
    using Port = CameraPlatform<Wiring>;
    using Driver = CameraDriver<Port, VideoCapture::Layout::RGB565LE, bool(FASTBEE_ENABLE_CAMERA_PERSON)>;
    static Port port(limits);
    static Driver driver(port);
    static Gb::EspDigestCrypto crypto;
    static CameraRuntime<Driver, Port, Gb::EspDigestCrypto> runtime(driver, port, crypto);
    return &runtime.owner();
}

}  // namespace FastBee::Camera::P4
#endif
