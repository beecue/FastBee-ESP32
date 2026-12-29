#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AUDIO
#include <cstddef>
#include <cstdint>
#include <driver/i2s_std.h>

namespace FastBee {

// Half-duplex. The RX path and ADC are never enabled for tones.
class AudioEs8311 {
public:
    using CaptureAllowed = bool (*)(const void*);
    const char* start(CaptureAllowed allowed = nullptr, const void* source = nullptr);
    bool setAmplifier(bool on);
    bool writeFrames(const int16_t* samples, size_t bytes);
    bool readFrames(int16_t* samples, size_t bytes);
    bool stop();

private:
    i2s_chan_handle_t channel_ = nullptr;
    bool active_ = false;
    bool capture_ = false;
    bool expander_ = false;
    bool codecBus_ = false;
    bool codecStarted_ = false;
#if FASTBEE_BOARD_JC1060P470C
    bool ready_ = false;
    bool primed_ = false;
#endif
    bool readReg(uint8_t reg, uint8_t& value);
    bool writeReg(uint8_t reg, uint8_t value);
    bool configureCodec(CaptureAllowed allowed, const void* source);
};

} // namespace FastBee
#endif
