#pragma once

#include <cstddef>
#include <cstdint>
#include <esp_h264_enc_single_hw.h>

namespace FastBee::Camera::P4 {

struct CaptureProfile {
    static constexpr uint16_t Width = 640, Height = 480;
    static void configure(esp_h264_enc_cfg_hw_t& config) {
        config.gop = config.fps = 15;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        // The C5 trial transports PS/RTP over Wi-Fi. Keep IDR bursts within
        // the measured link budget without changing the sensor format.
        config.rc = {240000, 22, 46};
#else
        config.rc = {1000000, 10, 45};
#endif
    }
};

// The capture owner supplies exclusive, DMA-compatible buffers after
// resource admission. Do not also open the V4L2 H.264 device.
template<class Profile>
class SingleH264Encoder {
public:
    static constexpr uint16_t Width = Profile::Width, Height = Profile::Height;
    static constexpr uint32_t FrameBytes = Width * Height * 3U / 2U;

    SingleH264Encoder() = default;
    SingleH264Encoder(const SingleH264Encoder&) = delete;
    SingleH264Encoder& operator=(const SingleH264Encoder&) = delete;
    ~SingleH264Encoder() { stop(); }

    esp_h264_err_t start() {
        if (handle_) return ESP_H264_ERR_ARG;
        esp_h264_enc_cfg_hw_t config{};
        config.pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY;
        config.res = {Width, Height};
        Profile::configure(config);
        auto result = esp_h264_enc_hw_new(&config, &handle_);
        if (result == ESP_H264_ERR_OK) result = esp_h264_enc_open(handle_);
        if (result != ESP_H264_ERR_OK) stop();
        return result;
    }

    // Packed alternating UYY/VYY lines only. An I420 buffer has the same size
    // but a different layout. Source and destination must remain live until return.
    esp_h264_err_t encodePacked420(uint8_t* raw, size_t bytes, uint8_t* output,
                                  size_t capacity, uint32_t pts90k, uint32_t& written) {
        written = 0;
        const uintptr_t a = reinterpret_cast<uintptr_t>(raw);
        const uintptr_t b = reinterpret_cast<uintptr_t>(output);
        if (!handle_ || !raw || !output || bytes != FrameBytes || capacity < FrameBytes ||
            ((a | b) & 63) || (a < b ? b - a : a - b) < FrameBytes) return ESP_H264_ERR_ARG;
        esp_h264_enc_in_frame_t in{};
        esp_h264_enc_out_frame_t out{};
        in.raw_data = {raw, FrameBytes};
        in.pts = pts90k;
        out.raw_data = {output, FrameBytes};
        auto result = esp_h264_enc_process(handle_, &in, &out);
        if (result != ESP_H264_ERR_OK || !out.length || out.length > FrameBytes) {
            stop();
            return result == ESP_H264_ERR_OK ? ESP_H264_ERR_FAIL : result;
        }
        written = out.length;
        return result;
    }

    bool stop() {
        if (!handle_) return true;
        // esp_h264 1.4.1 enc_del also closes the interrupt and DMA channels.
        if (esp_h264_enc_del(handle_) != ESP_H264_ERR_OK) return false;
        handle_ = nullptr;
        return true;
    }

private:
    esp_h264_enc_handle_t handle_ = nullptr;
};

using H264Encoder = SingleH264Encoder<CaptureProfile>;

}  // namespace FastBee::Camera::P4
