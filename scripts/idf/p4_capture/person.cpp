// Standalone measurement only. No board profile authorization or rule dispatch.
#include "sdkconfig.h"
#define FASTBEE_ENABLE_CAMERA_PERSON 1
#include "camera/p4/PersonDetector.h"
#include "camera/p4/VideoCapture.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/task.h"

using namespace FastBee::Camera::P4;

namespace {
constexpr auto dram = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
struct Sample {
    uint8_t* data = static_cast<uint8_t*>(heap_caps_aligned_alloc(64, PersonDetector::Bytes, external));
    ~Sample() { heap_caps_free(data); }
};
}

uint32_t measurePerson(VideoCapture& camera, bool (*result)(uint32_t, const uint32_t*, size_t)) {
    Sample sample;
    PersonDetector detector;
    if (!detector.start(1, sample.data, PersonDetector::Bytes, 1, 2, 3000) ||
        detector.canStream() || heap_caps_get_largest_free_block(external) < 8 * 1024 * 1024 ||
        heap_caps_get_free_size(dram) < 192 * 1024) return 40;
    const int64_t load = esp_timer_get_time();
    PedestrianDetect model;
    auto* raw = model.get_raw_model();
    const auto healthy = [&]() {
        if (!raw || raw->get_inputs().empty() || raw->get_outputs().empty()) return false;
        for (const auto& item : raw->get_inputs()) if (!item.second) return false;
        for (const auto& item : raw->get_outputs()) if (!item.second) return false;
        return uxTaskGetStackHighWaterMark(nullptr) > 2048 && heap_caps_get_free_size(dram) > 65536;
    };
    if (!healthy()) return 41;
    const auto loadUs = uint32_t(esp_timer_get_time() - load);
    const auto clockMs = []() { return uint64_t(esp_timer_get_time()) / 1000; };
    uint32_t samples = 0;
    const auto deadline = clockMs() + 95000;
    while (samples < 130 && clockMs() < deadline) {
        bool pending = false;
        const auto captured = camera.consume([&](uint8_t* pixels, uint32_t bytes) noexcept {
            pending = detector.offer(pixels, bytes, clockMs() * 90);
            return true;
        });
        if (captured != VideoCapture::Result::Consumed) return 42;
        if (pending) {
            const auto start = esp_timer_get_time();
            bool occupied = false;
            const auto state = detector.process(1, [&](uint8_t* data, bool& value) {
                if (!inferPedestrian(model, data, value, healthy)) return false;
                occupied = value;
                return true;
            }, clockMs);
            if (!state.valid) return 43;
            const uint32_t fields[] = {
                loadUs, uint32_t(esp_timer_get_time() - start), occupied, state.events,
                detector.presence().count(), heap_caps_get_free_size(dram),
                heap_caps_get_largest_free_block(dram), heap_caps_get_free_size(external),
                uint32_t(uxTaskGetStackHighWaterMark(nullptr))
            };
            if (!result(samples++, fields, sizeof(fields))) return 44;
        }
        vTaskDelay(1);
    }
    return detector.stop() && samples == 130 ? 0 : 45;
}
