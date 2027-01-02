// Included only by AudioService.cpp for generic PSRAM S3 with an explicit DAC.
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "peripherals/SDCardManager.h"
#include "peripherals/SdAudioPins.h"
#include <Arduino.h>
#include <initializer_list>
#include <esp_heap_caps.h>
#include <driver/i2s_std.h>
#include <esp32-hal-periman.h>

namespace FastBee {
namespace {
constexpr uint32_t kSdStack = 8192;
constexpr uint32_t kSdDeadline = 310000;
bool sdEnabled() {
    return RuntimeFeatureManager::instance().shouldEnable("sdAudio");
}

// Access from a single audio worker only. Retain failed cleanup handles so
// that a later explicit stop can retry release without starting another song.
class SdDac {
public:
    const char* start() {
        using namespace SdAudioPins;
        if (channel_) return "SD_AUDIO_CLEANUP";
        for (int pin : {bclk, ws, dout})
            if (perimanGetPinBusType(pin) != ESP32_BUS_TYPE_INIT) return "SD_AUDIO_PIN_BUSY";
        constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
        if (heap_caps_get_free_size(caps) < 8192 || heap_caps_get_largest_free_block(caps) < 4096)
            return "SD_AUDIO_DMA";
        i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
        channel.dma_desc_num = 3;
        channel.dma_frame_num = 80;
        channel.auto_clear = true;
        if (i2s_new_channel(&channel, &channel_, nullptr) != ESP_OK) return "SD_AUDIO_ALLOC";
        i2s_std_config_t cfg{};
        cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000);
        cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
        cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
        cfg.gpio_cfg.din = I2S_GPIO_UNUSED;
        cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(bclk);
        cfg.gpio_cfg.ws = static_cast<gpio_num_t>(ws);
        cfg.gpio_cfg.dout = static_cast<gpio_num_t>(dout);
        if (i2s_channel_init_std_mode(channel_, &cfg) != ESP_OK ||
            i2s_channel_enable(channel_) != ESP_OK) return "SD_AUDIO_INIT";
        active_ = true;
        return nullptr;
    }
    bool send(const int16_t* frames, size_t bytes) {
        size_t sent = 0;
        return active_ && i2s_channel_write(channel_, frames, bytes, &sent, 25) == ESP_OK && sent == bytes;
    }
    bool stop() {
        if (active_ && i2s_channel_disable(channel_) == ESP_OK) active_ = false;
        if (channel_ && !active_ && i2s_del_channel(channel_) == ESP_OK) channel_ = nullptr;
        return !channel_;
    }
private:
    i2s_chan_handle_t channel_ = nullptr;
    bool active_ = false;
};
SdDac dac;
} // namespace

AudioService& AudioService::instance() {
    static AudioService service;
    return service;
}

const char* AudioService::sdPlaybackState() const {
    switch (phase_.load()) {
        case Phase::Starting: return "starting";
        case Phase::Playing: return "playing";
        case Phase::Stopping: return "stopping";
        case Phase::Cleaning: return "cleaning";
        case Phase::Pending: return "cleanup_pending";
        default: return result_.load();
    }
}
bool AudioService::sdPlaybackActive() const { return phase_.load() != Phase::Idle; }

bool AudioService::launch(bool cleanup) {
    if (MemoryBudget::dram8Free() >= (cleanup ? 24576U : 53248U) &&
        MemoryBudget::dram8Largest() >= (cleanup ? 8192U : 20480U) &&
        xTaskCreate(worker, "sdAudio", kSdStack, this, 1, nullptr) == pdPASS) return true;
    result_.store("SD_AUDIO_MEMORY");
    phase_.store(cleanup ? Phase::Pending : Phase::Idle);
    return false;
}

bool AudioService::requestSdPlayback() {
    if (shutdown_.load()) return false;
    auto expected = Phase::Idle;
    if (!phase_.compare_exchange_strong(expected, Phase::Starting)) return false;
    // Reserve before checking policy and mount. Stop can now cancel admission,
    // and the worker is bound to the exact song revision accepted here.
    SdMedia::Source source{SdMedia::Kind::Music};
    if (shutdown_.load() || !sdEnabled() || !SDCardManager::getInstance().bindMedia(source) ||
        shutdown_.load() || phase_.load() != Phase::Starting) {
        phase_.store(Phase::Idle);
        return false;
    }
    generation_ = source.generation;
    revision_ = source.revision;
    requestedAt_ = millis();
    return launch(false);
}

void AudioService::stopSdPlayback() {
    auto phase = phase_.load();
    while (phase == Phase::Starting || phase == Phase::Playing) {
        if (phase_.compare_exchange_strong(phase, Phase::Stopping)) return;
    }
    if (phase == Phase::Pending && phase_.compare_exchange_strong(phase, Phase::Cleaning)) launch(true);
}

bool AudioService::shutdownSdPlayback() {
    shutdown_.store(true);
    stopSdPlayback();
    return phase_.load() == Phase::Idle;
}

const char* AudioService::play() {
    SdMedia::Source source{SdMedia::Kind::Music, generation_, revision_};
    auto& card = SDCardManager::getInstance();
    const char* error = nullptr;
    auto running = [&] {
        const auto phase = phase_.load();
        if (shutdown_.load() || (phase != Phase::Starting && phase != Phase::Playing) ||
            !sdEnabled() || millis() - requestedAt_ >= kSdDeadline) return false;
        if (!card.mediaCurrent(source)) error = "SD_AUDIO_READ";
        return !error;
    };
    auto interrupted = [&] {
        return error ? error : millis() - requestedAt_ >= kSdDeadline ? "expired" : "cancelled";
    };
    auto read = [&](uint32_t offset, uint8_t* bytes, size_t count) {
        if (!running()) return false;
        if (!MemoryBudget::hasWebStreamingHeadroom(MemoryBudget::dram8Free(), MemoryBudget::dram8Largest()))
            error = "SD_AUDIO_MEMORY";
        else if (!card.readMedia(source, offset, bytes, count))
            error = "SD_AUDIO_READ";
        return !error && running();
    };
    uint8_t header[12];
    SdMedia::Pcm pcm;
    if (!read(0, header, sizeof(header)) || !SdMedia::wav(header, source.bytes, read, pcm))
        return running() ? "SD_AUDIO_FORMAT" : interrupted();
    if (!running()) return interrupted();
    if (millis() - requestedAt_ > 1000) return "expired";
    if (const char* failure = dac.start()) return failure;
    if (!running()) return interrupted();
    if (millis() - requestedAt_ > 1000) return "expired";
    auto expected = Phase::Starting;
    if (!phase_.compare_exchange_strong(expected, Phase::Playing)) return "cancelled";
    auto write = [&](const int16_t* data, size_t bytes) {
        if (!running()) return false;
        if (!dac.send(data, bytes)) error = "SD_AUDIO_TX";
        return !error && running();
    };
    if (!SdMedia::play(pcm, read, write, running) || !running()) return interrupted();
    expected = Phase::Playing;
    if (!phase_.compare_exchange_strong(expected, Phase::Cleaning)) return "cancelled";
    return "transmitted";
}

void AudioService::worker(void* context) {
    auto& service = *static_cast<AudioService*>(context);
    if (service.phase_.load() != Phase::Cleaning) service.result_.store(service.play());
    service.phase_.store(Phase::Cleaning);
    bool released = dac.stop();
    for (unsigned retry = 0; retry < 2 && !released; ++retry) {
        delay(20);
        released = dac.stop();
    }
    service.phase_.store(released ? Phase::Idle : Phase::Pending);
    vTaskDelete(nullptr);
}
} // namespace FastBee
