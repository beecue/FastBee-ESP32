// Host-only fault injection. Production headers also compile in the IDF probe.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <initializer_list>
#include <sys/time.h>
#include <unistd.h>

enum { VIDIOC_S_DQBUF_TIMEOUT = 1, VIDIOC_G_DQBUF_TIMEOUT, VIDIOC_G_FMT, VIDIOC_S_FMT,
       VIDIOC_REQBUFS, VIDIOC_QUERYBUF, VIDIOC_QBUF, VIDIOC_DQBUF, VIDIOC_STREAMON, VIDIOC_STREAMOFF };
enum { V4L2_BUF_FLAG_MAPPED = 1, V4L2_BUF_FLAG_ERROR = 2, V4L2_BUF_TYPE_VIDEO_CAPTURE = 3,
       V4L2_MEMORY_MMAP = 4, V4L2_PIX_FMT_YUV420 = 5, V4L2_PIX_FMT_RGB565 = 6 };
struct v4l2_buffer {
    unsigned type, memory, index, flags, bytesused, length;
    struct { uintptr_t userptr; } m;
};
struct v4l2_format {
    unsigned type;
    struct { struct { unsigned width, height, pixelformat; } pix; } fmt;
};
struct v4l2_requestbuffers { unsigned type, memory, count; };
static int opens, closes, returned, failAt, streamOff;
static bool badFrame, wrongTimeout, wrongWidth;
static timeval saved;
alignas(64) static uint8_t pixels[460800], encoded[460800];
alignas(64) static uint8_t rgb[614400], privateRgb[614400];
static int requiredReturns;
static bool recycleRgb;
static bool useRgb, wrongLayout, unaligned;
enum class Damage { None, Unmapped, Null, Short, Long, BadIndex, Io };
static Damage damage = Damage::None;
static bool closeError;
static int openDevice(const char*, int) { ++opens; return 7; }
static int closeDevice(int fd) { assert(fd == 7); ++closes; return closeError ? -1 : 0; }
static int control(int fd, int request, void* p) {
    assert(fd == 7);
    if (request == failAt) { errno = ETIMEDOUT; return -1; }
    auto* buf = static_cast<v4l2_buffer*>(p);
    switch (request) {
        case VIDIOC_S_DQBUF_TIMEOUT: saved = *static_cast<timeval*>(p); break;
        case VIDIOC_G_DQBUF_TIMEOUT:
            if (!wrongTimeout) *static_cast<timeval*>(p) = saved;
            break;
        case VIDIOC_G_FMT:
            static_cast<v4l2_format*>(p)->fmt.pix = {wrongWidth ? 320U : 640U, 480,
                useRgb && !wrongLayout ? V4L2_PIX_FMT_RGB565 : V4L2_PIX_FMT_YUV420};
            break;
        case VIDIOC_S_FMT:
            assert(static_cast<v4l2_format*>(p)->fmt.pix.pixelformat ==
                   (useRgb ? V4L2_PIX_FMT_RGB565 : V4L2_PIX_FMT_YUV420));
            break;
        case VIDIOC_REQBUFS: assert(static_cast<v4l2_requestbuffers*>(p)->count == 3); break;
        case VIDIOC_QUERYBUF: buf->length = useRgb ? sizeof(rgb) : sizeof(pixels); break;
        case VIDIOC_QBUF:
            ++returned;
            if (recycleRgb) {
                assert(rgb[0] == 0 && rgb[1] == 0xf8 && privateRgb[1] == 0xf8);
                rgb[1] = 0;
            }
            break;
        case VIDIOC_DQBUF:
            if (damage == Damage::Io) { errno = EIO; return -1; }
            buf->flags = badFrame ? V4L2_BUF_FLAG_ERROR : V4L2_BUF_FLAG_MAPPED;
            buf->bytesused = useRgb ? sizeof(rgb) : sizeof(pixels);
            buf->m.userptr = reinterpret_cast<uintptr_t>(useRgb ? rgb : pixels) + unaligned;
            if (damage == Damage::Unmapped) buf->flags = 0;
            if (damage == Damage::Null) buf->m.userptr = 0;
            if (damage == Damage::Short) --buf->bytesused;
            if (damage == Damage::Long) ++buf->bytesused;
            if (damage == Damage::BadIndex) buf->index = 3;
            break;
        case VIDIOC_STREAMOFF: ++streamOff; break;
    }
    return 0;
}

#define open openDevice
#define close closeDevice
#define ioctl control
#include "camera/p4/VideoCapture.h"
#undef open
#undef close
#undef ioctl

enum esp_h264_err_t { ESP_H264_ERR_OK, ESP_H264_ERR_ARG, ESP_H264_ERR_FAIL };
enum { ESP_H264_RAW_FMT_O_UYY_E_VYY = 1 };
using esp_h264_enc_handle_t = void*;
struct esp_h264_enc_cfg_hw_t {
    int pic_type;
    struct { unsigned width, height; } res;
    unsigned fps, gop;
    struct { unsigned bitrate, qp_min, qp_max; } rc;
};
struct Packet { uint8_t* buffer; uint32_t len; };
struct esp_h264_enc_in_frame_t { Packet raw_data; uint32_t pts; };
struct esp_h264_enc_out_frame_t { Packet raw_data; uint32_t length; };
static unsigned deleted;
static bool failOpen, oversize;
static esp_h264_err_t esp_h264_enc_hw_new(esp_h264_enc_cfg_hw_t* cfg, void** out) {
    assert(cfg->pic_type == ESP_H264_RAW_FMT_O_UYY_E_VYY && cfg->res.width == 640 &&
           cfg->res.height == 480 && cfg->fps == 15 && cfg->rc.bitrate == 1000000);
    *out = &deleted;
    return ESP_H264_ERR_OK;
}
static esp_h264_err_t esp_h264_enc_open(void*) { return failOpen ? ESP_H264_ERR_FAIL : ESP_H264_ERR_OK; }
static esp_h264_err_t esp_h264_enc_del(void*) { ++deleted; return ESP_H264_ERR_OK; }
static esp_h264_err_t esp_h264_enc_process(void*, esp_h264_enc_in_frame_t* in, esp_h264_enc_out_frame_t* out) {
    assert(!useRgb || returned == requiredReturns);
    assert(in->raw_data.buffer == (useRgb ? privateRgb : pixels) && in->raw_data.len == sizeof(pixels) && in->pts == 6000);
    assert(out->raw_data.buffer == encoded);
    out->length = oversize ? out->raw_data.len + 1 : 1024;
    return ESP_H264_ERR_OK;
}
#include "camera/p4/H264Encoder.h"
#include "peripherals/drivers/P4CameraDriver.h"
#include <cstring>

namespace {
using namespace FastBee::Camera;
struct Binding {
    bool reserved = false;
    bool detectorReady = true;
    unsigned samples = 0;
    bool verified(uint64_t revision) const { return revision == 42; }
    bool tlsUsesPsram() const { return true; }
    bool admit(Stage, bool) const { return true; }
    bool shouldEnable(const char*) const { return true; }
    Resources resources() const { return {80000, 64000, 4096, 3000000, 500000, 4096}; }
    Resources floor(Stage, bool) const { return resources(); }
    bool openSlot() { return true; }
    bool closeSlot() { assert(!reserved); return true; }
    bool packed420Verified() const { return true; }
    const char* devicePath() const { return "fixture"; }
    uint8_t* reserveEncoder(uint32_t bytes, unsigned alignment) {
        assert(!reserved && bytes == sizeof(encoded) && alignment == 64);
        reserved = true;
        return encoded;
    }
    bool releaseEncoder() { reserved = false; return true; }
    bool startDetection() { return detectorReady; }
    bool stopDetection() { return true; }
    void sample(uint8_t* raw, uint32_t length, uint64_t) {
        assert(raw == (useRgb ? privateRgb : pixels) && length == sizeof(pixels));
        ++samples;
    }
};

struct RgbStorage : Binding {
    bool held = false, noMemory = false, misaligned = false;
    Resources available{80000, 64000, 4096, 3614400, 614400, 4096};
    Resources resources() const { return available; }
    uint8_t* reserveCapture(uint32_t bytes, unsigned alignment) {
        assert(!held && bytes == sizeof(privateRgb) && alignment == 64);
        if (noMemory) return nullptr;
        held = true;
        return privateRgb + misaligned;
    }
    bool releaseCapture() { assert(held); held = false; return true; }
    bool closeSlot() { assert(!held); return Binding::closeSlot(); }
};

#if FASTBEE_ENABLE_CAMERA_PERSON
void detectorPipeline() {
    struct DetectorBinding : RgbStorage {
        bool rgb565LEVerified() const { return true; }
        P4::PersonDetector detector;
        P4::PersonDetector& personDetector() { return detector; }
        bool startDetection() {
            alignas(64) static uint8_t sample[P4::PersonDetector::Bytes];
            return detector.start(42, sample, sizeof(sample), 24, 3, 1500);
        }
        bool stopDetection() { return !detector.active(); }
    } binding;
    using Driver = P4::CameraDriver<DetectorBinding, P4::VideoCapture::Layout::RGB565LE, true>;
    Driver driver(binding);
    useRgb = true;
    assert(driver.start(Stage::Capture) && driver.start(Stage::Detection));
    assert(!driver.admit(Stage::Encoder, false) && !driver.start(Stage::Encoder) && !binding.reserved);
    std::memset(rgb, 0x17, sizeof(rgb));
    const int before = returned;
    AccessUnit unit;
    unsigned runs = 0;
    uint64_t now = 1000;
    auto clock = [&] { return now; };
    auto infer = [&](const uint8_t* sample, bool& occupied) {
        assert(sample != rgb && sample[0] == 0x17 && returned == before + 1);
        ++runs;
        occupied = true;
        return true;
    };
    assert(driver.next(false, true, 90000, unit) == FrameResult::Ready);
    assert(rgb[0] == 0x17 && !binding.samples && !unit.data);
    std::memset(rgb, 0x23, sizeof(rgb));
    assert(binding.detector.process(42, infer, clock).valid && runs == 1);
    failAt = VIDIOC_QBUF;
    now += 500;
    assert(driver.next(false, true, 135000, unit) == FrameResult::DriverError);
    assert(!binding.detector.process(42, infer, clock).valid && runs == 1);
    failAt = 0;
    assert(driver.release(Stage::Detection) && driver.release(Stage::Capture));
    assert(driver.admit(Stage::Encoder, false) && opens == closes);
    useRgb = false;
}
#endif

void rgbPipeline() {
    struct RgbBinding : RgbStorage {
        bool verifiedRgb = false;
        bool rgb565LEVerified() const { return verifiedRgb; }
    } binding;
    using Driver = P4::CameraDriver<RgbBinding, P4::VideoCapture::Layout::RGB565LE>;
    static_assert(Driver::CaptureBytes == sizeof(rgb));
    Driver driver(binding);
    useRgb = true;
    assert(!driver.start(Stage::Capture) && driver.release(Stage::Capture));
    binding.verifiedRgb = true;
    assert(driver.admit(Stage::Capture, false));
    --binding.available.psramBlock;
    assert(!driver.admit(Stage::Capture, false));
    ++binding.available.psramBlock;
    --binding.available.psram;
    assert(!driver.admit(Stage::Capture, false));
    ++binding.available.psram;
    binding.noMemory = true;
    assert(!driver.start(Stage::Capture) && driver.release(Stage::Capture) && !binding.held);
    binding.noMemory = false;
    binding.misaligned = true;
    assert(!driver.start(Stage::Capture) && driver.release(Stage::Capture) && !binding.held);
    binding.misaligned = false;
    wrongLayout = true;
    assert(!driver.start(Stage::Capture) && driver.release(Stage::Capture) && opens == closes);
    wrongLayout = false;
    assert(driver.start(Stage::Capture) && driver.start(Stage::Encoder));
    AccessUnit unit;
    oversize = false;
    int before = returned;
    unaligned = true;
    assert(driver.next(true, false, 6000, unit) == FrameResult::Invalid && !unit.data && returned == before + 1);
    unaligned = false;
    assert(!P4::Detail::packRgb565LE(rgb, sizeof(rgb) - 1));
    // Alternating 2x2 blocks of red and black/white. Check every row to
    // catch overlap bugs when the in-place destination reaches source pixels.
    for (unsigned row = 0; row < 480; ++row) {
        for (unsigned x = 0; x < 640; x += 4) {
            auto* p = rgb + (row * 640 + x) * 2;
            p[0] = p[2] = 0;
            p[1] = p[3] = 0xf8;
            std::memset(p + 4, row % 2 ? 255 : 0, 4);
        }
    }
    requiredReturns = returned + 1;
    recycleRgb = true;
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(driver.start(Stage::Detection));
    assert(driver.next(true, true, 6000, unit) == FrameResult::Ready && binding.samples == 1);
    assert(driver.release(Stage::Detection));
#else
    assert(!driver.start(Stage::Detection));
    assert(driver.next(false, true, 6000, unit) == FrameResult::Unavailable);
    assert(driver.next(true, false, 6000, unit) == FrameResult::Ready && !binding.samples);
#endif
    recycleRgb = false;
    assert(unit.data == encoded && unit.bytes == 1024 && returned == before + 2);
    constexpr uint8_t expected[][6] = {{90,82,82,128,16,16}, {240,82,82,128,235,235}};
    for (unsigned row = 0; row < 480; ++row)
        for (unsigned x = 0; x < 960; x += 6)
            assert(!std::memcmp(privateRgb + row * 960 + x, expected[row % 2], 6));
    failAt = VIDIOC_QBUF;
    requiredReturns = returned + 1;
    assert(driver.next(true, false, 6000, unit) == FrameResult::DriverError && !unit.data);
    assert(privateRgb[0] == rgb[0] && privateRgb[1] == rgb[1]);
    failAt = 0;
    assert(driver.release(Stage::Encoder) && driver.release(Stage::Capture));
    assert(opens == closes && !binding.reserved && !binding.held);
    assert(driver.start(Stage::Capture) && driver.release(Stage::Capture) && !binding.held);
    useRgb = false;
}

void pipeline() {
    static Binding binding;
    static P4::CameraDriver<Binding> driver(binding);
    auto& service = CameraService<decltype(driver), Binding>::instance(driver, binding);
    assert(service.observe() && service.bind(42));
    auto clock = []() { return 100U; };
    unsigned sent = 0;
    int before = 0;
    auto sink = [&](const uint8_t* packet, size_t length) {
        assert(returned == before + 1 && length > 12 && packet[0] == 0x80);
        ++sent;
        return true;
    };
    constexpr uint8_t key[] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,0x80};
    std::memcpy(encoded, key, sizeof(key));
    oversize = false;
    assert(service.pump(42, 0, 0, clock, sink).frame == FrameResult::Unavailable);
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(service.arm(42, 100));
    const auto local = service.pump(42, 0, 0, clock, sink);
    assert(local.frame == FrameResult::Ready && !local.offeredToMux && binding.samples == 1);
#endif
    assert(service.invite(42, 5, 100) == Uplink::Result::Accepted);
    assert(service.answer(5, 100));
    assert(!service.pump(42, 5, 6000, clock, sink).offeredToMux && sent == 0);
    assert(service.ack(5, 100, 99, 96, 0, 0));
    before = returned;
    const auto step = service.pump(42, 5, 6000, clock, sink);
    assert(step.frame == FrameResult::Ready && step.offeredToMux);
    assert(step.media == PsRtp::Result::Sent && sent == 1);
    oversize = true;
    const auto failed = service.pump(42, 5, 6000, clock, sink);
    assert(failed.frame == FrameResult::EncoderError && !binding.reserved && sent == 1);
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(service.detecting() && binding.samples == 3);
#endif
    service.disable(101);
    assert(opens == closes && !binding.reserved);
#if FASTBEE_ENABLE_CAMERA_PERSON
    unsigned now = 200;
    auto capture = [&](int failure) {
        failAt = failure;
        const auto result = service.pump(42, 0, 90ULL * now, [&] { return now; }, sink);
        failAt = 0;
        now += 100;
        return result.frame;
    };
    assert(service.arm(42, now));
    now += 3000;
    assert(capture(VIDIOC_DQBUF) == FrameResult::Timeout);
    assert(!service.detecting() && opens == closes && service.takeHealthEvents() == (1U << 6));
    binding.detectorReady = false;
    assert(!service.arm(42, now) && opens == closes && !service.takeHealthEvents());
    binding.detectorReady = true;
    assert(service.arm(42, now));
    assert(capture(0) == FrameResult::Ready && capture(0) == FrameResult::Ready);
    assert(capture(VIDIOC_DQBUF) == FrameResult::Timeout);
    assert(capture(0) == FrameResult::Ready && capture(0) == FrameResult::Ready);
    assert(!service.takeHealthEvents());
    assert(capture(0) == FrameResult::Ready && service.takeHealthEvents() == (1U << 7));
    service.disable(now);
    assert(opens == closes && !service.takeHealthEvents());
#endif
}
}  // namespace

static void rgbFaults() {
    using namespace FastBee::Camera::P4;
    using R = VideoCapture::Result;
    VideoCapture capture;
    useRgb = true;
    auto start = [&] { return capture.start("fixture", 640, 480, VideoCapture::Layout::RGB565LE); };
    unsigned frames = 0;
    auto read = [&](uint8_t* data, uint32_t size) noexcept {
        assert(data == rgb && size == sizeof(rgb));
        ++frames;
        return true;
    };
    assert(start());
    for (auto fault : {Damage::Unmapped, Damage::Null, Damage::Short, Damage::Long}) {
        damage = fault;
        const int before = returned;
        assert(capture.consume(read) == R::InvalidFrame && returned == before + 1 && !frames);
    }
    for (auto fault : {Damage::BadIndex, Damage::Io}) {
        damage = fault;
        const int before = returned;
        assert(capture.consume(read) == R::DriverError);
        damage = Damage::None;
        assert(capture.consume(read) == R::DriverError && !frames && returned == before);
        assert(capture.stop() && opens == closes && start());
    }
    assert(capture.consume(read) == R::Consumed && frames == 1);
    // A failed close may have recycled the fd. Do not close or borrow it again.
    const int before = closes;
    closeError = true;
    assert(!capture.stop() && !capture.stop() && !start() && closes == before + 1 && opens == closes);
    closeError = false;
    useRgb = false;
}

int main() {
    using namespace FastBee::Camera::P4;
    using R = VideoCapture::Result;
    VideoCapture capture;
    H264Encoder codec;
    auto start = [&] { return capture.start("fixture", 640, 480, true); };
    assert(!capture.start("fixture", 640, 480, false) && opens == 0);
    for (int i = 1; i <= VIDIOC_STREAMON; ++i) {
        if (i == VIDIOC_DQBUF) continue;
        failAt = i;
        assert(!start() && opens == closes);
    }
    failAt = 0;
    wrongTimeout = true;
    assert(!start() && opens == closes);
    wrongTimeout = false;
    wrongWidth = true;
    assert(!start() && opens == closes);
    wrongWidth = false;
    failOpen = true;
    assert(codec.start() == ESP_H264_ERR_FAIL && deleted == 1);
    failOpen = false;
    assert(start() && codec.start() == ESP_H264_ERR_OK && saved.tv_usec == 200000);
    uint32_t n = 1;
    assert(codec.encodePacked420(pixels, sizeof(pixels), pixels, sizeof(pixels), 0, n) == ESP_H264_ERR_ARG && !n);
    auto encode = [&](uint8_t* raw, uint32_t length) noexcept {
        assert(!capture.stop());
        return codec.encodePacked420(raw, length, encoded, sizeof(encoded), 6000, n) == ESP_H264_ERR_OK;
    };
    returned = 0;
    failAt = VIDIOC_DQBUF;
    assert(capture.consume(encode) == R::Timeout && returned == 0);
    failAt = 0;
    badFrame = true;
    assert(capture.consume(encode) == R::InvalidFrame && returned == 1);
    badFrame = false;
    assert(capture.consume(encode) == R::Consumed && returned == 2 && n == 1024);
    oversize = true;
    assert(capture.consume(encode) == R::Skipped && returned == 3 && !n && deleted == 2);
    failAt = VIDIOC_QBUF;
    assert(capture.consume(encode) == R::DriverError);
    failAt = VIDIOC_STREAMOFF;
    assert(!capture.stop() && !start());
    failAt = 0;
    assert(capture.stop() && closes == opens && streamOff == 1 && codec.stop() && deleted == 2);
    pipeline();
    rgbPipeline();
    rgbFaults();
#if FASTBEE_ENABLE_CAMERA_PERSON
    detectorPipeline();
#endif
}
