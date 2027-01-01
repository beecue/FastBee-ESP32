// Exercise both real camera state machines with the same fake SCCB/CSI and
// a synchronous fake H.264 front end. No network, board or real frames.
#include <cassert>
#include <cstdint>
#include <cstring>
#define FASTBEE_JC_V3_GB 1
constexpr unsigned bytes = 640 * 368 * 3 / 2;
alignas(128) static uint8_t gbStorage[bytes * 2];
static bool gbAllocated, noGbBuffer, encoderOpen, openFail, delFail, encodeFail, cancelInEncoder;
static unsigned encodes;
using esp_h264_err_t = int;
using esp_h264_enc_handle_t = void*;
constexpr int ESP_H264_ERR_OK = 0, ESP_H264_ERR_ARG = 1, ESP_H264_ERR_FAIL = 2;
constexpr int ESP_H264_RAW_FMT_O_UYY_E_VYY = 4;
struct esp_h264_enc_cfg_hw_t {
    int pic_type, gop, fps;
    struct { int width, height; } res;
    struct { int bitrate, lo, hi; } rc;
};
struct Buffer { uint8_t* buffer; uint32_t len; };
struct esp_h264_enc_in_frame_t { Buffer raw_data; uint32_t pts; };
struct esp_h264_enc_out_frame_t { Buffer raw_data; uint32_t length; };
int esp_h264_enc_hw_new(esp_h264_enc_cfg_hw_t* cfg, void** handle) {
    assert(!encoderOpen && gbAllocated && cfg->res.width == 640 && cfg->res.height == 368);
    assert(cfg->pic_type == ESP_H264_RAW_FMT_O_UYY_E_VYY && cfg->fps == 5 && cfg->gop == 5);
    assert(cfg->rc.bitrate == 240000 && cfg->rc.lo == 22 && cfg->rc.hi == 46);
    *handle = gbStorage;
    return 0;
}
int esp_h264_enc_open(void*) { encoderOpen = !openFail; return openFail; }
int esp_h264_enc_del(void*) { if (delFail) return 1; encoderOpen = false; return 0; }
int esp_h264_enc_process(void*, esp_h264_enc_in_frame_t*, esp_h264_enc_out_frame_t*);

#include "jc_still.cpp"

int esp_h264_enc_process(void*, esp_h264_enc_in_frame_t* in, esp_h264_enc_out_frame_t* out) {
    assert(encoderOpen && gbAllocated && in->pts == 123);
    assert(in->raw_data.buffer == gbStorage && in->raw_data.len == bytes);
    assert(out->raw_data.buffer == gbStorage + bytes && out->raw_data.len == bytes);
    // Red and blue two-line bands sampled at the first and last source
    // pixels, with white everywhere else and limited-range black padding.
    for (unsigned y = 0; y < 368; ++y) {
        for (unsigned x = 0; x < 640; x += 2) {
            const auto* p = gbStorage + y * 960 + x * 3 / 2;
            if (y < 4 || y >= 364) assert(p[0] == 128 && p[1] == 16 && p[2] == 16);
            else if (y < 6) assert(p[0] == (y == 4 ? 90 : 240) && p[1] == 82 && p[2] == 82);
            else if (y >= 362) assert(p[0] == (y == 362 ? 240 : 110) && p[1] == 41 && p[2] == 41);
            else assert(p[0] == 128 && p[1] == 235 && p[2] == 235);
        }
    }
    ++encodes;
    if (cancelInEncoder) still::gbCancel();
    const uint8_t sentinel[] = {0, 0, 0, 1, 0x65};
    std::memcpy(out->raw_data.buffer, sentinel, sizeof(sentinel));
    out->length = sizeof(sentinel);
    return encodeFail;
}

int main() {
    using Result = still::GbResult;
    auto& audio = AudioService::instance();
    auto poll = [](unsigned ms, Result expected) {
        now += ms;
        const uint8_t* data = gbStorage;
        size_t length = 1;
        const auto result = still::gbPoll(now, (uint64_t(1) << 32) + 123, data, length);
        assert(result == expected);
        if (result == Result::Frame) assert(data == gbStorage + bytes && length == 5 && data[4] == 0x65);
        else assert(!data && !length);
        assert(!still::sharing() && !still::pixels());
    };
    auto stop = [&] {
        assert(still::gbStop() && still::gbStop());
        assert(!still::gbActive() && !still::gbAllowed() && !audio.camera && !owned);
        assert(!allocatedCsi && !allocations && !running && !streaming && !gbAllocated && !encoderOpen);
    };
    auto grant = [] {
        assert(still::gbStart(now));
        assert(still::gbActive() && still::gbAllowed() && !still::gbStart(now));
        still::gbPresented(still::gbTicket());
    };
    auto queuedFrame = [&] {
        grant();
        const auto target = queued + 1;
        for (unsigned i = 0; i < 200 && queued != target; ++i) poll(20, Result::Waiting);
        assert(queued == target && running && streaming && audio.camera && encoderOpen);
        assert(!preview && allocations == 1);
    };
    auto deliver = [&] {
        auto* pixels = static_cast<uint16_t*>(frame.buffer);
        std::memset(pixels, 0, frame.buflen);
        for (unsigned y = 0; y < 360; ++y)
            for (unsigned x = 0; x < 640; ++x)
                pixels[(4 + 2*y) * 1288 + 4 + 2*x] = y < 2 ? 0xf800 : y >= 358 ? 0x001f : 0xffff;
        callbacks.on_trans_finished(nullptr, &frame, cookie);
    };
    poll(0, Result::Failed);
    audio.busy = true; assert(!still::gbStart(now)); audio.busy = false;
    still::presented(1, 0, true);
    still::tap(still::Button::Monitor, 1, 0, now);
    assert(audio.camera && !still::gbStart(now) && still::close());
    assert(still::gbStart(now));
    const auto stale = still::gbTicket();
    still::gbCancel(); poll(10, Result::Failed); assert(!still::gbFaulted()); stop();
    const auto before = checks;
    assert(still::gbStart(now)); still::gbPresented(stale);
    poll(3999, Result::Waiting); poll(1, Result::Failed);
    assert(before == checks && !still::gbAllowed()); stop();
    available = 5 << 20; grant(); poll(10, Result::Failed); stop(); available = 8 << 20;
    noGbBuffer = true; grant(); poll(10, Result::Failed); stop(); noGbBuffer = false;
    openFail = true; grant(); poll(10, Result::Failed); stop(); openFail = false;
    queuedFrame();
    still::presented(1, 0, true);
    still::tap(still::Button::Monitor, 1, 0, now);
    assert(!preview && audio.camera && allocatedCsi);
    deliver(); poll(10, Result::Frame);
    poll(189, Result::Waiting); poll(1, Result::Waiting);
    deliver(); poll(10, Result::Frame); assert(encodes == 2);
    // Long play has no local monitor's 60 s cap while the panel is healthy.
    for (unsigned i = 0; i < 305; ++i) {
        if (i % 75 == 0) still::gbPresented(still::gbTicket());
        poll(190, Result::Waiting);
        callbacks.on_trans_finished(nullptr, &frame, cookie);
        poll(10, Result::Frame);
    }
    delFail = true; assert(!still::gbStop() && !running && gbAllocated && audio.camera);
    assert(!still::gbAllowed() && !still::gbStart(now)); delFail = false; stop();
    queuedFrame(); stopError = 7;
    assert(!still::gbStop() && running && allocations == 1 && !gbAllocated && audio.camera);
    stopError = 0; stop();
    queuedFrame(); poll(1500, Result::Failed); stop();
    queuedFrame(); --frame.received_size; deliver(); poll(10, Result::Failed); stop();
    queuedFrame(); deliver(); syncFail = true; poll(10, Result::Failed); syncFail = false; stop();
    queuedFrame(); deliver(); encodeFail = true; poll(10, Result::Failed); assert(still::gbFaulted()); encodeFail = false; stop();
    queuedFrame(); deliver(); cancelInEncoder = true; poll(10, Result::Failed); cancelInEncoder = false; stop();
    queuedFrame(); deliver(); still::gbCancel(); poll(10, Result::Failed); assert(!still::gbFaulted()); stop();
    queuedFrame(); audio.busy = true; poll(10, Result::Failed); audio.busy = false; stop();
    queuedFrame(); deliver(); poll(10, Result::Frame); stop();
}
