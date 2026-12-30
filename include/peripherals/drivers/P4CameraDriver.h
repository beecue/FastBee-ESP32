#pragma once

#include <cstring>
#include "camera/p4/VideoCapture.h"
#include "camera/p4/H264Encoder.h"
#include "core/CameraService.h"
#if FASTBEE_ENABLE_CAMERA_PERSON
#include "camera/p4/PersonDetector.h"
#endif

namespace FastBee::Camera::P4 {

namespace Detail {
struct Rgb {
    int r, g, b;

    static Rgb read(const uint8_t* p) noexcept {
        const unsigned word = p[0] | (unsigned(p[1]) << 8);
        const int r = word >> 11, g = (word >> 5) & 63, b = word & 31;
        return {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
    }

    uint8_t y() const noexcept { return 16 + ((66 * r + 129 * g + 25 * b + 128) >> 8); }
};

// Private DMA copy. Compress in place with BT.601 limited range and a
// 2x2 chroma average. Each four input bytes produce three output bytes.
inline bool packRgb565LE(uint8_t* frame, uint32_t size) noexcept {
    constexpr unsigned width = H264Encoder::Width, height = H264Encoder::Height;
    if (!frame || size != width * height * 2 || (reinterpret_cast<uintptr_t>(frame) & 63))
        return false;
    constexpr unsigned packedRow = 3 * width / 2;
    uint8_t* out = frame;
    for (unsigned row = 0; row < height; row += 2) {
        auto* top = frame + row * width * 2;
        auto* bottom = top + width * 2;
        // For the first two pairs, VYY would overwrite unread top pixels.
        // Compact it into the consumed part of the bottom row instead.
        // From row 4 onwards both writes trail the top read pointer.
        auto* vyy = out + packedRow;
        auto* lower = vyy > top ? bottom : vyy;
        for (unsigned i = 0; i < width / 2; ++i) {
            const auto a = Rgb::read(top + 4 * i), b = Rgb::read(top + 4 * i + 2);
            const auto c = Rgb::read(bottom + 4 * i), d = Rgb::read(bottom + 4 * i + 2);
            const int red = a.r + b.r + c.r + d.r, green = a.g + b.g + c.g + d.g;
            const int blue = a.b + b.b + c.b + d.b;
            constexpr int bias = 128 * 1024 + 512;
            *out++ = (bias - 38 * red - 74 * green + 112 * blue) >> 10;
            *out++ = a.y();
            *out++ = b.y();
            *lower++ = (bias + 112 * red - 94 * green - 18 * blue) >> 10;
            *lower++ = c.y();
            *lower++ = d.y();
        }
        if (vyy > top) std::memmove(vyy, bottom, packedRow);
        out += packedRow;
    }
    return true;
}
}  // namespace Detail

// Binding is the verified board/slot owner. It arbitrates buses, power and
// the single HW encoder, and supplies measured per-mode resource limits.
// Do not call a network adapter or write configuration from this driver.
template<class Binding, VideoCapture::Layout Layout = VideoCapture::Layout::Packed420,
         bool PicoSampling = false>
class CameraDriver {
    static_assert(Layout == VideoCapture::Layout::Packed420 || Layout == VideoCapture::Layout::RGB565LE);
#if FASTBEE_ENABLE_CAMERA_PERSON
    static_assert(!PicoSampling || (Layout == VideoCapture::Layout::RGB565LE &&
                  H264Encoder::Width == PersonDetector::Width && H264Encoder::Height == PersonDetector::Height));
#else
    static_assert(!PicoSampling, "Pico sampling requires camera person support");
#endif
public:
    static constexpr uint32_t CaptureBytes = Layout == VideoCapture::Layout::RGB565LE
        ? H264Encoder::Width * H264Encoder::Height * 2U : H264Encoder::FrameBytes;
    explicit CameraDriver(Binding& binding) : binding_(binding) {}
    bool verified(uint64_t revision) const {
        if (!binding_.verified(revision)) return false;
#if FASTBEE_ENABLE_CAMERA_PERSON
        if constexpr (PicoSampling) binding_.bindDetector(revision);
#endif
        return true;
    }
    bool tlsUsesPsram() const { return binding_.tlsUsesPsram(); }
    bool admit(Stage stage, bool allocated) const {
        if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
            if (stage == Stage::Capture && !allocated) {
                const auto available = resources();
                const auto remaining = floor(stage, true);
                if (!available.meets(remaining) || available.psramBlock < CaptureBytes ||
                    available.psram - remaining.psram < CaptureBytes) return false;
            }
        }
#if FASTBEE_ENABLE_CAMERA_PERSON
        if constexpr (PicoSampling) {
            if (stage == Stage::Encoder && !binding_.personDetector().canStream()) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            if (stage == Stage::Detection && output_ && !binding_.supportsConcurrent()) return false;
#endif
        }
#endif
        return binding_.admit(stage, allocated);
    }
    Resources resources() const { return binding_.resources(); }
    Resources floor(Stage stage, bool allocated) const { return binding_.floor(stage, allocated); }

    bool start(Stage stage) {
        switch (stage) {
            case Stage::Capture: {
                if (!binding_.openSlot()) return false;
                if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
                    if (!binding_.rgb565LEVerified() || input_) return false;
                    input_ = binding_.reserveCapture(CaptureBytes, 64);
                    if (!input_ || (reinterpret_cast<uintptr_t>(input_) & 63)) return false;
                } else if (!binding_.packed420Verified()) return false;
                return capture_.start(binding_.devicePath(), H264Encoder::Width, H264Encoder::Height, Layout);
            }
            case Stage::Encoder:
                if (output_) return false;
#if FASTBEE_ENABLE_CAMERA_PERSON
                if constexpr (PicoSampling) {
                    if (!binding_.personDetector().canStream()) return false;
                }
#endif
                output_ = binding_.reserveEncoder(H264Encoder::FrameBytes, 64);
                return output_ && !(reinterpret_cast<uintptr_t>(output_) & 63) &&
                       encoder_.start() == ESP_H264_ERR_OK;
            case Stage::Detection:
#if FASTBEE_ENABLE_CAMERA_PERSON
                if constexpr (PicoSampling) {
                    if (binding_.personDetector().active()) return false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
                    if (output_ && !binding_.supportsConcurrent()) return false;
#else
                    if (output_) return false;
#endif
                    return binding_.startDetection() && binding_.personDetector().active();
                } else return binding_.startDetection();
#else
                return false;
#endif
        }
        return false;
    }

    // The owner calls release even if start failed midway. Binding cleanup
    // must tolerate an unacquired resource and must never release another owner.
    bool release(Stage stage) {
        switch (stage) {
            case Stage::Capture:
                if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
                    if (input_ && !binding_.releaseCapture()) return false;
                    input_ = nullptr;
                }
                return capture_.stop() && binding_.closeSlot();
            case Stage::Encoder:
                if (!encoder_.stop() || !binding_.releaseEncoder()) return false;
                output_ = nullptr;
                return true;
            case Stage::Detection:
#if FASTBEE_ENABLE_CAMERA_PERSON
                if constexpr (PicoSampling) {
                    if (!binding_.personDetector().stop(true)) return false;
                }
                return binding_.stopDetection();
#else
                return true;
#endif
        }
        return false;
    }

    // Called once per scheduled capture. The detector may only copy a
    // downsampled latest sample here. No inference while a DMA frame is held.
    FrameResult next(bool live, bool detect, uint64_t pts, AccessUnit& unit) {
        unit = {};
#if !FASTBEE_ENABLE_CAMERA_PERSON
        if (detect) return FrameResult::Unavailable;
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        if (live && !output_) return FrameResult::Unavailable;
#else
        if ((!live && !detect) || (live && !output_)) return FrameResult::Unavailable;
#endif
        uint32_t length = 0;
        bool invalid = false;
        auto process = [&](uint8_t* raw, uint32_t size) noexcept {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
                localPreview().offer(raw, size);
                if (!live && !detect) return true;
            }
#endif
#if FASTBEE_ENABLE_CAMERA_PERSON
            if constexpr (PicoSampling) {
                if (detect) binding_.personDetector().offer(raw, size, pts);
                if (!live) return true;
            }
#endif
            if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
                if (!Detail::packRgb565LE(raw, size)) {
                    invalid = true;
                    return false;
                }
                size = H264Encoder::FrameBytes;
            }
#if FASTBEE_ENABLE_CAMERA_PERSON
            if constexpr (!PicoSampling) {
                if (detect) binding_.sample(raw, size, pts);
            }
#endif
            return !live || encoder_.encodePacked420(raw, size, output_, H264Encoder::FrameBytes,
                        static_cast<uint32_t>(pts), length) == ESP_H264_ERR_OK;
        };
        VideoCapture::Result result;
        if constexpr (Layout == VideoCapture::Layout::RGB565LE) {
            if (!input_) return FrameResult::Unavailable;
            // consume returns Consumed only after successful QBUF. CSI may
            // immediately reuse the borrowed frame, even during conversion.
            result = capture_.consume([&](uint8_t* raw, uint32_t size) noexcept {
                if (size != CaptureBytes || (reinterpret_cast<uintptr_t>(raw) & 63)) {
                    invalid = true;
                    return false;
                }
                std::memcpy(input_, raw, CaptureBytes);
                return true;
            });
            if (result == VideoCapture::Result::Consumed && !process(input_, CaptureBytes))
                result = VideoCapture::Result::Skipped;
        } else {
            result = capture_.consume(process);
        }
#if FASTBEE_ENABLE_CAMERA_PERSON
        if constexpr (PicoSampling) {
            if (result == VideoCapture::Result::DriverError || invalid) binding_.personDetector().discard();
        }
#endif
        switch (result) {
            case VideoCapture::Result::Consumed:
                if (live) unit = {output_, length};
                return FrameResult::Ready;
            case VideoCapture::Result::Timeout: return FrameResult::Timeout;
            case VideoCapture::Result::Skipped: return invalid ? FrameResult::Invalid : FrameResult::EncoderError;
            case VideoCapture::Result::InvalidFrame: return FrameResult::Invalid;
            default: return FrameResult::DriverError;
        }
    }

private:
    Binding& binding_;
    VideoCapture capture_;
    H264Encoder encoder_;
    uint8_t* input_ = nullptr;
    uint8_t* output_ = nullptr;
};

}  // namespace FastBee::Camera::P4
