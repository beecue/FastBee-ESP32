// Included by JcStill.cpp. The display and GB workers own distinct sessions.
// AudioService serializes microphone and camera reservations, including the
// complete lifetime of the CSI callback, its completion flag and both DMA pools.
namespace {
using GbEncoder = P4::SingleH264Encoder<P4::JcGbFrame>;
static_assert(frameIntervalMs * P4::JcGbFrame::Fps == 1000);
constexpr size_t gbBufferBytes = 2 * GbEncoder::FrameBytes;
static_assert(GbEncoder::FrameBytes % 128 == 0);
constexpr uint32_t cancelling = 1;
struct GbCapture {
    Session camera;
    GbEncoder encoder;
    uint8_t* buffer = nullptr;
    uint32_t sequence = cancelling;
    bool fault = false;  // Only read/written on the capture owner task.
    std::atomic<uint32_t> ticket{0}, displayed{0}, lastDisplayMs{0};
};
static GbCapture gb;

GbResult gbFail(const char* stage) {
    gb.fault = gbAllowed();
    gbCancel();
    Serial.printf("JC_V3_GB_CAPTURE_ERROR stage=%s\n", stage);
    return GbResult::Failed;
}

bool prepareGb() {
    constexpr unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    // Two CSI frames (including IDF's backup), packed input, encoded output,
    // reference frames and headroom for the display and packetizer.
    if (heap_caps_get_free_size(caps) < 2 * frameBytes + gbBufferBytes + 1536 * 1024 ||
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 64 * 1024 ||
        prepare(gb.camera) || !gbAllowed()) return false;
    gb.buffer = static_cast<uint8_t*>(heap_caps_aligned_alloc(128, gbBufferBytes, caps | MALLOC_CAP_DMA));
    return gb.buffer && gb.encoder.start() == ESP_H264_ERR_OK;
}
} // namespace

uint32_t gbTicket() { return gb.ticket.load(); }
bool gbActive() { return gbTicket() != 0; }
bool gbAllowed() { return gbTicket() > cancelling; }
bool gbFaulted() { return gb.fault; }

void gbCancel() {
    auto ticket = gbTicket();
    if (ticket > cancelling) gb.ticket.compare_exchange_strong(ticket, cancelling);
}

void gbPresented(uint32_t ticket) {
    if (ticket <= cancelling || ticket != gbTicket()) return;
    gb.lastDisplayMs.store(millis());
    gb.displayed.store(ticket);
}

bool gbStart(uint32_t now) {
    if (gbActive() || !AudioService::instance().reserveCamera()) return false;
    gb.fault = false;
    gb.camera.reserved = true;
    gb.camera.since = now;
    gb.camera.state = State::Idle;
    if (++gb.sequence <= cancelling) gb.sequence = cancelling + 1;
    gb.displayed.store(0);
    gb.ticket.store(gb.sequence);
    return true;
}

GbResult gbPoll(uint32_t now, uint64_t pts90k, const uint8_t*& data, size_t& size) {
    data = nullptr;
    size = 0;
    if (!gbAllowed()) return GbResult::Failed;
    auto& s = gb.camera;
    const auto age = uint32_t(now - s.since);
    if (AudioService::instance().capturing()) return gbFail("audio");
    // The moving stop control doubles as a display heartbeat. A frozen
    // screen cannot leave a live stream running indefinitely.
    if (gb.displayed.load() != gb.sequence)
        return age >= 4000 ? gbFail("display") : GbResult::Waiting;
    const auto lastDisplay = gb.lastDisplayMs.load();
    if (uint32_t(millis() - lastDisplay) >= 45000) return gbFail("stale-display");
    if (s.state == State::Idle) {
        if (!prepareGb()) return gbFail("prepare");
        s.state = State::Configure;
        s.since = now;
    } else if (s.state == State::Configure) {
        if (age >= 4000 || configure(s, now)) return gbFail("configure");
    } else if (age >= frameTimeoutMs) {
        return gbFail("timeout");
    } else if (s.state == State::Warmup || s.state == State::Live) {
        if (age >= (s.state == State::Warmup ? 220U : frameIntervalMs) &&
            !queueFrame(s, now)) return gbFail("receive");
    } else if (s.state == State::Wait) {
        const auto status = __atomic_load_n(&complete, __ATOMIC_ACQUIRE);
        if (!status) return GbResult::Waiting;
        if (status != 1 || esp_cache_msync(s.frame, frameBytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C) != ESP_OK)
            return gbFail("dma");
        P4::JcGbFrame::pack(s.frame, gb.buffer);
        if (!gbAllowed()) return GbResult::Failed;
        auto* encoded = gb.buffer + GbEncoder::FrameBytes;
        uint32_t written = 0;
        if (gb.encoder.encodePacked420(gb.buffer, GbEncoder::FrameBytes, encoded, GbEncoder::FrameBytes,
                                      uint32_t(pts90k), written) != ESP_H264_ERR_OK)
            return gbFail("encode");
        if (!gbAllowed()) return GbResult::Failed;
        if (uint32_t(millis() - s.since) >= frameTimeoutMs) return gbFail("late");
        s.state = State::Live;
        data = encoded;
        size = written;
        return GbResult::Frame;
    }
    return gbAllowed() ? GbResult::Waiting : GbResult::Failed;
}

bool gbStop() {
    if (!gbActive()) return true;
    gbCancel();
    const bool stopped = gb.encoder.stop();
    if (stopped && gb.buffer) {
        wipe(reinterpret_cast<uint16_t*>(gb.buffer), gbBufferBytes);
        heap_caps_free(gb.buffer);
        gb.buffer = nullptr;
    }
    // Quiesce the sensor even if the encoder must be deleted on a later
    // attempt. Retain the reservation until both drivers are completely off.
    if (!release(gb.camera, false, stopped) || !stopped) return false;
    gb.ticket.store(0);
    return true;
}
