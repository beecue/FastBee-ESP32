// Real audio worker and ES8311 driver over deterministic task, I2C and I2S fakes.
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include "core/AudioService.h"

using String = std::string;
using FastBee::AudioService;
static uint32_t nowMs, availableBlock = 65536;
static uint32_t millis() { return nowMs; }
static void delay(uint32_t ms) { nowMs += ms; }
static int writes, ampStarts, releases, taskStarts;
static int taskExits, channelsCreated, channelsDeleted, busClaims, busReleases;
static bool taskLive;
enum class Fault { None, Allocate, Enable, Amplifier, Write, Stall, Stop, Cleanup };
static Fault fault = Fault::None;
static const int16_t* expectedPcm;
static size_t expectedSamples, emittedSamples;
static unsigned expectedVolume;
static bool phraseTiming, mutePhrase, interruptPhrase;
static uint32_t ampAt;
static uint8_t regs[256];
static bool stuckMute;
static int16_t inputSample = -12000;
static bool leased, ampActive, busHeld, i2sAllocated;
static bool failTask, failLease, badId, shortWrite, cancelWrite, cancelWithAmp, failRelease;
enum class Capture { Finish, ShortRead, LostHold, Timeout, RevokeInit, Revoke, Alarm, Mute, RevokePlayback };
static Capture scenario = Capture::Finish;
static uint32_t captureId;
static bool rx, clipLeased, failClip, adcConfigured;
#if FASTBEE_BOARD_JC1060P470C
static int corruptAdc = -1;
#endif
static int reads, clipFrees, samplePeak;
static int16_t clipMemory[80000];
constexpr uint32_t MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
static uint32_t heap_caps_get_free_size(uint32_t caps) { assert(caps == 3); return 524288; }
static uint32_t heap_caps_get_largest_free_block(uint32_t caps) { assert(caps == 3); return 262144; }
static void* heap_caps_malloc(size_t bytes, uint32_t caps) {
    assert(!clipLeased && bytes == sizeof(clipMemory) && caps == 3);
    if (failClip) return nullptr;
    clipLeased = true;
    memset(clipMemory, 1, bytes);
    return clipMemory;
}
static void heap_caps_free(void* data) {
    assert(clipLeased && data == clipMemory);
    for (const auto value : clipMemory) assert(value == 0);
    clipLeased = false;
    ++clipFrees;
}
constexpr int pdPASS = 1, ESP_OK = 0;
static int xTaskCreate(void (*run)(void*), const char*, unsigned, void* arg, int, void*) {
    ++taskStarts;
    if (failTask) return 0;
    assert(!taskLive);
    taskLive = true;
    run(arg);
    assert(!taskLive);
    return pdPASS;
}
static void vTaskDelete(void*) { assert(taskLive); taskLive = false; ++taskExits; }
namespace FastBee {
struct MemoryBudget {
    static uint32_t dram8Free() { return 65536; }
    static uint32_t dram8Largest() { return availableBlock; }
};
struct OsptekPca9557 {
    enum class Role { Audio };
    static OsptekPca9557& instance() { static OsptekPca9557 p; return p; }
    bool acquire(void*, Role, String&) {
        assert(!leased);
        return leased = !failLease;
    }
    bool initialize(void*) { assert(leased); ampActive = false; return true; }
    bool write(void*, int mask, int value) {
        assert(!rx && leased && mask == 0x20 && value == mask && writes > 0);
        if (fault == Fault::Amplifier) return false;
        ampActive = true;
        ampAt = nowMs;
        assert(regs[4] == 0x20 && regs[0x0E] == 0x62 && regs[0x12] == 0);
        assert(regs[0x31] == 0 && regs[0x32] == 0xBF);
        ++ampStarts;
        return true;
    }
    bool release(void*) {
        assert(leased);
        ++releases;
        if (failRelease) return false;
        leased = ampActive = false;
        return true;
    }
};
struct I2CBusLock {
    explicit I2CBusLock(int) {}
    bool locked() { return true; }
};
enum class ResourceConsumerRole { Peripheral };
struct TwoWire {
    int reg = -1;
    void beginTransmission(int addr) { assert(addr == 0x18 && busHeld); reg = -1; }
    size_t write(int value) {
        if (reg < 0) {
            reg = value;
            return 1;
        }
        regs[reg] = value;
        if (reg == 0x14) {
            assert(rx && clipLeased && value == 0x1A);
            adcConfigured = true;
        }
        return 1;
    }
    int endTransmission(bool = true) { return 0; }
    int requestFrom(int addr, int count) { assert(addr == 0x18 && count == 1); return 1; }
    int available() { return 1; }
    int read() {
#if FASTBEE_BOARD_JC1060P470C
        if (rx && (reg == 0x0A || reg == 0x14 || reg == 0x17))
            return reg == corruptAdc ? 0 : regs[reg];
#endif
        if (!rx && (reg == 0x12 || reg == 0x31 || reg == 0x32))
            return stuckMute && reg == 0x31 ? 0x60 : regs[reg];
        assert(reg == 0xFD || reg == 0xFE);
        return badId ? 0 : reg == 0xFD ? 0x83 : 0x11;
    }
};
struct I2CBusManager {
    static I2CBusManager& instance() { static I2CBusManager m; return m; }
    bool acquire(void*, int sda, int scl, int hz, String&, ResourceConsumerRole, const char*) {
#if FASTBEE_BOARD_JC1060P470C
        assert(leased && !busHeld && sda == 7 && scl == 8 && hz == 100000);
#else
        assert(leased && !busHeld && sda == 5 && scl == 4 && hz == 100000);
#endif
        ++busClaims;
        busHeld = true;
        return true;
    }
    bool claimAddress(void*, int addr, String&) { return busHeld && addr == 0x18; }
    bool ownsAddress(void*, int addr) { return busHeld && addr == 0x18; }
    TwoWire* wire(void*) { static TwoWire w; return &w; }
    bool release(void*, int) {
        assert(busHeld);
        if (fault == Fault::Cleanup) return false;
        ++busReleases;
        busHeld = false;
        return true;
    }
};
}

using i2s_chan_handle_t = void*;
struct i2s_chan_config_t { int dma_desc_num, dma_frame_num; bool auto_clear; };
struct i2s_std_config_t { int clk_cfg, slot_cfg; struct { int mclk, bclk, ws, dout, din; } gpio_cfg; };
constexpr int GPIO_NUM_40 = 40, GPIO_NUM_41 = 41, GPIO_NUM_42 = 42, GPIO_NUM_2 = 2, GPIO_NUM_1 = 1, I2S_GPIO_UNUSED = -1;
#define I2S_CHANNEL_DEFAULT_CONFIG(port, role) {}
#define I2S_STD_CLK_DEFAULT_CONFIG(hz) (hz)
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(width, mode) 2
static int i2s_new_channel(i2s_chan_config_t* config, void** out, void** in) {
    assert((!out != !in) && !i2sAllocated && config->dma_desc_num == 3 && config->dma_frame_num == 80);
    if (fault == Fault::Allocate) return 1;
    ++channelsCreated;
    rx = in != nullptr;
    assert(!rx || (clipLeased && !ampActive));
    adcConfigured = false;
    i2sAllocated = true;
    *(rx ? in : out) = &i2sAllocated;
    return ESP_OK;
}
static int i2s_channel_init_std_mode(void*, const i2s_std_config_t* config) {
    const auto& p = config->gpio_cfg;
#if FASTBEE_BOARD_JC1060P470C
    assert(config->clk_cfg == 16000 && p.mclk == 13 && p.bclk == 12 && p.ws == 10);
    assert(p.dout == (rx ? -1 : 9) && p.din == (rx ? 48 : -1));
#else
    assert(config->clk_cfg == 16000 && p.mclk == 40 && p.bclk == 41 && p.ws == 42);
    assert(p.dout == (rx ? -1 : 2) && p.din == (rx ? 1 : -1));
#endif
    return ESP_OK;
}
static int i2s_channel_enable(void*) {
    if (fault == Fault::Enable) return 1;
    if (rx && scenario == Capture::RevokeInit) AudioService::instance().revokeLocalMic();
    return ESP_OK;
}
static int i2s_channel_disable(void*) { return fault == Fault::Cleanup ? 1 : ESP_OK; }
static int i2s_del_channel(void*) { assert(i2sAllocated); ++channelsDeleted; i2sAllocated = false; return ESP_OK; }
static int i2s_channel_read(void*, int16_t* frames, size_t bytes, size_t* received, int timeout) {
    auto& audio = AudioService::instance();
    assert(clipLeased && adcConfigured && rx && i2sAllocated && !ampActive && bytes == 320 && timeout == 25);
    assert(audio.capturing() && !strcmp(audio.toneState(), "recording"));
    assert(!audio.holdLocalCapture(captureId + 1) && !audio.finishLocalCapture(captureId + 1));
    for (int i = 0; i < 160; i += 2) {
        frames[i] = 100;
        frames[i + 1] = inputSample;
    }
    *received = scenario == Capture::ShortRead ? bytes - 2 : bytes;
    ++reads;
    nowMs += 5;
    if (scenario == Capture::Revoke) audio.revokeLocalMic();
    else if (scenario == Capture::Mute) audio.setMuted(true);
    else if (scenario == Capture::Alarm) assert(audio.requestAlert() && !audio.requestAlert());
    else if (scenario == Capture::LostHold) {
        nowMs += 1200;
        assert(!audio.holdLocalCapture(captureId) && !audio.finishLocalCapture(captureId));
    } else if (scenario == Capture::Timeout) {
        if (reads % 40 == 0) audio.holdLocalCapture(captureId);
    } else if (reads == 2) {
        assert(audio.finishLocalCapture(captureId));
        assert(!audio.finishLocalCapture(captureId) && !audio.holdLocalCapture(captureId));
    }
    return ESP_OK;
}
static int i2s_channel_write(void*, const int16_t* frames, size_t bytes, size_t* sent, int timeout) {
    assert(!rx && !adcConfigured && i2sAllocated && bytes == 320 && timeout == 25 && !AudioService::instance().requestTone());
    for (int i = 0; i < 160; i += 2) {
        assert(frames[i] == frames[i+1]);
        assert(ampActive || !frames[i]);
        if (ampActive && expectedPcm) {
            const int expected = emittedSamples < expectedSamples ?
                int(expectedPcm[emittedSamples]) * int(expectedVolume) / 100 : 0;
            assert(frames[i] == expected);
            ++emittedSamples;
        }
        if (frames[i]) assert(nowMs - ampAt >= 30);
        if (frames[i] > samplePeak) samplePeak = frames[i];
        if (-frames[i] > samplePeak) samplePeak = -frames[i];
    }
    *sent = shortWrite ? bytes - 2 : bytes;
    ++writes;
    if (phraseTiming) {
        auto& audio = AudioService::instance();
        assert(!clipLeased && !audio.requestPhrase("done"));
        nowMs += 5;
        if (ampActive && emittedSamples == 640) {
            if (fault == Fault::Write) *sent = bytes - 2;
            if (fault == Fault::Stall) nowMs += 3000;
            if (fault == Fault::Stop) audio.configure(false);
        }
        if (ampActive && nowMs - ampAt >= 100) {
            if (mutePhrase) audio.setMuted(true);
            if (interruptPhrase) assert(audio.requestAlert());
        }
    }
    if (clipLeased && ampActive && scenario == Capture::RevokePlayback) AudioService::instance().revokeLocalMic();
    if (cancelWrite || (cancelWithAmp && ampActive)) AudioService::instance().configure(false);
    return ESP_OK;
}

#if FASTBEE_BOARD_JC1060P470C
using gpio_num_t = int;
constexpr int GPIO_MODE_OUTPUT = 1, GPIO_MODE_INPUT = 2, GPIO_PULLDOWN_ONLY = 3, ESP32_BUS_TYPE_INIT = 0;
static bool paLowLatched, paPullDown, failPaPull, failPaInput;
int perimanGetPinBusType(int pin) { return pin == 11 && failLease; }
int gpio_set_pull_mode(int pin, int mode) {
    assert(pin == 11 && mode == GPIO_PULLDOWN_ONLY && paLowLatched && !ampActive);
    if (failPaPull) return 1;
    paPullDown = true;
    return ESP_OK;
}
int gpio_set_direction(int pin, int mode) {
    assert(pin == 11 && paLowLatched && paPullDown && !ampActive);
    if (mode == GPIO_MODE_INPUT) {
        if (failPaInput) return 1;
        leased = false;
    } else {
        assert(mode == GPIO_MODE_OUTPUT && !leased);
        leased = true;
    }
    paLowLatched = false;
    return ESP_OK;
}
int gpio_set_level(int pin, int level) {
    assert(pin == 11);
    if (level) {
        assert(leased && !rx && writes > 0);
        if (fault == Fault::Amplifier) return 1;
        ampAt = nowMs;
        ampActive = true;
        ++ampStarts;
    } else if (leased) {
        ++releases;
        if (failRelease) return 1;
        ampActive = false;
    }
    paLowLatched = !level;
    paPullDown = false; // Require an explicit pull setting before each mode change.
    return ESP_OK;
}
#endif
#include "src/peripherals/AudioEs8311.cpp"
#include "src/core/AudioService.cpp"

// Check each key against the intended audio asset, independently of the
// production key lookup table. The transport is not compiled into this build.
namespace {
using namespace FastBee;
struct Sentence { const char* key; const int16_t* pcm; size_t samples; };
constexpr Sentence sentences[] = {
    {"notice", clip_notice, sizeof(clip_notice) / sizeof(int16_t)},
    {"warning", clip_warning, sizeof(clip_warning) / sizeof(int16_t)},
    {"restored", clip_restored, sizeof(clip_restored) / sizeof(int16_t)},
    {"done", clip_done, sizeof(clip_done) / sizeof(int16_t)}
};
static_assert(!FASTBEE_ENABLE_VOICE_CHAT && sizeof(kAudioPhrases) / sizeof(kAudioPhrases[0]) == 4);

void released() {
    assert(!taskLive && taskStarts == taskExits);
    assert(!leased && !ampActive && !busHeld && !i2sAllocated && !clipLeased);
    assert(channelsCreated == channelsDeleted && busClaims == busReleases);
    assert(FeatureInstanceRegistry::instance().observe("audio").state == FeatureInstanceState::Stopped);
}

void stream(const Sentence& clip, unsigned volume, Fault inject = Fault::None) {
    auto& audio = AudioService::instance();
    assert(!audio.micPermitRemainingMs() && !audio.capturing() && audio.setVolume(volume));
    const int oldWrites = writes, oldReads = reads, oldBuffers = clipFrees;
    const auto dropped = audio.busyDrops();
    expectedVolume = volume;
    expectedPcm = clip.pcm;
    expectedSamples = clip.samples;
    emittedSamples = 0;
    phraseTiming = true;
    fault = inject;
    assert(audio.requestPhrase(clip.key));
    assert(!audio.requestPhrase("notice") && !audio.requestTone());
    assert(audio.busyDrops() == dropped + 2 && !strcmp(audio.toneState(), "queued"));
    audio.poll();
    expectedPcm = nullptr;
    phraseTiming = false;
    assert(oldReads == reads && clipFrees == oldBuffers && !clipLeased);
    // Both competing requests injected at each DMA write must be dropped.
    assert(audio.busyDrops() == dropped + 2 + 2U * (writes - oldWrites));
    if (inject == Fault::None) {
        const auto blocks = (clip.samples + 79U) / 80U;
        assert(emittedSamples == (blocks + 4) * 80 && writes - oldWrites == int(blocks + 5));
        assert(!audio.error() && !strcmp(audio.toneState(), "transmitted"));
    }
    if (inject != Fault::Cleanup) released();
}

void lifecycle() {
    auto& audio = AudioService::instance();
    nowMs = UINT32_MAX - 70;
    for (unsigned cycle = 0; cycle < 20; ++cycle) {
        const int tasks = taskStarts, channels = channelsCreated, buffers = clipFrees;
        const int buses = busClaims, amps = ampStarts, returns = releases;
        assert(!audio.enabled() && !audio.requestPhrase("notice"));
        audio.configure(true);
        audio.poll();
        assert(taskStarts == tasks && audio.acceptsTones() && !audio.beginLocalCapture());
        stream(sentences[cycle % 4], 20 + cycle * 4);
        // Exercise RX -> TX as well as plain output on each activation.
        reads = 0;
        assert(audio.grantLocalMic());
        captureId = audio.beginLocalCapture();
        assert(captureId && !audio.requestPhrase("done"));
        audio.poll();
        assert(reads == 2 && !audio.capturing() && !strcmp(audio.toneState(), "transmitted"));
        assert(audio.requestPhrase("warning"));
        const int completedWrites = writes;
        audio.configure(false);
        audio.poll();
        assert(!audio.micPermitRemainingMs() && !audio.holdLocalCapture(captureId));
        assert(!strcmp(audio.toneState(), "cancelled") && writes == completedWrites);
        assert(taskStarts == tasks + 2 && clipFrees == buffers + 1 && ampStarts == amps + 2);
        assert(channelsCreated == channels + 3 && busClaims == buses + 3 && releases == returns + 3);
        released();
    }
}

void recovery() {
#if FASTBEE_BOARD_JC1060P470C
    AudioEs8311 codec;
    failPaPull = true;
    assert(!strcmp(codec.start(), "AUDIO_PA_INIT"));
    assert(!leased && !busHeld && !codec.stop());
    assert(!strcmp(codec.start(), "AUDIO_CLEANUP_PENDING"));
    failPaPull = false;
    assert(codec.stop() && paPullDown && !leased && !ampActive);

    badId = true;
    assert(!strcmp(codec.start(), "AUDIO_CODEC_ID") && leased && busHeld);
    badId = false;
    failPaPull = true;
    assert(!codec.stop() && leased && !ampActive && !busHeld);
    failPaPull = false;
    failPaInput = true;
    assert(!codec.stop() && leased && paPullDown && !ampActive);
    assert(!strcmp(codec.start(), "AUDIO_CLEANUP_PENDING"));
    failPaInput = false;
    assert(codec.stop() && paPullDown && !leased && !ampActive);
    int16_t pcm[160]{};
    assert(!strcmp(codec.start([](const void*) { return false; }), "AUDIO_CAPTURE_CANCELLED"));
    assert(!leased && !busHeld && !i2sAllocated && !ampActive);
    for (int reg : {0x0A, 0x14, 0x17}) {
        corruptAdc = reg;
        clipLeased = true;
        assert(!strcmp(codec.start([](const void*) { return true; }), "AUDIO_CODEC_INIT"));
        assert(!codec.readFrames(pcm, sizeof(pcm)) && !codec.setAmplifier(true));
        assert(codec.stop() && !ampActive && !leased && !busHeld && !i2sAllocated);
        clipLeased = false;
    }
    corruptAdc = -1;
    assert(!codec.start() && !codec.setAmplifier(true));
    assert(!codec.writeFrames(nullptr, sizeof(pcm)) && !codec.writeFrames(pcm, 4));
    pcm[159] = 7;
    assert(!codec.writeFrames(pcm, sizeof(pcm)) && !codec.setAmplifier(true));
    assert(codec.stop() && !ampActive && !leased && !busHeld && !i2sAllocated);
#endif
    auto& audio = AudioService::instance();
    audio.configure(true);
    for (auto failure : {Fault::Allocate, Fault::Enable, Fault::Amplifier, Fault::Write,
                         Fault::Stall, Fault::Stop, Fault::Cleanup}) {
        stream(sentences[1], 50, failure);
        const int interrupted = writes, tasks = taskStarts;
        if (failure == Fault::Cleanup) {
            assert(!leased && !ampActive && i2sAllocated && busHeld);
            assert(!strcmp(audio.toneState(), "cleanup_pending") && !audio.requestPhrase("done"));
            assert(FeatureInstanceRegistry::instance().observe("audio").state == FeatureInstanceState::CleanupPending);
            audio.configure(false);
            fault = Fault::None;
            nowMs += 999;
            audio.poll();
            assert(taskStarts == tasks && i2sAllocated && busHeld);
            ++nowMs;
            audio.poll();
            assert(taskStarts == tasks + 1 && !audio.error() && !audio.enabled());
            released();
        } else if (failure == Fault::Stop) {
            assert(!audio.enabled() && !strcmp(audio.toneState(), "cancelled") && emittedSamples == 640);
        } else {
            const char* expected = failure == Fault::Allocate ? "AUDIO_I2S_ALLOC" :
                failure == Fault::Enable ? "AUDIO_I2S_INIT" :
                failure == Fault::Amplifier ? "AUDIO_PA_ENABLE" : "AUDIO_TX";
            assert(audio.error() && !strcmp(audio.error(), expected) && !strcmp(audio.toneState(), "failed"));
            assert(emittedSamples == ((failure == Fault::Write || failure == Fault::Stall) ? 640U : 0U));
        }
        fault = Fault::None;
        audio.configure(true);
        nowMs += 2000;
        audio.poll();
        assert(writes == interrupted && audio.acceptsTones());
        stream(sentences[2], 65); // Only the new request may be sent.
    }
    audio.configure(false);
    released();
}
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "lifecycle")) { lifecycle(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "recovery")) { recovery(); return 0; }
    assert(argc == 1);
    using namespace FastBee;
    auto& audio = AudioService::instance();
    const auto status = [] { return FeatureInstanceRegistry::instance().observe("audio").state; };
    const auto play = [&] { assert(audio.requestTone()); assert(!audio.requestTone()); audio.poll(); };
    const auto idle = [&] { assert(!leased && !ampActive && !busHeld && !i2sAllocated && !clipLeased); };
    assert(status() == FeatureInstanceState::Stopped && !audio.requestTone());
    audio.configure(true);
    assert(status() == FeatureInstanceState::Stopped && audio.acceptsTones());
    assert(!strcmp(audio.toneState(), "idle"));
    assert(audio.requestTone()); audio.setSuspended(true);
    assert(!audio.enabled() && !audio.requestTone());
    audio.setSuspended(false); audio.poll();
    assert(audio.enabled() && writes == 0);
    assert(audio.requestTone()); assert(!strcmp(audio.toneState(), "queued"));
    audio.cancel(); audio.poll(); assert(!strcmp(audio.toneState(), "cancelled"));
    assert(audio.requestTone()); nowMs += 251; audio.poll();
    assert(!strcmp(audio.toneState(), "expired"));
    assert(writes == 0 && releases == 0);
    availableBlock = 1024; play(); assert(!strcmp(audio.error(), "AUDIO_NO_MEMORY"));
    availableBlock = 65536;
    failTask = true; play(); assert(!strcmp(audio.error(), "AUDIO_TASK_ALLOC")); failTask = false;
    failLease = true; play(); assert(!strcmp(audio.error(), "AUDIO_PA_BUSY")); failLease = false;
    assert(releases == 0); idle();
    badId = true; play(); assert(!strcmp(audio.error(), "AUDIO_CODEC_ID")); badId = false;
    assert(releases == 1 && writes == 0); idle();
    stuckMute = true; play(); stuckMute = false;
    assert(!strcmp(audio.error(), "AUDIO_CODEC_INIT") && !ampStarts && !writes); idle();
    shortWrite = true; play(); assert(!strcmp(audio.error(), "AUDIO_TX")); shortWrite = false;
    assert(!strcmp(audio.toneState(), "failed") && audio.busyDrops() > 0);
    assert(ampStarts == 0 && writes == 1); idle();
    cancelWrite = true; play(); cancelWrite = false;
    assert(ampStarts == 0 && writes == 2 && !audio.enabled()); idle();
    assert(!strcmp(audio.toneState(), "cancelled"));
    audio.configure(true);
    nowMs = UINT32_MAX - 8;
    play(); assert(!audio.error() && ampStarts == 1 && writes == 15); idle();
    assert(!strcmp(audio.toneState(), "transmitted"));
    // Disable inside an active write, before worker cleanup reports its
    // first failure. The simulated P5 remains high until release succeeds.
    nowMs = UINT32_MAX - 250;
    failRelease = true; cancelWithAmp = true; releases = 0; play();
    cancelWithAmp = false;
    assert(!audio.enabled() && ampActive && writes == 17 && ampStarts == 2);
    assert(!strcmp(audio.error(), "AUDIO_CLEANUP_PENDING"));
    assert(!strcmp(audio.toneState(), "cleanup_pending"));
    assert(status() == FeatureInstanceState::CleanupPending && !audio.requestTone());
    assert(leased && releases == 3 && !i2sAllocated && !busHeld);
    const auto oldTasks = taskStarts;
    for (int i = 0; i < 100; ++i) audio.poll();
    nowMs += 999; audio.poll();
    assert(taskStarts == oldTasks && releases == 3);
    ++nowMs; audio.poll();
    assert(taskStarts == oldTasks + 1 && releases == 4 && ampActive);
    // Resource pressure and failed task allocation are also rate-limited.
    audio.setSuspended(true); failRelease = false;
    availableBlock = 1024; nowMs += 1000; audio.poll();
    availableBlock = 65536; audio.poll();
    assert(taskStarts == oldTasks + 1 && releases == 4);
    failTask = true; nowMs += 1000; audio.poll();
    failTask = false; audio.poll();
    assert(taskStarts == oldTasks + 2 && releases == 4);
    assert(!strcmp(audio.error(), "AUDIO_CLEANUP_PENDING"));
    nowMs += 1000; audio.poll();
    assert(!audio.error() && releases == 5 && status() == FeatureInstanceState::Stopped);
    assert(!strcmp(audio.toneState(), "idle"));
    audio.setSuspended(false); nowMs += 2000; audio.poll();
    assert(!audio.enabled() && taskStarts == oldTasks + 3 && writes == 17 && ampStarts == 2); idle();
    // Re-enabling before recovery cannot play the old request either.
    audio.configure(true); failRelease = true; play();
    const int oldWrites = writes;
    audio.configure(false); audio.configure(true);
    assert(!audio.requestTone() && ampActive);
    failRelease = false; nowMs += 1000; audio.poll();
    assert(audio.acceptsTones() && !audio.error() && status() == FeatureInstanceState::Stopped);
    nowMs += 1000; audio.poll();
    assert(writes == oldWrites && ampStarts == 3); idle();

    assert(audio.volume() == 50 && !audio.muted());
    assert(!audio.setVolume(101) && audio.volume() == 50);
    assert(audio.setVolume(25));
    samplePeak = 0; play(); assert(samplePeak == 2048);
    assert(audio.requestTone()); audio.setMuted(true); audio.poll();
    assert(audio.muted() && !audio.requestTone() && !audio.requestAlert());
    audio.setMuted(false);
    assert(audio.setVolume(0) && !audio.requestAlert());
    assert(audio.setVolume(50) && !audio.beginLocalCapture());

    // Fixed phrases need neither permission, RX nor a PSRAM recording. A 250 ms
    // admission deadline must not truncate a longer sentence after playback starts.
    assert(!audio.requestPhrase(nullptr) && !audio.requestPhrase("tts"));
    const int priorWrites = writes;
    assert(audio.requestPhrase("notice"));
    nowMs += 251; audio.poll();
    assert(writes == priorWrites && !strcmp(audio.toneState(), "expired"));
    phraseTiming = true;
    nowMs = UINT32_MAX - 300;
    for (const auto& clip : kAudioPhrases) {
        samplePeak = 0;
        const int initialWrites = writes;
        assert(audio.requestPhrase(clip.key) && !audio.requestTone() && !audio.requestPhrase("done"));
        audio.poll();
        assert(clip.samples >= 4800 && clip.samples <= 32000);
        assert(writes == initialWrites + 5 + (clip.samples + 79) / 80);
        assert(!audio.error() && !strcmp(audio.toneState(), "transmitted") && samplePeak == 4096);
        assert(!audio.micPermitRemainingMs() && !clipFrees && !reads);
        idle();
    }
    mutePhrase = true;
    assert(audio.requestPhrase("done")); audio.poll();
    assert(audio.muted() && !audio.requestPhrase("notice") && !strcmp(audio.toneState(), "cancelled"));
    idle();
    mutePhrase = false; audio.setMuted(false);
    interruptPhrase = true;
    assert(audio.requestPhrase("warning")); audio.poll();
    assert(!strcmp(audio.toneState(), "queued")); idle();
    interruptPhrase = phraseTiming = false;
    const int interrupted = writes;
    audio.poll(); audio.poll();
    assert(writes == interrupted + 25 && !strcmp(audio.toneState(), "transmitted"));
    idle();

    // Local consent and round identifiers cannot be inferred from enablement.
    nowMs = UINT32_MAX - 100;
    assert(audio.grantLocalMic() && audio.micPermitRemainingMs() == 60000);
    nowMs += 250; assert(audio.micPermitRemainingMs() == 59750);
    captureId = audio.beginLocalCapture();
    assert(captureId && audio.captureRemainingMs() == 5000);
    assert(!audio.finishLocalCapture(captureId) && !audio.capturing()); // Tap before scheduling.
    audio.poll(); assert(reads == 0);
    nowMs += 59750; audio.poll(); assert(!audio.beginLocalCapture());
    assert(audio.grantLocalMic());
    audio.configure(false); audio.configure(true);
    assert(!audio.micPermitRemainingMs() && !audio.beginLocalCapture());

    const auto runCapture = [&](Capture test) {
        scenario = test;
        reads = samplePeak = 0;
        const auto previous = captureId;
        assert(audio.grantLocalMic());
        captureId = audio.beginLocalCapture();
        assert(captureId && captureId != previous && !audio.grantLocalMic());
        assert(!audio.holdLocalCapture(previous) && !audio.finishLocalCapture(previous));
        assert(!audio.beginLocalCapture() && !audio.requestTone() && !audio.requestPhrase("warning"));
        const int frees = clipFrees;
        audio.poll();
        assert(clipFrees == frees + (failClip ? 0 : 1));
        assert(!audio.capturing() && !audio.finishLocalCapture(captureId));
        idle();
    };
    failClip = true; runCapture(Capture::Finish); failClip = false;
    assert(reads == 0 && !strcmp(audio.error(), "AUDIO_PSRAM"));
    runCapture(Capture::Finish);
    assert(reads == 2 && samplePeak == 6000 && !strcmp(audio.toneState(), "transmitted"));
    inputSample = -400; runCapture(Capture::Finish); assert(samplePeak == 2400);
    inputSample = INT16_MIN; runCapture(Capture::Finish); assert(samplePeak == 16384);
    inputSample = -12000;
    const int before = writes;
    runCapture(Capture::RevokeInit);
    assert(!adcConfigured && reads == 0 && !strcmp(audio.toneState(), "cancelled"));
    runCapture(Capture::ShortRead); assert(!strcmp(audio.error(), "AUDIO_RX"));
    runCapture(Capture::LostHold); assert(!strcmp(audio.toneState(), "expired"));
    runCapture(Capture::Timeout); assert(reads > 900 && reads <= 1000 && !strcmp(audio.toneState(), "expired"));
    runCapture(Capture::Revoke); assert(!audio.micPermitRemainingMs() && !strcmp(audio.toneState(), "cancelled"));
    runCapture(Capture::Mute); assert(audio.muted() && !strcmp(audio.toneState(), "cancelled"));
    audio.setMuted(false);
    runCapture(Capture::Alarm); assert(!strcmp(audio.toneState(), "queued") && writes == before);
    audio.poll(); assert(writes == before + 25 && !strcmp(audio.toneState(), "transmitted"));
    runCapture(Capture::RevokePlayback);
    assert(writes == before + 27 && !audio.micPermitRemainingMs() && !strcmp(audio.toneState(), "cancelled"));
    nowMs += 70000; audio.poll(); assert(writes == before + 27); idle();
}
