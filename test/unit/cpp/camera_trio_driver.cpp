// Host only. A real second thread runs the production task with a synthetic
// model and controllable barriers. It never touches a serial port or socket.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

static uint32_t expectedPts;
#include "fake_capture.h"
#include "camera/p4/PersonDetector.h"

using FastBee::Camera::P4::PersonDetector;
constexpr unsigned MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_SPIRAM = 4, MALLOC_CAP_8BIT = 8;
constexpr unsigned SOC_PSRAM_DMA_CAPABLE = 1, pdPASS = 1, tskIDLE_PRIORITY = 0;
static uint32_t dram = 512 * 1024, psram = 24 << 20;
static unsigned allocations = 0, frees = 0;
static bool denySample, denyTask, failModel, denyEntropy;
alignas(64) static uint8_t samples[2 * PersonDetector::Bytes];
static uint32_t heap_caps_get_free_size(unsigned caps) { return caps & MALLOC_CAP_INTERNAL ? dram : psram; }
static uint32_t heap_caps_get_largest_free_block(unsigned caps) { return heap_caps_get_free_size(caps); }
static void* heap_caps_aligned_alloc(unsigned align, size_t length, unsigned caps) {
    assert(align == 64 && (caps & MALLOC_CAP_SPIRAM));
    if (length == sizeof(samples) && denySample) return nullptr;
    ++allocations;
    if (length == sizeof(privateRgb)) return privateRgb;
    if (length == sizeof(encoded)) return encoded;
    assert(length == sizeof(samples));
    return samples;
}
static void heap_caps_free(void* p) {
    if (p == samples) for (uint8_t byte : samples) assert(!byte);
    else assert(p == privateRgb || p == encoded);
    ++frees;
}

static std::atomic<uint64_t> nowMs{1000};
static std::atomic<bool> holdLoading{false}, holdInfer{false}, holdCleanup{false}, unhealthy{false};
static std::atomic<unsigned> loads{0}, calls{0}, stops{0};
static uint8_t seen[64]{};
static const auto owner = std::this_thread::get_id();
static std::thread worker;
static uint64_t esp_timer_get_time() { return nowMs.load() * 1000; }
static uint32_t uxTaskGetStackHighWaterMark(void*) { return std::this_thread::get_id() == owner ? 16384 : 12345; }
static unsigned pdMS_TO_TICKS(unsigned n) { return n; }
static void vTaskDelay(unsigned ticks) { assert(ticks); std::this_thread::yield(); }
static void vTaskDelete(void*) { assert(std::this_thread::get_id() != owner); }
static unsigned xTaskCreate(void (*task)(void*), const char*, unsigned size, void* arg, unsigned, void*) {
    assert(size == 32768 && !worker.joinable());
    if (denyTask) return 0;
    worker = std::thread(task, arg);
    return pdPASS;
}
template<class Predicate>
static void until(Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
static bool loadModel() {
    assert(std::this_thread::get_id() != owner);
    ++loads;
    until([] { return !holdLoading.load(); });
    return !failModel;
}
static bool infer(uint8_t* data, bool& person) {
    assert(std::this_thread::get_id() != owner);
    assert((data == samples || data == samples + PersonDetector::Bytes) && calls.load() < sizeof(seen));
    const auto marker = data[0];
    seen[calls.load()] = marker;
    ++calls;
    until([] { return !holdInfer.load(); });
    for (size_t i = 0; i < PersonDetector::Bytes; ++i) assert(data[i] == marker);
    person = marker != 0;
    return !unhealthy.load();
}
static bool stopModel() {
    assert(std::this_thread::get_id() != owner);
    ++stops;
    until([] { return !holdCleanup.load(); });
    return true;
}
static unsigned entropyStarts, entropyStops;
static bool startEntropy() {
    assert(std::this_thread::get_id() == owner);
    ++entropyStarts;
    return !denyEntropy;
}
static void stopEntropy() {
    assert(std::this_thread::get_id() == owner);
    ++entropyStops;
}

namespace FastBee::Camera {
#include "camera_contracts.h"
struct NetworkLease {};
inline NetworkLease& networkLease() { static NetworkLease lease; return lease; }
struct ChannelConfig { bool video = false; unsigned hours = 1, threshold = 1; };
struct ChannelSettings { ChannelConfig config; };
struct CameraSettingsStore { bool load(ChannelSettings&, bool) const { return true; } };
struct ConfigTransaction { static std::recursive_mutex& mutex() { static std::recursive_mutex m; return m; } };
struct UartEventOrigin {};
struct SlotOwner {};
template<class, class, class> class CameraRuntime;
namespace Gb { struct EspDigestCrypto {}; }
namespace P4 {
template<class> struct CsiSource {
    bool openSlot() { return true; }
    bool closeSlot() { return true; }
    const char* devicePath() const { return "fixture"; }
};
}
struct Preview {
    bool on = false;
    unsigned offered = 0;
    void offer(const uint8_t* frame, unsigned bytes) {
        assert(returned == requiredReturns && frame == privateRgb && bytes == sizeof(rgb));
        assert(frame[0] == rgb[0] && frame[bytes - 1] == rgb[bytes - 1]);
        if (on) ++offered;
    }
};
inline Preview& localPreview() { static Preview p; return p; }
}

#include "camera/p4/CameraPlatform.h"

namespace {
using namespace FastBee::Camera;
using Port = P4::CameraPlatform<int>;
using Driver = P4::CameraDriver<Port, P4::VideoCapture::Layout::RGB565LE, true>;

struct Fixture {
    P4::CameraLimits policy{};
    ChannelSettings settings{};
    Port port{policy};
    Driver driver{port};
    bool live = false, armed = false;
    Fixture() {
        useRgb = true;
        policy.verified = policy.exclusiveCsi = policy.writableRgb565LE = policy.concurrentTrial = true;
        assert(!policy.concurrentVerified);
        policy.startModel = loadModel;
        policy.stopModel = stopModel;
        policy.infer = infer;
        policy.startEntropy = startEntropy;
        policy.stopEntropy = stopEntropy;
        for (auto& stage : policy.stages) {
            stage[0] = {192 << 10, 96 << 10, 48 << 10, 16 << 20, 8 << 20, 8192};
            stage[1] = {96 << 10, 48 << 10, 32 << 10, 8 << 20, 4 << 20, 4096};
        }
        assert(port.load(settings) && driver.verified(7));
    }
    void start(Stage s) {
        if (s == Stage::Encoder) assert(port.updateVideo(true));
        assert(driver.admit(s, false) && driver.start(s) && driver.admit(s, true));
        if (s == Stage::Encoder) live = true;
        if (s == Stage::Detection) armed = true;
    }
    void stop(Stage s) {
        until([&] { return driver.release(s); });
        if (s == Stage::Encoder) { live = false; assert(port.updateVideo(false)); }
        if (s == Stage::Detection) {
            armed = false;
            if (worker.joinable()) worker.join();
        }
    }
    void frame(uint8_t marker, FrameResult expected = FrameResult::Ready) {
        std::memset(rgb, marker, sizeof(rgb));
        AccessUnit unit;
        requiredReturns = returned + 1;
        expectedPts = uint32_t(nowMs.load() * 90);
        const unsigned previews = localPreview().offered;
        assert(driver.next(live, armed, expectedPts, unit) == expected);
        if (expected != FrameResult::DriverError) {
            assert(returned == requiredReturns);
            assert(localPreview().offered == previews + unsigned(localPreview().on));
        } else assert(localPreview().offered == previews);
        if (live && expected == FrameResult::Ready) assert(unit.data == encoded && unit.bytes == 1024);
        else assert(!unit.data && !unit.bytes);
    }
    ChannelStatus poll(uint64_t token = 7) {
        ChannelStatus status;
        status.events = port.person(token, status);
        return status;
    }
    ChannelStatus valid(unsigned count) {
        ChannelStatus status;
        until([&] { status = poll(); return status.samplesValid == count; });
        return status;
    }
    void finish() {
        if (armed) stop(Stage::Detection);
        if (live) stop(Stage::Encoder);
        localPreview().on = false;
        stop(Stage::Capture);
        assert(!worker.joinable() && opens == closes && allocations == frees);
    }
};

void orders() {
    int order[]{0, 1, 2};
    do {
        int release[]{0, 1, 2};
        do {
            // The marker journal is per run. Never reuse it until the
            // previous fixture has joined the inference worker.
            assert(!worker.joinable());
            calls.store(0);
            Fixture f;
            const int before = opens;
            f.start(Stage::Capture);
            for (int item : order) {
                if (!item) localPreview().on = true;
                else f.start(item == 1 ? Stage::Detection : Stage::Encoder);
                f.frame(0x17);
                if (f.armed) f.poll();
                nowMs += 500;
            }
            for (int item : release) {
                if (!item) localPreview().on = false;
                else f.stop(item == 1 ? Stage::Detection : Stage::Encoder);
                if (localPreview().on || f.live || f.armed) f.frame(0x23);
                nowMs += 500;
            }
            assert(opens == before + 1 && closes == before);
            f.finish();
            assert(calls.load() <= 5);
        } while (std::next_permutation(release, release + 3));
    } while (std::next_permutation(order, order + 3));
}

void latest() {
    Fixture f;
    holdLoading = holdInfer = true;
    localPreview().on = true;
    f.start(Stage::Capture);
    f.start(Stage::Encoder);
    f.start(Stage::Detection);
    until([] { return loads == 1; });
    f.frame(10);
    nowMs += 500;
    f.frame(20);
    assert(f.poll().inferencePending == 1);
    holdLoading = false;
    until([&] { f.poll(); return calls == 1; });
    assert(seen[0] == 20);
    nowMs += 500;
    f.frame(30);
    nowMs += 500;
    f.frame(40);
    auto held = f.poll();
    assert(held.inferencePending == 1 && !held.samplesValid && localPreview().offered == 4);
    holdInfer = false;
    auto status = f.valid(2);
    assert(calls == 2 && seen[1] == 40 && status.inferencePending == 0);
    assert(status.inferenceSampleAgeMs == 0 && status.inferenceStackFree == 12345 && status.modelStarts == 1);
    nowMs += 100;
    assert(f.poll().inferenceSampleAgeMs == 100 && f.poll().events == 0);
    f.finish();
}

void timeout() {
    Fixture f;
    f.start(Stage::Capture);
    f.start(Stage::Detection);
    holdInfer = true;
    f.frame(1);
    until([&] { f.poll(); return calls == 1; });
    nowMs += 3000;
    f.frame(2);
    auto status = f.poll();
    assert(status.inferencePending == 1 && !status.events && status.reason &&
           !std::strcmp(status.reason, "CAMERA_PERSON_TIMEOUT"));
    holdInfer = false;
    status = f.valid(1);
    assert(calls == 2 && seen[1] == 2 && !status.reason && status.presence == -1);
    unhealthy = true;
    for (unsigned i = 0; i < 3; ++i) {
        nowMs += 500;
        f.frame(3);
        until([&] { f.poll(); return calls == 3 + i; });
        // A completed new job must be collected before another is submitted.
        if (i == 2) until([&] { f.poll(); return !f.driver.admit(Stage::Detection, true); });
    }
    f.finish();
}

void rejoin() {
    Fixture f;
    f.start(Stage::Capture);
    f.start(Stage::Detection);
    f.start(Stage::Encoder);
    localPreview().on = true;
    holdInfer = holdCleanup = true;
    f.frame(8);
    until([&] { f.poll(); return calls == 1; });
    f.port.requestPersonReset();
    assert(!f.driver.release(Stage::Detection));
    f.armed = false;
    assert(!f.driver.start(Stage::Detection) && !f.poll().events);
    f.frame(9);
    holdInfer = false;
    until([] { return stops == 1; });
    assert(!f.driver.release(Stage::Detection) && !f.driver.admit(Stage::Detection, false));
    f.frame(10);
    holdCleanup = false;
    f.stop(Stage::Detection);
    f.start(Stage::Detection);
    assert(f.poll().inferenceSampleAgeMs == UINT32_MAX);
    nowMs += 500;
    f.frame(11);
    assert(!f.poll(8).events);
    auto fresh = f.valid(1);
    assert(fresh.presence == -1 && !fresh.events && calls == 2 && seen[1] == 11);
    f.finish();
}

void failure() {
    Fixture f;
    f.start(Stage::Capture);
    f.start(Stage::Encoder);
    localPreview().on = true;
    dram = 200 << 10;
    assert(!f.driver.admit(Stage::Detection, false));
    dram = 512 << 10;
    psram = (16 << 20) + PersonDetector::Bytes;
    assert(!f.driver.admit(Stage::Detection, false));
    psram = 24 << 20;
    denySample = true;
    assert(!f.driver.start(Stage::Detection));
    f.stop(Stage::Detection);
    denySample = false;
    denyTask = true;
    assert(!f.driver.start(Stage::Detection));
    f.stop(Stage::Detection);
    f.frame(30);
    denyTask = false;
    failModel = true;
    assert(f.driver.start(Stage::Detection));
    until([&] { return !f.driver.admit(Stage::Detection, true); });
    f.stop(Stage::Detection);
    f.frame(31);
    failModel = false;
    holdLoading = true;
    f.start(Stage::Detection);
    until([] { return loads == 2; });
    nowMs += 15000;
    assert(!f.driver.admit(Stage::Detection, true) && !f.driver.release(Stage::Detection));
    holdLoading = false;
    f.stop(Stage::Detection);
    f.start(Stage::Detection);
    f.frame(32);
    assert(!f.valid(1).events);
    f.finish();
}

void period() {
    Fixture f;
    f.start(Stage::Capture);
    f.start(Stage::Detection);
    ChannelStatus status;
    for (unsigned i = 1; i <= 13; ++i) {
        f.frame(i > 11);
        status = f.valid(i);
        nowMs += 500;
    }
    assert(status.count == 1 && (status.events & Presence::Enter));
    f.stop(Stage::Detection);
    f.start(Stage::Detection);
    assert(f.poll().count == 1);
    f.port.requestPersonReset();
    f.stop(Stage::Detection);
    f.start(Stage::Detection);
    assert(f.poll().count == 0);
    f.finish();
}

void entropy() {
    Fixture f;
    f.start(Stage::Capture);
    assert(f.port.supportsConcurrent() && !f.port.entropyReady() && !f.driver.admit(Stage::Encoder, false));
    denyEntropy = true;
    assert(!f.port.updateVideo(true) && !f.port.entropyReady());
    denyEntropy = false;
    f.start(Stage::Encoder);
    assert(f.port.updateVideo(true) && entropyStarts == 2);
    f.policy.concurrentTrial = false;
    assert(!f.driver.admit(Stage::Detection, false) && !f.driver.start(Stage::Detection));
    f.stop(Stage::Encoder);
    assert(f.port.updateVideo(false) && !f.port.entropyReady() && entropyStops == 1);
    f.start(Stage::Detection);
    assert(f.port.updateVideo(true) && !f.driver.admit(Stage::Encoder, false) && !f.driver.start(Stage::Encoder));
    assert(f.port.updateVideo(false));
    f.finish();
}

// Independent out-of-place reference, including rows where UYY/VYY
// overlap input. Exercise all 65536 colors and nonuniform chroma blocks.
void packedRows() {
    using P4::Detail::packRgb565LE;
    assert(!packRgb565LE(nullptr, sizeof(rgb)));
    assert(!packRgb565LE(privateRgb + 1, sizeof(rgb)));
    assert(!packRgb565LE(privateRgb, sizeof(rgb) - 1));
    for (unsigned i = 0; i < sizeof(rgb) / 2; ++i) {
        const unsigned word = (i * 40503u + 137u) & 65535u;
        rgb[2 * i] = uint8_t(word);
        rgb[2 * i + 1] = uint8_t(word >> 8);
    }
    std::memcpy(privateRgb, rgb, sizeof(rgb));
    assert(packRgb565LE(privateRgb, sizeof(rgb)));
    for (unsigned y = 0; y < 480; y += 2) {
        for (unsigned x = 0; x < 640; x += 2) {
            int red = 0, green = 0, blue = 0;
            const unsigned pos = y * 960 + x / 2 * 3;
            for (unsigned dy : {0u, 1u}) {
                for (unsigned dx : {0u, 1u}) {
                    const unsigned src = ((y + dy) * 640 + x + dx) * 2;
                    const int pixel = rgb[src] + 256 * rgb[src + 1];
                    const int r = (pixel / 2048) * 8 + (pixel / 8192);
                    const int g = (pixel / 32 % 64) * 4 + (pixel / 512 % 4);
                    const int b = (pixel % 32) * 8 + (pixel / 4 % 8);
                    red += r;
                    green += g;
                    blue += b;
                    const int luma = 16 + (66 * r + 129 * g + 25 * b + 128) / 256;
                    assert(privateRgb[pos + dy * 960 + 1 + dx] == luma);
                }
            }
            assert(privateRgb[pos] == (131584 - 38 * red - 74 * green + 112 * blue) / 1024);
            assert(privateRgb[pos + 960] == (131584 + 112 * red - 94 * green - 18 * blue) / 1024);
        }
    }
    constexpr size_t used = 640 * 480 * 3 / 2;
    assert(std::memcmp(privateRgb + used, rgb + used, sizeof(rgb) - used) == 0);
}

void io() {
    Fixture f;
    f.start(Stage::Capture);
    f.start(Stage::Encoder);
    f.start(Stage::Detection);
    localPreview().on = true;
    oversize = true;
    f.frame(5, FrameResult::EncoderError);
    assert(f.valid(1).inferenceSampleAgeMs == 0 && calls == 1);
    f.stop(Stage::Encoder);
    nowMs += 500;
    failAt = VIDIOC_QBUF;
    f.frame(6, FrameResult::DriverError);
    assert(!f.poll().inferencePending && calls == 1);
    failAt = 0;
    f.finish();
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "orders")) orders();
    else if (!std::strcmp(argv[1], "latest")) latest();
    else if (!std::strcmp(argv[1], "timeout")) timeout();
    else if (!std::strcmp(argv[1], "rejoin")) rejoin();
    else if (!std::strcmp(argv[1], "failure")) failure();
    else if (!std::strcmp(argv[1], "period")) period();
    else if (!std::strcmp(argv[1], "entropy")) entropy();
    else if (!std::strcmp(argv[1], "packed")) packedRows();
    else if (!std::strcmp(argv[1], "io")) io();
    else return 1;
}
