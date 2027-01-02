#include "peripherals/AudioEs8311.h"

#if FASTBEE_ENABLE_AUDIO
#include "core/I2CBusManager.h"
#if FASTBEE_BOARD_JC1060P470C
#include "camera/boards/Jc1060P470C.h"
#include <driver/gpio.h>
#include <esp32-hal-periman.h>
#else
#include "peripherals/OsptekPca9557.h"
#endif

namespace FastBee {
namespace {
#if FASTBEE_BOARD_JC1060P470C
using Board = Camera::Boards::Jc1060P470C;
constexpr uint8_t kAddress = Board::codec;
constexpr auto kPa = static_cast<gpio_num_t>(Board::pa);
#else
constexpr uint8_t kAddress = 0x18;
constexpr uint8_t kAmplifier = 1U << 5;
#endif
constexpr uint8_t kDacUnity = 0xBF; // 0 dB, software volume still applies
}

bool AudioEs8311::readReg(uint8_t reg, uint8_t& value) {
    I2CBusLock guard(20);
    auto& bus = I2CBusManager::instance();
    TwoWire* wire = guard.locked() && bus.ownsAddress(this, kAddress) ? bus.wire(this) : nullptr;
    if (!wire) return false;
    wire->beginTransmission(kAddress);
    const bool sent = wire->write(reg) == 1;
    if (wire->endTransmission(!sent) != 0 || !sent ||
        wire->requestFrom(kAddress, static_cast<uint8_t>(1)) != 1 || wire->available() != 1) return false;
    const int result = wire->read();
    if (result < 0 || result > 255) return false;
    value = static_cast<uint8_t>(result);
    return true;
}

bool AudioEs8311::writeReg(uint8_t reg, uint8_t value) {
    I2CBusLock guard(20);
    auto& bus = I2CBusManager::instance();
    TwoWire* wire = guard.locked() && bus.ownsAddress(this, kAddress) ? bus.wire(this) : nullptr;
    if (!wire) return false;
    wire->beginTransmission(kAddress);
    const bool sent = wire->write(reg) == 1 && wire->write(value) == 1;
    return wire->endTransmission() == 0 && sent;
}

bool AudioEs8311::configureCodec(CaptureAllowed allowed, const void* source) {
    // Fixed register values for 16 kHz, external 4.096 MHz MCLK, slave I2S.
    // Clock, analog microphone and DAC settings checked against Espressif
    // esp-bsp, components/es8311/es8311.c (Apache-2.0).
    codecStarted_ = true;
    if (!writeReg(0x00, 0x1F)) return false;
    delay(20);
    constexpr uint8_t config[][2] = {
        {0x00, 0x00}, {0x00, 0x80}, {0x01, 0x3F}, {0x02, 0x00},
        {0x03, 0x10}, {0x04, 0x10}, {0x05, 0x00}, {0x06, 0x03},
        {0x07, 0x00}, {0x08, 0xFF}, {0x0D, 0x01}
    };
    for (const auto& pair : config)
        if (!writeReg(pair[0], pair[1])) return false;
    if (capture_) {
        const bool configured = allowed && allowed(source) && writeReg(0x0A, 0x0C) &&
               writeReg(0x0E, 0x02) && writeReg(0x1C, 0x6A) && allowed(source) &&
               writeReg(0x14, 0x1A) && writeReg(0x16, 0x03) && writeReg(0x17, 0xBF);
#if FASTBEE_BOARD_JC1060P470C
        // Verify input state before delivering any PCM to the service.
        // A register ACK is insufficient if the codec stayed in TX mode.
        uint8_t value = 0;
        return configured && allowed(source) &&
               readReg(0x0A, value) && (value & 0x7F) == 0x0C &&
               readReg(0x14, value) && (value & 0x5F) == 0x1A &&
               readReg(0x17, value) && value == 0xBF && allowed(source);
#else
        return configured;
#endif
    }
    // Match esp_codec_dev's 4.096 MHz / 16 kHz DAC oversampling and
    // normal VROI. Keep the microphone PGA and ADC modulator powered down.
    uint8_t value = 0;
    return writeReg(0x04, 0x20) && writeReg(0x09, 0x0C) && writeReg(0x0E, 0x62) &&
           writeReg(0x12, 0x00) && writeReg(0x13, 0x10) && writeReg(0x37, 0x08) &&
           writeReg(0x31, 0x00) && writeReg(0x32, kDacUnity) &&
           readReg(0x12, value) && !(value & 0x02) &&
           readReg(0x31, value) && !(value & 0x60) &&
           readReg(0x32, value) && value == kDacUnity;
}

const char* AudioEs8311::start(CaptureAllowed allowed, const void* source) {
    if (channel_ || expander_ || codecBus_) return "AUDIO_CLEANUP_PENDING";
    const bool capture = allowed != nullptr;
    capture_ = capture;
    String error;
#if FASTBEE_BOARD_JC1060P470C
    if (capture && !allowed(source)) return "AUDIO_CAPTURE_CANCELLED";
    // The fixed PA line has a pull-down. Latch mute before enabling output.
    for (const auto pin : {Board::pa, Board::mclk, Board::bclk, Board::ws, Board::din, Board::dout})
        if (perimanGetPinBusType(pin) != ESP32_BUS_TYPE_INIT) return "AUDIO_PA_BUSY";
    expander_ = true;  // Retain PA for cleanup even after partial GPIO setup.
    if (gpio_set_level(kPa, 0) != ESP_OK ||
        gpio_set_pull_mode(kPa, GPIO_PULLDOWN_ONLY) != ESP_OK ||
        gpio_set_direction(kPa, GPIO_MODE_OUTPUT) != ESP_OK) return "AUDIO_PA_INIT";
    auto& bus = I2CBusManager::instance();
    if (!bus.acquire(this, Board::sda, Board::scl, 100000, error, ResourceConsumerRole::Peripheral, "board:es8311"))
#else
    auto& expander = OsptekPca9557::instance();
    if (!expander.acquire(this, OsptekPca9557::Role::Audio, error)) return "AUDIO_PA_BUSY";
    expander_ = true;
    if (!expander.initialize(this)) return "AUDIO_PA_INIT";
    auto& bus = I2CBusManager::instance();
    if (!bus.acquire(this, 5, 4, 100000, error, ResourceConsumerRole::Peripheral, "board:es8311"))
#endif
        return "AUDIO_BUS_BUSY";
    codecBus_ = true;
    if (!bus.claimAddress(this, kAddress, error)) return "AUDIO_ADDRESS_BUSY";
    uint8_t high = 0, low = 0;
    if (!readReg(0xFD, high) || !readReg(0xFE, low) || high != 0x83 || low != 0x11)
        return "AUDIO_CODEC_ID";

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.dma_desc_num = 3;
    channel.dma_frame_num = 80;
    channel.auto_clear = !capture;
    if (i2s_new_channel(&channel, capture ? nullptr : &channel_,
                        capture ? &channel_ : nullptr) != ESP_OK) return "AUDIO_I2S_ALLOC";
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
#if FASTBEE_BOARD_JC1060P470C
    config.gpio_cfg.mclk = static_cast<gpio_num_t>(Board::mclk);
    config.gpio_cfg.bclk = static_cast<gpio_num_t>(Board::bclk);
    config.gpio_cfg.ws = static_cast<gpio_num_t>(Board::ws);
    config.gpio_cfg.dout = capture ? I2S_GPIO_UNUSED : static_cast<gpio_num_t>(Board::dout);
    config.gpio_cfg.din = capture ? static_cast<gpio_num_t>(Board::din) : I2S_GPIO_UNUSED;
#else
    config.gpio_cfg.mclk = GPIO_NUM_40;
    config.gpio_cfg.bclk = GPIO_NUM_41;
    config.gpio_cfg.ws = GPIO_NUM_42;
    config.gpio_cfg.dout = capture ? I2S_GPIO_UNUSED : GPIO_NUM_2;
    config.gpio_cfg.din = capture ? GPIO_NUM_1 : I2S_GPIO_UNUSED;
#endif
    if (i2s_channel_init_std_mode(channel_, &config) != ESP_OK) return "AUDIO_I2S_INIT";
    if (capture && !allowed(source)) return "AUDIO_CAPTURE_CANCELLED";
    if (i2s_channel_enable(channel_) != ESP_OK)
        return "AUDIO_I2S_INIT";
    active_ = true;
    if (!configureCodec(allowed, source)) return "AUDIO_CODEC_INIT";
#if FASTBEE_BOARD_JC1060P470C
    ready_ = true;
#endif
    return nullptr;
}

bool AudioEs8311::setAmplifier(bool on) {
#if FASTBEE_BOARD_JC1060P470C
    if (!expander_ || capture_ || !active_ || (on && (!ready_ || !primed_)) ||
        gpio_set_level(kPa, on ? 1 : 0) != ESP_OK) return false;
#else
    if (!expander_ || capture_ || !active_ ||
        !OsptekPca9557::instance().write(this, kAmplifier, on ? kAmplifier : 0)) return false;
#endif
    // OSPTEK audio_selftest.c keeps TX silent while the NS4150B starts.
    // No I2C lock is held here. The worker rechecks cancellation before PCM.
    if (on) delay(30);
    return true;
}

bool AudioEs8311::writeFrames(const int16_t* samples, size_t bytes) {
    size_t written = 0;
#if FASTBEE_BOARD_JC1060P470C
    if (!ready_ || !samples || !bytes || bytes % (2 * sizeof(int16_t)) || capture_ || !active_) return false;
    if (!primed_) {
        // A full silent DMA block must precede the first PA transition.
        if (bytes != 80 * 2 * sizeof(int16_t)) return false;
        for (size_t i = 0; i < bytes / sizeof(int16_t); ++i)
            if (samples[i]) return false;
    }
    if (i2s_channel_write(channel_, samples, bytes, &written, 25) != ESP_OK || written != bytes) {
        ready_ = false;
        return false;
    }
#if FASTBEE_JC_V3_APP
    static bool firstPlayback = true;
    if (primed_ && firstPlayback) {
        firstPlayback = false;
        Serial.println("JC_V3_TX_DMA");
    }
#endif
    primed_ = true;
    return true;
#else
    return active_ && !capture_ && i2s_channel_write(channel_, samples, bytes, &written, 25) == ESP_OK && written == bytes;
#endif
}

bool AudioEs8311::readFrames(int16_t* samples, size_t bytes) {
    size_t received = 0;
#if FASTBEE_BOARD_JC1060P470C
    if (!ready_ || !samples || !bytes || bytes % (2 * sizeof(int16_t))) return false;
#endif
    const bool ok = active_ && capture_ &&
        i2s_channel_read(channel_, samples, bytes, &received, 25) == ESP_OK && received == bytes;
#if FASTBEE_JC_V3_APP
    static bool firstCapture = true;
    if (ok && firstCapture) {
        firstCapture = false;
        Serial.println("JC_V3_RX_DMA");
    }
#endif
    return ok;
}

bool AudioEs8311::stop() {
#if FASTBEE_BOARD_JC1060P470C
    ready_ = primed_ = false;
#endif
    // Keep the object and any failed lease for a bounded cleanup retry.
    // Stop sampling before any potentially contended I2C operation.
    if (capture_ && active_ && i2s_channel_disable(channel_) == ESP_OK) active_ = false;
#if FASTBEE_BOARD_JC1060P470C
    // IDF gpio_reset_pin enables a pull-up. Keep PA muted while handing the
    // line back to the board's pull-down, and retain ownership on any error.
    if (expander_ && gpio_set_level(kPa, 0) == ESP_OK &&
        gpio_set_pull_mode(kPa, GPIO_PULLDOWN_ONLY) == ESP_OK &&
        gpio_set_direction(kPa, GPIO_MODE_INPUT) == ESP_OK)
        expander_ = false;
#else
    if (expander_ && OsptekPca9557::instance().release(this)) expander_ = false;
#endif
    if (codecStarted_ && writeReg(0x00, 0x1F)) codecStarted_ = false;
    if (!capture_ && active_ && i2s_channel_disable(channel_) == ESP_OK) active_ = false;
    if (channel_ && !active_ && i2s_del_channel(channel_) == ESP_OK) channel_ = nullptr;
    if (codecBus_ && !codecStarted_ && I2CBusManager::instance().release(this, 20)) codecBus_ = false;
    return !expander_ && !channel_ && !codecBus_;
}

} // namespace FastBee
#endif
