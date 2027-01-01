// Real AudioService and VoiceDeviceClient with a synchronous task runner,
// synthetic codec and an in-memory peer. No microphone or socket.
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cmath>
#include <string>
#include <vector>
#include "core/AudioService.h"
#include "protocols/VoiceDeviceClient.h"

static bool task, online = true, rx, cancelRead, noTts, failStart, lostHold;
static bool dropChunk;
static bool alertDuringRx, alertDuringTx;
static bool expireInput, releaseDuringInit;
static unsigned codecDelay;
static std::string nvsRecord, wakeRecord;
static bool wakeInput, interruptWake;
enum class Prompt { Off, Normal, Mute, Cancel, Hidden, Expire, Alert, TxError, RxStopError };
static Prompt prompt = Prompt::Off;
static unsigned promptBlocks;
static bool checkPrompt(const int16_t* frames);
enum class Question { Off, Speech, Silence, Tone, Cancel, Alert, Hidden, Expire, Revoke, Offline, Long };
static Question question = Question::Off;
static unsigned questionLeadReads = 40;
static bool timedPlayback;
#if FASTBEE_JC_V3_APP
static unsigned playbackBlocks;
static bool observeSpeech;
static std::vector<int16_t> observed, delayedReply;
static void observeNextSpeech() {
    observed.clear();
    observeSpeech = true;
}
#endif
static uint32_t psramBlock = 800000;
static uint32_t dramFree = 100000, dramBlock = 70000, pressDuringWakeMs;
static uint32_t stackBytes;
static bool stackFromLargest, fieldMemory;
static void simulatePressure(bool busy) {
    dramFree = busy ? (fieldMemory ? 76036 : 69588) : 100000;
    dramBlock = busy ? (fieldMemory ? 51188 : 57332) : 70000;
}
static bool failSave, failForget, changedBoard, issueBinding;
static unsigned renewals, saves, renewalError, beginError;
static std::string renewalBody, beginBody, commitBody;
using nvs_handle_t = int;
constexpr int NVS_READONLY = 0, NVS_READWRITE = 1, ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1;
#if FASTBEE_JC_V3_APP
constexpr int ESP_MAC_EFUSE_FACTORY = 7;
static bool stationMissing;
static unsigned stopWaiting;
static void (*refreshVoicePage)(bool playing);
static struct {
    int space = 64;
    std::string stages;
    int availableForWrite() const { return space; }
    size_t write(const uint8_t* bytes, size_t size) {
        // Accept one whole content-free marker per write, never PCM, answers
        // or cross-turn identifiers. RX must be stopped before any network I/O.
        assert(task && size <= static_cast<size_t>(space));
        const std::string line(reinterpret_cast<const char*>(bytes), size);
        const std::string prefix = "JC_V3_VOICE stage=";
        assert(line.find(prefix) == 0 && line.substr(size - 2) == "\r\n");
        const auto name = line.substr(prefix.size(), size - prefix.size() - 2);
        assert(name == "warm" || name == "renew" || name == "begin" || name == "rx" ||
               name == "send" || name == "reply" || name == "pa" || name == "done");
        assert(rx == (name == "rx"));
        stages += name + ' ';
        return size;
    }
} Serial;
#else
constexpr int ESP_MAC_WIFI_STA = 0;
#endif
static int esp_read_mac(uint8_t* mac, int source) {
#if FASTBEE_JC_V3_APP
    assert(source == ESP_MAC_EFUSE_FACTORY);
#else
    assert(source == ESP_MAC_WIFI_STA);
#endif
    memset(mac, changedBoard ? 6 : 4, 6);
    return ESP_OK;
}
static void esp_fill_random(uint8_t* nonce, size_t size) { memset(nonce, 2, size); }
static int nvs_open(const char* name, int mode, nvs_handle_t* handle) {
    assert(!strcmp(name, "fb-voice"));
    *handle = mode;
    return nvsRecord.empty() && mode == NVS_READONLY ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
static int nvs_get_blob(nvs_handle_t, const char* key, void* dst, size_t* len) {
    if (!strcmp(key, "wake-v1")) {
        if (wakeRecord.empty()) return ESP_ERR_NVS_NOT_FOUND;
        if (dst) { assert(*len >= wakeRecord.size()); memcpy(dst, wakeRecord.data(), wakeRecord.size()); }
        *len = wakeRecord.size();
        return ESP_OK;
    }
    if (nvsRecord.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (dst) {
        assert(*len >= nvsRecord.size());
        memcpy(dst, nvsRecord.data(), nvsRecord.size());
    }
    *len = nvsRecord.size();
    return ESP_OK;
}
static int nvs_set_blob(nvs_handle_t mode, const char* key, const void* src, size_t len) {
    assert(mode == NVS_READWRITE);
    if (failSave) return -1;
    if (!strcmp(key, "wake-v1")) { wakeRecord.assign(static_cast<const char*>(src),len); return ESP_OK; }
    ++saves;
    nvsRecord.assign(static_cast<const char*>(src), len);
    return ESP_OK;
}
static int nvs_erase_key(nvs_handle_t mode, const char* key) {
    assert(mode == NVS_READWRITE);
    if (failForget) return -1;
    if (!strcmp(key, "wake-v1")) { wakeRecord.clear(); return ESP_OK; }
    nvsRecord.clear();
    return ESP_OK;
}
static int nvs_commit(nvs_handle_t) { return ESP_OK; }
static void nvs_close(nvs_handle_t) {}
static std::string replyText = "hello";
static std::string localHint;
static bool playbackFailure, cancelFeedback;
static std::string speechReason;
static unsigned opens, begins, uploads, commits, ends, writes, allocations, reads;
static unsigned readsPerClip = 2, replyBytes = 4;
static uint32_t nowMs = 100, press;
static bool advanceClock;
static uint32_t millis() { return advanceClock ? nowMs++ : nowMs; }
static void delay(uint32_t ms) { nowMs += ms; }
constexpr unsigned MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2, pdPASS = 1, WL_CONNECTED = 3;
struct {
    int status() const { return online ? WL_CONNECTED : 0; }
#if FASTBEE_JC_V3_APP
    uint8_t* macAddress(uint8_t* mac) const {
        if (stationMissing) return nullptr;
        memset(mac, 8, 6); // distinct from P4 eFuse address
        return mac;
    }
#endif
} WiFi;
static uint32_t heap_caps_get_free_size(unsigned) { return 1024 * 1024; }
static uint32_t heap_caps_get_largest_free_block(unsigned) { return psramBlock; }
static void* heap_caps_malloc(size_t bytes, unsigned) {
    assert((bytes == 160000 || bytes == 644097 || bytes < 10000) &&
           ++allocations <= (question == Question::Revoke ? 5U : 4U));
    auto* p = static_cast<size_t*>(calloc(1, sizeof(size_t) + bytes));
    *p = bytes;
    return p + 1;
}
static void heap_caps_free(void* ptr) {
    assert(ptr && allocations);
    auto* base = static_cast<size_t*>(ptr) - 1;
    for (size_t i = 0; i < *base; ++i) assert(!static_cast<uint8_t*>(ptr)[i]);
    --allocations;
    free(base);
}
static bool deferTLS;
static void (*pendingTLS)(void*);
static void* tlsArg;
static unsigned handshakes, httpWrites;
static int xTaskCreate(void (*fn)(void*), const char* name, unsigned stack, void* arg, int, void*) {
    assert(!task);
    if (failStart) return 0;
    if (deferTLS && !strcmp(name, "voice-tls")) {
        assert(!pendingTLS);
        pendingTLS = fn;
        tlsArg = arg;
        return pdPASS;
    }
    task = true;
    // Inject only the cost of the actual voice stack. Wake pressure is
    // sampled separately inside the synthetic listener, while RX is active.
    if (stack == 12800 || stack == 16384) stackBytes = stack;
    fn(arg);
    stackBytes = 0;
    task = false;
    return pdPASS;
}
static void vTaskDelete(void*) {}

namespace FastBee {
struct MemoryBudget {
    static constexpr uint32_t MQTTS_READY_DRAM_FREE = 56000, MQTTS_READY_LARGEST_BLOCK = 43000;
    static uint32_t dram8Free() { return dramFree - stackBytes; }
    static uint32_t dram8Largest() { return dramBlock - (stackFromLargest ? stackBytes : 0); }
};
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager manager; return manager; }
    bool networkReady() const { return online; }
};
class AudioEs8311 {
public:
    const char* start(bool (*allowed)(const void*) = nullptr, const void* context = nullptr) {
        assert(task && !rx);
        if (allowed) {
            assert(allowed(context));
            if (codecDelay || releaseDuringInit) {
                auto& audio = AudioService::instance();
                uint32_t remaining = 1;
                assert(audio.voicePresentation(nullptr, 0, &remaining) == AudioService::VoicePhase::Starting);
                assert(!remaining && strcmp(audio.toneState(), "recording"));
                nowMs += codecDelay;
                if (releaseDuringInit) {
                    assert(!audio.finishLocalCapture(press) && !allowed(context));
                    return "cancelled";
                }
            }
            rx = true;
            reads = 0;
            if (question != Question::Off) nowMs += 95; // simulated RX initialization
        }
        return nullptr;
    }
    bool readFrames(int16_t* frames, size_t bytes) {
        assert(rx && task && bytes == 320);
#if FASTBEE_JC_V3_APP
        assert(!AudioService::instance().reserveCamera()); // local, question or wake RX
#endif
        std::memset(frames, 1, bytes);
        auto& audio = AudioService::instance();
        if (question != Question::Off) {
            using Phase = AudioService::VoicePhase;
            uint32_t remaining = 0;
            const auto phase = audio.voicePresentation(nullptr, 0, &remaining);
            assert((phase == Phase::Listening || phase == Phase::HandsFreeRecording) && remaining <= 5000);
            if (!reads) assert(phase == Phase::Listening && remaining == 4000);
            assert(!audio.finishLocalCapture(press) && !audio.holdLocalCapture(press));
            constexpr int bands[][3] = {{400,800,1200},{1800,2500,3100},{700,3500,4700}};
            const auto* f = bands[reads % 120 / 40];
            for (unsigned i = 0; i < 80; ++i) {
                const double t = 6.283185307179586 * (80 * (reads % 2) + i) / 16000;
                double y = sin(t*f[0]) + 0.8*sin(t*f[1]) + 0.6*sin(t*f[2]);
                if (reads < questionLeadReads || (reads >= questionLeadReads + 120 && question != Question::Long) ||
                    question == Question::Silence) y = 0;
                if (question == Question::Tone) y = sin(t * 1000);
                frames[2*i] = 0;
                frames[2*i+1] = static_cast<int16_t>(4000 * y);
                // Distinct quiet markers let the peer verify the rotated prefix.
                if (question == Question::Speech && reads < questionLeadReads)
                    frames[2*i+1] = static_cast<int16_t>(reads + 1);
            }
            ++reads;
            nowMs += 5;
            if (reads % 80 == 0 && question != Question::Expire) assert(!audio.serviceWakePage(true));
            if (reads == 100) {
                if (question == Question::Cancel) audio.cancelHandsFree();
                if (question == Question::Alert) assert(audio.requestAlert());
                if (question == Question::Hidden) assert(!audio.serviceWakePage(false));
                if (question == Question::Expire) nowMs += 2500;
                if (question == Question::Revoke) assert(audio.setWakeHandsFree(false));
                if (question == Question::Offline) online = false;
            }
            assert(reads < 1801);
            return true;
        }
        if (wakeInput) {
            constexpr int bands[][3]={{400,800,1200},{1800,2500,3100},{700,3500,4700}};
            for (unsigned i=0; i<80; ++i) {
                const auto* f=bands[reads % 120 / 40];
                const double t=6.283185307179586*(80*(reads%2)+i)/16000;
                frames[2*i]=reads>=120?0:int16_t(4000*(sin(t*f[0])+0.8*sin(t*f[1])+0.6*sin(t*f[2])));
                frames[2*i+1]=0;
            }
            ++reads; nowMs+=5;
            if (!strcmp(audio.toneState(),"listening")) {
                if (interruptWake) { interruptWake=false; assert(audio.requestAlert()); }
                if (pressDuringWakeMs) {
                    simulatePressure(true);
                    press = audio.beginVoiceCapture();
                    assert(press && audio.holdLocalCapture(press));
                    nowMs += pressDuringWakeMs;
                    pressDuringWakeMs = 0;
                }
                assert(reads<200);
            } else if (reads<120) assert(audio.holdLocalCapture(press));
            else assert(audio.finishLocalCapture(press));
            return true;
        }
        if (begins && audio.voicePresentation(nullptr, 0) == AudioService::VoicePhase::Recording) {
            char answer[] = "old";
            uint32_t remaining = 0;
            assert(audio.voicePresentation(answer, sizeof(answer), &remaining) == AudioService::VoicePhase::Recording);
            assert(remaining == 5000 - codecDelay - reads * 5);
            assert(!audio.cancelVoiceCapture(press + 1));
            assert(!answer[0]);
        }
        ++reads;
        nowMs += 5;
        if (alertDuringRx) assert(audio.requestAlert() && !audio.requestAlert());
        else if (expireInput) nowMs += 5000;
        else if (cancelRead) assert(audio.cancelVoiceCapture(press));
        else if (lostHold) nowMs += 1200;
        else if (reads < readsPerClip) assert(audio.holdLocalCapture(press));
        else {
            assert(audio.finishLocalCapture(press));
#if FASTBEE_JC_V3_APP
            if (stopWaiting == 3) audio.setVoiceCardVisible(false);
#endif
        }
        return true;
    }
    bool writeFrames(const int16_t* frames, size_t bytes) {
        assert(!rx && task && bytes == 320);
        if (timedPlayback) nowMs += 5;
        ++writes;
#if FASTBEE_JC_V3_APP
        if (observeSpeech) {
            for (size_t i = 0; i < 80; ++i) {
                assert(frames[2 * i] == frames[2 * i + 1]);
                observed.push_back(frames[2 * i]);
            }
        }
        if (timedPlayback) {
            // The peer's full-length test reply contains only 0x6161 samples.
            const int full = 0x6161 * AudioService::instance().volume() / 100;
            for (int i = 0; i < 80; ++i) {
                const int index = (int(playbackBlocks) - 1) * 80 + i;
                const int expected = index < 0 || index >= 320000 ? 0 :
                    index < 320 ? full * (index + 1) / 320 : full;
                assert(frames[2 * i] == expected && frames[2 * i + 1] == expected);
            }
            ++playbackBlocks;
        }
        if (refreshVoicePage) refreshVoicePage(true);
#endif
        if (cancelFeedback) AudioService::instance().stopPlayback();
        if (playbackFailure) return false;
        return prompt == Prompt::Off || checkPrompt(frames);
    }
    bool setAmplifier(bool on) {
        if (on && alertDuringTx) {
            auto& audio = AudioService::instance();
            assert(audio.requestAlert() && !audio.requestAlert());
        }
        return task && !rx;
    }
    bool stop() {
        const bool ok = !rx || prompt != Prompt::RxStopError;
        rx = false;
        return ok;
    }
};

class VoiceHttpsChannel final : public VoiceChannel {
    std::string request, response;
    bool connected = false;
    size_t pos = 0;
    unsigned turn = 0, sequence = 0, received = 0;
public:
    bool provisioned() const override { return true; }
#include "pairing.inc"
    bool connect() override {
        assert(task && !rx && online);
        if (!connected) ++handshakes;
        connected = true;
        request.clear(); response.clear(); pos = 0;
        return true;
    }
    void close() override { connected = false; }
    bool sha256(const uint8_t* data, size_t size, uint8_t digest[32]) override {
        if (size == 44) {
#if FASTBEE_JC_V3_APP
            assert(!memcmp(data + 32, "080808080808", 12));
#else
            assert(!memcmp(data + 32, "040404040404", 12));
#endif
        }
        std::memset(digest, 9, 32);
        return true;
    }
    size_t write(const uint8_t* p, size_t n) override {
        assert(task && !rx);
        ++httpWrites;
        assert(n <= 1024 && request.size() + n <= 768 + 8192);
        request.append(reinterpret_cast<const char*>(p), n);
        return n;
    }
    int read(uint8_t* p, size_t n) override {
        if (response.empty()) {
            response = "HTTP/1.1 204 No Content\r\n\r\n";
            const auto op = [&](const char* name) { return request.find(name) != std::string::npos; };
            const auto field = [&](const char* name, unsigned value) {
                return request.find(std::string("\r\n") + name + ": " + std::to_string(value) + "\r\n") != std::string::npos;
            };
            if (op("/voice/open ")) {
                assert(field("X-Voice-Max-Input", 160000) && field("X-Voice-Max-Output", 640000));
                ++opens;
                turn = 0;
                assert(!op("X-Voice-Request:") && !op("X-Voice-Token:"));
                if (op("X-Voice-Device:")) {
                    assert(!op("X-Voice-Proof:"));
                    assert(op(("X-Voice-Device: " + std::string(64,'d') + "\r\n").c_str()));
                    ++renewals;
                } else assert(op("X-Voice-Proof:"));
                const std::string body = "{\"id\":\"00000000-0000-4000-8000-000000000001\","
                    "\"maxInput\":160000,\"maxOutput\":640000,\"maxChunk\":8192,\"expiresAt\":" +
                    std::to_string(time(nullptr) + 90) + "}";
                const std::string extra = issueBinding ? "X-Voice-Device: " + std::string(64,'d') + "\r\n" : "";
                response = "HTTP/1.1 200 OK\r\n" + extra + "Content-Type: application/json\r\nX-Voice-Token: " +
                    std::string(64,'c') + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                if (renewalError) response = "HTTP/1.1 " + std::to_string(renewalError) +
                    " Error\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(renewalBody.size()) + "\r\n\r\n" + renewalBody;
            } else if (op("/voice/begin ")) {
                ++begins; ++turn;
                sequence = received = 0;
                assert(field("X-Voice-Turn", turn));
                if (beginError) response = "HTTP/1.1 " + std::to_string(beginError) +
                    " Error\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(beginBody.size()) + "\r\n\r\n" + beginBody;
            } else if (op("/voice/chunk ")) {
                const auto split = request.find("\r\n\r\n");
                assert(split != std::string::npos);
                if (question == Question::Off)
                    assert(allocations == (AudioService::instance().wakeStatus().enabled ? 3U : 2U) && reads == readsPerClip);
                else assert(question == Question::Speech && allocations == 3 &&
                            reads >= questionLeadReads + 220 && reads <= questionLeadReads + 240);
                const size_t length = request.size() - split - 4;
                assert(length > 0 && length <= 8192 && !(length % 2) && received + length <= 160000);
                assert(field("Content-Length", length) && field("X-Voice-Turn", turn) && field("X-Voice-Seq", sequence));
                if (question == Question::Off)
                    assert(request.find_first_not_of('\x01', split + 4) == std::string::npos);
                else if (!sequence) {
                    const char* bytes = request.data() + split + 4;
                    assert(length >= 1600);
                    if (questionLeadReads) {
                        const unsigned marker = static_cast<unsigned char>(bytes[0]);
                        assert(marker >= 17 && marker <= 23);
                        for (unsigned i = 0; i < 10; ++i)
                            assert(static_cast<unsigned char>(bytes[i * 160]) == marker + i);
                    } else {
                        // A user starting immediately must retain the first voiced block.
                        assert(bytes[2] != 0 || bytes[3] != 0);
                    }
                }
                ++sequence;
                received += length;
                ++uploads;
                if (dropChunk) {
                    online = false; // Peer received PCM but its acknowledgement was lost.
                    return 0;
                }
            } else if (op("/voice/commit ")) {
                assert(AudioService::instance().voicePresentation(nullptr, 0) == AudioService::VoicePhase::Sending);
                assert(!AudioService::instance().cancelVoiceCapture(press));
                if (question == Question::Off) assert(received == readsPerClip * 160);
                else assert(received > 19200 && received <= 27520);
                assert(field("X-Voice-Length", received) && field("X-Voice-Turn", turn));
                assert(field("X-Voice-Immediate", 1) == !nvsRecord.empty());
                ++commits;
                assert(field("X-Voice-Local", 1));
#if FASTBEE_JC_V3_APP
                if (stopWaiting == 1) AudioService::instance().stopPlayback();
                if (stopWaiting == 2) AudioService::instance().setVoiceCardVisible(false);
                if (refreshVoicePage) refreshVoicePage(false);
#endif
                std::string pcm = noTts ? "" : std::string(replyBytes, 'a');
#if FASTBEE_JC_V3_APP
                if (!delayedReply.empty()) {
                    assert(!noTts);
                    pcm.assign(reinterpret_cast<const char*>(delayedReply.data()), delayedReply.size() * sizeof(int16_t));
                }
#endif
                response = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                    "X-Voice-Turn: " + std::to_string(turn) + "\r\nX-Voice-Text-Length: " + std::to_string(replyText.size()) +
                    "\r\nX-Voice-Audio-Length: " + std::to_string(pcm.size()) + "\r\nContent-Length: " +
                    std::to_string(replyText.size() + pcm.size()) + "\r\n\r\n" + replyText + pcm;
                if (!speechReason.empty()) response.insert(response.find("X-Voice-Turn:"),
                    "X-Voice-Speech: " + speechReason + "\r\nX-Voice-Synthesis-Ms: 731\r\n");
                if (!localHint.empty()) response.insert(response.find("X-Voice-Turn:"),
                    "X-Voice-Local: " + localHint + "\r\n");
                if (!commitBody.empty()) {
                    response = "HTTP/1.1 502 Error\r\nContent-Type: application/json\r\nContent-Length: " +
                        std::to_string(commitBody.size()) + "\r\n\r\n" + commitBody;
                }
            } else if (op("/voice/end ")) ++ends;
            else assert(op("/voice/cancel "));
            if (!op("/voice/open ")) assert(!op("X-Voice-Device:") && !op("X-Voice-Proof:"));
        }
        const size_t count = response.size() - pos < n ? response.size() - pos : n;
        memcpy(p, response.data() + pos, count);
        pos += count;
        return static_cast<int>(count);
    }
};
}

#include "src/core/AudioService.cpp"

#if FASTBEE_JC_V3_APP
static size_t firstSpeechSample(const int16_t* mono, size_t count) {
    size_t start = 0;
    while (start < count && std::abs(int(mono[start])) < 32) ++start;
    assert(start < count);
    return start;
}

// Independently compute the expected signal at a fixed volume. Include
// the silent PA prefill, last partial block and all four drain blocks.
static void checkSpeech(const int16_t* mono, size_t count) {
    observeSpeech = false;
    const size_t first = firstSpeechSample(mono, count);
    const int level = FastBee::AudioService::instance().volume();
    assert(observed.size() == ((count + 79) / 80 + 5) * 80);
    for (size_t i = 0; i < observed.size(); ++i) {
        int expected = 0;
        if (i >= 80 && i < count + 80) {
            const size_t at = i - 80;
            expected = mono[at] * level / 100;
            if (at >= first && at - first < 320)
                expected = expected * int(at - first + 1) / 320;
        }
        assert(observed[i] == expected);
    }
}

static void checkVolumeChanges() {
    FastBee::SpeechVolume speech;
    for (int i = 1; i <= 320; ++i) assert(speech.apply(INT16_MIN, 25) == -8192 * i / 320);
    // Increasing from 25% to full scale must not jump to full scale.
    for (int i = 81; i <= 320; ++i) assert(speech.apply(INT16_MIN, 100) == -32768 * i / 320);
    assert(speech.apply(INT16_MAX, 100) == INT16_MAX);
    assert(speech.apply(INT16_MAX, 1) == 327);
    assert(speech.apply(INT16_MIN, 0) == 0);
    assert(speech.apply(INT16_MAX, 100) == INT16_MAX / 320);
}
#endif

static bool checkPrompt(const int16_t* frames) {
    auto& audio = FastBee::AudioService::instance();
    const auto& clip = FastBee::kWakeReply;
    // Both slots must carry the exact built-in prompt, at the current volume.
    for (unsigned i = 0; i < 80; ++i) {
        const unsigned at = promptBlocks ? (promptBlocks - 1) * 80 + i : clip.samples;
        int expected = at < clip.samples ? clip.pcm[at] * audio.volume() / 100 : 0;
#if FASTBEE_JC_V3_APP
        static const size_t first = firstSpeechSample(clip.pcm, clip.samples);
        if (at >= first && at - first < 320) expected = expected * int(at - first + 1) / 320;
#endif
        assert(frames[i * 2] == expected && frames[i * 2 + 1] == expected);
    }
    nowMs += 5;
    ++promptBlocks;
    assert(!audio.beginHandsFreeCapture());
    if (promptBlocks % 80 == 0) assert(!audio.serviceWakePage(true));
    if (promptBlocks == 5) {
        if (prompt == Prompt::Mute) audio.setMuted(true);
        if (prompt == Prompt::Cancel) audio.cancelHandsFree();
        if (prompt == Prompt::Hidden) assert(!audio.serviceWakePage(false));
        if (prompt == Prompt::Expire) nowMs += 2500;
        if (prompt == Prompt::Alert) assert(audio.requestAlert());
        if (prompt == Prompt::TxError) return false;
    }
    return true;
}

int main() {
#if FASTBEE_JC_V3_APP
    checkVolumeChanges();
#endif
    auto& audio = FastBee::AudioService::instance();
    using Phase = FastBee::AudioService::VoicePhase;
    char answer[256] = "old";
    auto expect = [&](Phase phase) {
        uint32_t remaining = 1;
        assert(audio.voicePresentation(answer, sizeof(answer), &remaining) == phase);
        assert(!remaining); // Only the running receiver exposes the five-second recording clock.
        assert((answer[0] != 0) == (phase == Phase::Retry));
    };
    expect(Phase::Disabled);
    char challenge[65], label[128];
    auto authorize = [&] {
        assert(audio.prepareVoice(challenge) && strlen(challenge) == 64);
        assert(!audio.cancelVoiceCapture(0) && !audio.cancelVoiceCapture(press));
        expect(Phase::Pair);
        assert(!audio.beginVoiceCapture() && !audio.openVoice("invalid"));
        const auto previous = opens;
        assert(audio.openVoice(challenge) && !audio.openVoice(challenge) && !audio.cancelVoice("invalid"));
        assert(!audio.beginVoiceCapture() && opens == previous);
        expect(Phase::Opening);
        audio.poll();
        assert(opens == previous + 1 && allocations == 1);
        expect(Phase::Ready);
    };
    audio.configure(true);
    assert(!audio.prepareVoice(challenge));
    audio.configureVoice(true);
    expect(Phase::Unpaired);
#if FASTBEE_JC_V3_APP
    stationMissing = true;
    assert(!audio.prepareVoice(challenge) && !challenge[0] && !allocations);
    stationMissing = false;
    assert(!audio.beginVoiceCapture() && !audio.capturing() && !httpWrites);
#endif
    audio.setVoiceCardVisible(true);
    assert(!handshakes && !allocations);
    // A trial must not redeem its proof after an unsafe stack placement.
    fieldMemory = stackFromLargest = true;
    simulatePressure(true);
    assert(audio.prepareVoice(challenge) && audio.openVoice(challenge));
    audio.poll();
    assert(audio.error() && !strcmp(audio.error(), "AUDIO_NO_MEMORY"));
    assert(!opens && !handshakes && !httpWrites);
    audio.poll();
    assert(!allocations);
    fieldMemory = stackFromLargest = false;
    simulatePressure(false);
    authorize();
    audio.setMuted(true);
    expect(Phase::Muted);
    audio.setMuted(false);
#if FASTBEE_JC_V3_APP
    assert(audio.grantLocalMic() && audio.reserveCamera() && audio.cameraReserved());
    expect(Phase::CameraBusy);
    assert(!audio.reserveCamera() && !audio.micPermitRemainingMs());
    assert(!audio.grantLocalMic() && !audio.beginLocalCapture() && !audio.beginVoiceCapture());
    audio.releaseCamera();
    assert(!audio.cameraReserved() && !audio.beginLocalCapture());
    expect(Phase::Ready);
#endif
    assert(audio.grantLocalMic());
    press = audio.beginLocalCapture();
    assert(press);
#if FASTBEE_JC_V3_APP
    assert(!audio.reserveCamera()); // queued before the worker has started
    observeNextSpeech();
#endif
    audio.poll();
    assert(!begins && !uploads && writes && allocations == 1);
#if FASTBEE_JC_V3_APP
    assert(Serial.stages.empty()); // local loopback never announces a voice turn
    const std::vector<int16_t> boosted(readsPerClip * 80, 0x0101 * 12);
    checkSpeech(boosted.data(), boosted.size());
#endif
    audio.revokeLocalMic();
    const auto before = writes;
    press = audio.beginVoiceCapture();
    assert(press && !audio.beginLocalCapture() && !audio.micPermitRemainingMs());
    expect(Phase::Starting);
    audio.poll();
    audio.voiceLabel(label, sizeof(label));
    assert(!strcmp(label,"hello") && writes > before && uploads == 1 && commits == 1);
#if FASTBEE_JC_V3_APP
    assert(Serial.stages == "begin rx send reply pa done ");
    Serial.stages.clear();
#endif
    bool textOnly = true;
    assert(audio.voicePresentation(answer, sizeof(answer), nullptr, &textOnly) == Phase::Ready && !textOnly);
    noTts = true;
    replyText.clear();
    for (int i = 0; i < 100; ++i) replyText += "好";
    const auto after = writes;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    assert(writes == after && uploads == 2 && commits == 2);
#if FASTBEE_JC_V3_APP
    observeNextSpeech();
#endif
    audio.poll();
    assert(writes > after && commits == 2 && !strcmp(audio.voiceDiagnostics().playback, "FALLBACK"));
#if FASTBEE_JC_V3_APP
    FastBee::VoiceLocalSpeech fallback;
    fallback.prepare(FastBee::VoiceLocalSpeech::Prompt::Fallback);
    std::vector<int16_t> decoded(observed.size());
    const size_t decodedCount = fallback.read(decoded.data(), decoded.size());
    checkSpeech(decoded.data(), decodedCount);
    assert(Serial.stages == "begin rx send reply "); // no cloud PCM, even after local fallback
    Serial.stages.clear();
#endif
    assert(audio.voicePresentation(answer, sizeof(answer), nullptr, &textOnly) == Phase::Ready && textOnly);
    assert(std::string(answer) == replyText.substr(0, 252) + "…");
    char shortText[8];
    assert(audio.voicePresentation(shortText, sizeof(shortText)) == Phase::Ready);
    assert(std::string(shortText) == "好…");
    replyText = "hello";
    cancelRead = true;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll(); audio.poll();
    audio.voiceLabel(label, sizeof(label));
    assert(!allocations && !strstr(label,"hello") && uploads == 2 && ends == 1);
#if FASTBEE_JC_V3_APP
    assert(Serial.stages == "begin rx ");
#endif
    cancelRead = false;
    authorize(); lostHold = true;
    press = audio.beginVoiceCapture(); assert(press);
    audio.poll(); audio.poll(); assert(!allocations && uploads == 2);
    lostHold = false;
    authorize();
    online = false; audio.poll(); online = true;
    assert(!allocations && !audio.beginVoiceCapture());
    assert(audio.prepareVoice(challenge));
    nowMs += 120001; audio.poll();
    assert(!allocations && !audio.openVoice(challenge));
    authorize(); failStart = true;
    press = audio.beginVoiceCapture(); assert(press);
    audio.poll(); failStart = false; nowMs += 1000; audio.poll();
    expect(Phase::Failed);
    assert(!allocations && uploads == 2);
    authorize();
    audio.configureVoice(false); audio.poll();
    assert(!allocations && !audio.prepareVoice(challenge) && audio.acceptsTones());

    noTts = false;
    readsPerClip = 100; // 500 ms of 16 kHz PCM16, split across two HTTP requests.
    auto successfulTurn = [&] {
        const auto oldBegins = begins, oldUploads = uploads, oldCommits = commits, oldWrites = writes;
        press = audio.beginVoiceCapture();
        assert(press && !audio.beginVoiceCapture() && !audio.beginLocalCapture());
        audio.poll();
        audio.voiceLabel(label, sizeof(label));
        assert(!strcmp(label, "hello") && !audio.error() && !audio.capturing());
        assert(begins == oldBegins + 1 && uploads == oldUploads + (readsPerClip * 160 + 8191) / 8192);
        assert(commits == oldCommits + 1 && writes > oldWrites && !task && !rx && allocations == 1);
    };
    auto released = [&] {
        audio.poll();
        audio.voiceLabel(label, sizeof(label));
        assert(!task && !rx && !allocations && !audio.capturing() && !audio.beginVoiceCapture());
        assert(!strstr(label, "hello"));
    };

    // An explicit stop also revokes idle trials and pending handoffs.
    audio.configureVoice(true);
    assert(audio.prepareVoice(challenge) && audio.grantLocalMic());
    audio.stopAndRevoke();
    expect(Phase::Closing);
    assert(!audio.micPermitRemainingMs() && !audio.openVoice(challenge));
    released();
    authorize();
    assert(audio.grantLocalMic());
    const auto previousEnds = ends;
    audio.stopAndRevoke();
    audio.stopAndRevoke();
    assert(!audio.micPermitRemainingMs() && !audio.beginVoiceCapture());
    released();
    assert(ends == previousEnds + 1 && audio.acceptsTones());

    using Action = FastBee::VoiceLocalAction;
    assert(Action::parse("on-e781af").kind == Action::On);
    assert(Action::parse("rule-hi-off-30-e781af").kind == Action::Draft);
    for (auto bad : {"vol-0", "light-101", "vol-02", "on-00", "off-6", "read-fe", "on-20",
                     "rule-hi-off-100-61", "on-61-62", "on-0a", "reboot", "on-e49080"})
        assert(Action::parse(bad).kind == Action::None);
    audio.configureVoice(true);
    authorize();
    Action action;
    for (int scenario = 0; scenario < 8; ++scenario) {
        localHint = "vol-35";
        press = audio.beginVoiceCapture();
        assert(press); audio.poll();
        uint32_t ticket = 0;
        uint32_t left = 0;
        assert(audio.voicePresentation(answer, sizeof(answer), &left, nullptr, &ticket) == Phase::Confirm);
        assert(left == 15000);
        assert(ticket && ticket == audio.pendingVoiceChoice() && strstr(answer, "35%"));
        assert(!audio.takeImmediateVoiceChoice(ticket, action)); // temporary pairing
        assert(!audio.beginVoiceCapture() && !audio.takeVoiceChoice(ticket, action));
        audio.finishVoiceChoice(ticket + 1, true);
        assert(!audio.takeVoiceChoice(ticket, action));
        if (scenario == 2) {
            nowMs += 14999;
            assert(audio.voicePresentation(answer, sizeof(answer), &left) == Phase::Confirm && left == 1);
            ++nowMs;
            uint32_t stale = ticket;
            audio.voicePresentation(answer, sizeof(answer), &left, nullptr, &stale);
            assert(!left && !stale && !audio.pendingVoiceChoice());
            audio.poll();
        }
        if (scenario == 3) { audio.setMuted(true); audio.setMuted(false); }
        if (scenario == 4) { assert(audio.setVolume(0) && audio.setVolume(50)); }
        if (scenario == 5) { assert(audio.requestAlert()); audio.poll(); }
        if (scenario == 7) {
            online = false;
            assert(!audio.pendingVoiceChoice());
        }
        audio.finishVoiceChoice(ticket, scenario != 1);
        if (scenario == 7) online = true;
        if (scenario == 6) {
            online = false;
            assert(!audio.takeVoiceChoice(ticket, action));
            online = true; // No replay even if connectivity recovers before the next poll.
        }
        assert(audio.takeVoiceChoice(ticket, action) == (scenario == 0));
        if (!scenario) {
            assert(action.kind == Action::SetVolume && action.value == 35);
            audio.reportVoiceChoice(ticket, "done");
            audio.voiceLabel(label, sizeof(label)); assert(!strcmp(label, "done"));
        }
        assert(!audio.pendingVoiceChoice() && !audio.takeVoiceChoice(ticket, action));
    }
    localHint = "rule-hi-on-30-e781af";
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    uint32_t draftId = 0, remaining = 0;
    assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && strstr(answer, "独立语音"));
    assert(!audio.pendingVoiceChoice() && !audio.voiceDraft(action, draftId, remaining));
    localHint.clear();
    audio.stopAndRevoke();
    released();

    // Thirty turns under one grant. Exercise both the last valid 5 ms input
    // frame before the press deadline and an exact-capacity PCM reply.
    audio.configureVoice(true);
    authorize();
    const auto singleGrant = opens;
    for (unsigned i = 0; i < 30; ++i) {
        readsPerClip = i == 29 ? 999 : 100;
        replyBytes = i == 29 ? 640000 : 320;
        timedPlayback = i == 29;
#if FASTBEE_JC_V3_APP
        playbackBlocks = 0;
        if (i == 28) {
            // Padding longer than the entire fade, followed by a full-scale
            // negative onset within a block. Quiet samples must survive.
            delayedReply.assign(913, INT16_MIN);
            for (unsigned j = 0; j < 411; ++j) delayedReply[j] = j == 390 ? -31 : 0;
            observeNextSpeech();
        }
#endif
        const auto priorWrites = writes;
        successfulTurn();
#if FASTBEE_JC_V3_APP
        if (i == 28) {
            checkSpeech(delayedReply.data(), delayedReply.size());
            delayedReply.clear();
        }
#endif
        if (timedPlayback) assert(writes - priorWrites == 4005);
        timedPlayback = false;
        assert(opens == singleGrant);
    }
    readsPerClip = 100;
    replyBytes = 320;

    const auto beforeDrop = uploads, beforeCommit = commits, beforeWrite = writes;
    dropChunk = true;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    assert(!online && uploads == beforeDrop + 1 && commits == beforeCommit);
    released();
    online = true;
    dropChunk = false;
    released(); // Reconnecting must not retry the unresolved chunk or its commit.
    assert(uploads == beforeDrop + 1 && commits == beforeCommit && writes == beforeWrite);
    authorize();
    successfulTurn();

    const auto beforeCancel = uploads, cancelledCommits = commits, cancelledWrites = writes;
    cancelRead = true;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    released();
    cancelRead = false;
    assert(uploads == beforeCancel && commits == cancelledCommits && writes == cancelledWrites);
    for (bool duringPlayback : {false, true}) {
        authorize();
        const auto priorCommits = commits, priorUploads = uploads;
        alertDuringRx = !duringPlayback;
        alertDuringTx = duringPlayback;
#if FASTBEE_JC_V3_APP
        Serial.stages.clear();
#endif
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        alertDuringRx = alertDuringTx = false;
        assert(!rx && !audio.capturing() && !strcmp(audio.toneState(), "queued"));
        assert(!audio.pendingVoiceChoice() && !audio.finishLocalCapture(press));
        assert(commits == priorCommits + unsigned(duringPlayback));
        assert(uploads == priorUploads + (duringPlayback ? 2U : 0U));
        const auto beforeAlert = writes;
        audio.poll();
        assert(writes == beforeAlert + 25 && !strcmp(audio.toneState(), "transmitted"));
#if FASTBEE_JC_V3_APP
        assert(Serial.stages == (duringPlayback ? "begin rx send reply pa " : "begin rx "));
#endif
        released();
        assert(writes == beforeAlert + 25);
    }
    // With voice enabled but the network unavailable, all four local phrases
    // must still play without a microphone, voice session, or recording buffer.
    online = false;
    const auto priorOpens = opens, priorBegins = begins, priorUploads = uploads;
    for (const char* phrase : {"notice", "warning", "restored", "done"}) {
        const auto priorWrites = writes;
        assert(audio.requestPhrase(phrase) && !audio.requestPhrase(phrase));
#if FASTBEE_JC_V3_APP
        observeNextSpeech();
#endif
        audio.poll();
        assert(writes > priorWrites && !strcmp(audio.toneState(), "transmitted"));
#if FASTBEE_JC_V3_APP
        for (const auto& clip : FastBee::kAudioPhrases)
            if (!strcmp(clip.key, phrase)) checkSpeech(clip.pcm, clip.samples);
        assert(!observeSpeech);
#endif
        assert(!allocations && !rx && !task && !audio.micPermitRemainingMs());
    }
    assert(opens == priorOpens && begins == priorBegins && uploads == priorUploads);
    online = true;
    authorize();
    successfulTurn();
    audio.configureVoice(false);
    released();

    for (unsigned i = 0; i < 20; ++i) {
        const auto priorEnds = ends;
        audio.configure(true);
        audio.configureVoice(true);
        authorize();
        successfulTurn();
        audio.configureVoice(false);
        released();
        assert(ends == priorEnds + 1 && !audio.prepareVoice(challenge) && audio.acceptsTones());
        audio.configure(false);
        released();
        assert(!audio.acceptsTones());
    }
    assert(!renewals && !saves && !audio.voiceBindingStatus().bound);
    audio.configure(true);
    audio.configureVoice(true);
    auto bind = [&](bool expected) {
        assert(audio.prepareVoice(challenge, true));
        assert(audio.voiceBindingStatus().pending);
        assert(!audio.openVoice(challenge)); // no downgrading a pending persistent request
        assert(audio.openVoice(challenge, true));
        issueBinding = true;
        audio.poll();
        issueBinding = false;
        audio.poll();
        const auto status = audio.voiceBindingStatus();
        assert(status.bound == expected && !status.pending && status.failed != expected);
        assert(expected == !nvsRecord.empty());
    };
    failSave = true;
    bind(false);
    failSave = false;
    // A short trial must not accept a device credential, and an older server
    // omitting the device credential cannot fulfil a persistent request.
    assert(audio.prepareVoice(challenge) && !audio.openVoice(challenge, true));
    assert(audio.openVoice(challenge));
    issueBinding = true;
    audio.poll(); audio.poll();
    issueBinding = false;
    assert(audio.prepareVoice(challenge, true) && audio.openVoice(challenge, true));
    audio.poll(); audio.poll();
    assert(!audio.voiceBindingStatus().bound && !saves);
    bind(true);
    assert(!audio.prepareVoice(challenge) && saves == 1);
#if FASTBEE_JC_V3_APP
    Serial.stages.clear();
    Serial.space = 3; // Congested CDC must not block an otherwise valid turn.
#endif
    successfulTurn();
    assert(!renewals);
#if FASTBEE_JC_V3_APP
    assert(Serial.stages.empty());
    Serial.space = 64;
#endif
    const auto previousTLS = handshakes;
    // Reserve the complete 60 s turn and 20.5 s playback on a 120 s session.
    nowMs += 39500;
    successfulTurn();
    assert(renewals == 1 && saves == 1 && previousTLS + 1 == handshakes);
#if FASTBEE_JC_V3_APP
    assert(Serial.stages == "renew begin rx send reply pa done ");
    Serial.stages.clear();
#endif
    nowMs += 120001;
    audio.poll(); audio.poll();
    assert(!allocations && renewals == 1 && audio.voiceBindingStatus().bound);
    expect(Phase::Bound);
    online = false;
    expect(Phase::Offline);
    assert(!audio.beginVoiceCapture());
    audio.setVoiceCardVisible(true);
    assert(!allocations);
    online = true;
    // Entering the page can only handshake. No HTTP or codec work on
    // warm-up, expiry, cancellation, a hidden page or an interrupted task.
    const auto warmWrites = httpWrites;
    const auto previousReads = reads;
    const auto beforeWarmTLS = handshakes;
#if FASTBEE_JC_V3_APP
    // The new page can render before the monitor has finished closing.
    assert(audio.reserveCamera());
    audio.setVoiceCardVisible(true);
    expect(Phase::CameraBusy);
    assert(Serial.stages.empty() && handshakes == beforeWarmTLS && !allocations);
    audio.releaseCamera();
#endif
    audio.setVoiceCardVisible(true);
    audio.setVoiceCardVisible(true);
    expect(Phase::Bound);
    assert(handshakes == beforeWarmTLS + 1 && allocations == 1 && !audio.capturing());
#if FASTBEE_JC_V3_APP
    assert(Serial.stages == "warm ");
    Serial.stages.clear();
#endif
    nowMs += 15000;
    audio.poll();
    assert(!allocations);
    audio.setVoiceCardVisible(false);
    audio.setVoiceCardVisible(true);
    assert(!allocations); // bounded even across repeated page changes
    audio.setVoiceCardVisible(false);
#if FASTBEE_JC_V3_APP
    // The camera can also reserve its resources after dispatch but before
    // the warm worker gets CPU time. It must not start a TLS handshake.
    nowMs += 60001;
    deferTLS = true;
    audio.setVoiceCardVisible(true);
    assert(pendingTLS && audio.reserveCamera());
    task = true;
    pendingTLS(tlsArg);
    task = deferTLS = false;
    pendingTLS = nullptr;
    assert(Serial.stages.empty() && handshakes == beforeWarmTLS + 1);
    audio.releaseCamera();
    audio.setVoiceCardVisible(false);
    audio.poll();
    assert(!allocations);
#endif
    nowMs += 60001;
    failStart = true;
    audio.setVoiceCardVisible(true);
    failStart = false;
    assert(allocations == 1 && handshakes == beforeWarmTLS + 1 && !audio.capturing());
    audio.setVoiceCardVisible(false);
    audio.poll();
    assert(!allocations && httpWrites == warmWrites);
    // TLS prewarming also checks what remains after allocating its stack.
    nowMs += 60001;
    fieldMemory = stackFromLargest = true;
    simulatePressure(true);
    audio.setVoiceCardVisible(true);
    assert(allocations == 1 && handshakes == beforeWarmTLS + 1 && httpWrites == warmWrites);
    audio.setVoiceCardVisible(false);
    audio.poll();
    assert(!allocations);
    fieldMemory = stackFromLargest = false;
    simulatePressure(false);
    for (int scenario = 0; scenario < 8; ++scenario) {
        audio.setVoiceCardVisible(false);
        nowMs += 60001;
        deferTLS = true;
        audio.setVoiceCardVisible(true);
        assert(pendingTLS && allocations == 1);
        if (scenario == 0) audio.setVoiceCardVisible(false);
        if (scenario == 1) online = false;
        if (scenario == 2) audio.configureVoice(false);
        if (scenario >= 3) {
            press = audio.beginVoiceCapture();
            assert(press);
            nowMs += 400;
            audio.poll();
            expect(Phase::Starting);
            if (scenario == 3) assert(!audio.finishLocalCapture(press));
            if (scenario == 4) assert(audio.requestAlert());
            if (scenario == 5) audio.setVoiceCardVisible(false);
            if (scenario == 6) nowMs += 1200;
        }
        audio.poll();
        assert(!rx && allocations == 1 && httpWrites == warmWrites);
        task = true;
        pendingTLS(tlsArg);
        task = deferTLS = false;
        pendingTLS = nullptr;
        assert(!rx && reads == previousReads && httpWrites == warmWrites);
        if (scenario == 7) break;
        audio.poll();
        assert(!allocations);
        online = true;
        audio.configureVoice(true);
    }
    const auto beforeTurn = handshakes;
    simulatePressure(true);
    nowMs += 49;
    audio.poll();
    expect(Phase::Starting);
    assert(httpWrites == warmWrites && audio.holdLocalCapture(press));
    simulatePressure(false);
    audio.poll();
    assert(handshakes == beforeTurn && renewals == 2 && !rx);
    successfulTurn();
    assert(renewals == 2);
    localHint = "rule-hi-off-30-e781af";
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    const uint32_t draftTicket = audio.pendingVoiceChoice();
    assert(draftTicket && !audio.voiceDraft(action, draftId, remaining));
    audio.finishVoiceChoice(draftTicket, true);
    assert(audio.takeVoiceChoice(draftTicket, action));
    assert(audio.voiceDraft(action, draftId, remaining));
    assert(draftId == draftTicket && action.kind == Action::Draft && action.value == 30 && remaining);
    audio.reportVoiceChoice(draftTicket, "done");
    nowMs += 299999;
    assert(audio.voiceDraft(action, draftId, remaining) && remaining == 1);
    ++nowMs;
    assert(!audio.voiceDraft(action, draftId, remaining));
    localHint.clear();
    audio.configureVoice(false); audio.poll();
    assert(!allocations && audio.voiceBindingStatus().bound);
    changedBoard = true;
    audio.configureVoice(true);
    assert(!audio.beginVoiceCapture() && !audio.voiceBindingStatus().bound);
    changedBoard = false;
    audio.configureVoice(false); audio.configureVoice(true);
    expect(Phase::Bound);
    const auto oldUploads = uploads, oldBegins = begins;
    assert(!audio.learnWakeWord("HI") && !audio.learnWakeWord("一二") && !audio.learnWakeWord("小蜜蜂\n"));
    assert(audio.learnWakeWord("小蜜蜂") && audio.wakeStatus().remainingMs==180000);
    assert(!audio.beginLocalCapture());
    assert(audio.grantLocalMic());
    wakeInput=true;
    for (unsigned i=1;i<=3;++i) {
        press=audio.beginLocalCapture();
        assert(press);
        audio.poll();
        assert(!rx && audio.wakeStatus().count==i);
    }
    audio.revokeLocalMic();
    assert(!wakeRecord.empty() && audio.wakeStatus().enabled && !audio.wakeStatus().handsFree);
    const auto learned = wakeRecord;
    const unsigned fullPrompt = (FastBee::kWakeReply.samples + 79U) / 80U + 5U;
    assert(FastBee::kWakeReply.pcm == FastBee::clip_awake + 400 && FastBee::kWakeReply.samples == 6520);
    assert(!audio.requestPhrase("awake"));
    audio.configureVoice(false);
    assert(!allocations && audio.wakeStatus(true).enabled);
    audio.configureVoice(true);
#if FASTBEE_JC_V3_APP
    assert(audio.reserveCamera() && !audio.serviceWakePage(true));
    audio.poll();
    assert(!rx && !audio.wakePending() && !audio.beginHandsFreeCapture());
    audio.releaseCamera();
#endif
    audio.serviceWakePage(true);
    prompt = Prompt::Normal;
    assert(audio.setVolume(37));
    audio.poll();
    assert(promptBlocks == fullPrompt);
    prompt = Prompt::Off;
    assert(audio.setVolume(50));
    assert(!rx && audio.serviceWakePage(true) && !audio.serviceWakePage(true));
    assert(!audio.beginHandsFreeCapture());
    assert(!strcmp(audio.wakeStatus().state,"awake") && begins==oldBegins && uploads==oldUploads);
    nowMs+=8001;
    interruptWake=true;
    audio.serviceWakePage(true);
    audio.poll(); audio.poll();
    assert(!rx && !interruptWake && !audio.serviceWakePage(false));
    wakeInput=false;
    assert(audio.clearWakeWord() && !audio.wakeStatus().enabled && wakeRecord.empty() && !allocations);
    assert(audio.learnWakeWord("你好蜜蜂"));
    nowMs+=180000;
    audio.poll();
    assert(!allocations && !audio.wakeStatus().remainingMs && !audio.wakeStatus().enabled);
    press = audio.beginVoiceCapture();
    assert(press && !audio.finishLocalCapture(press));
    audio.poll();
    assert(renewals == 2 && uploads == oldUploads);
    const auto rejectedBegin = [&](unsigned status, const std::string& body, const char* message) {
        const auto before = begins;
        beginError = status;
        beginBody = body;
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll(); audio.poll();
        expect(Phase::Retry);
        assert(audio.error() && !strcmp(audio.error(), "VOICE_BEGIN"));
        nowMs += 3000;
        audio.poll();
        expect(Phase::Retry); // Memory recovery cannot clear a server error.
        assert(!strcmp(answer, message));
        assert(!allocations && !rx && uploads == oldUploads && begins == before + 1);
    };
    rejectedBegin(503, "", "启动服务不可用 503");
    rejectedBegin(429, R"({"code":"VOICE_BUSY"})", "启动请求受限 429");
    rejectedBegin(429, R"({"code":"VOICE_QUOTA_EXCEEDED"})", "今日语音对话次数已用完");
    rejectedBegin(429, R"({"code":"VOICE_QUOTA_DISABLED"})", "本部门已停用语音对话");
    rejectedBegin(503, R"({"code":"VOICE_MODEL_NOT_CONFIGURED"})", "请检查后台模型设置");
    rejectedBegin(503, std::string(81, 'x'), "启动服务不可用 503");
    rejectedBegin(503, R"({"code":"VOICE_QUOTA_EXCEEDED"})", "启动服务不可用 503");
    beginError = 0;
    const auto rejected = begins;
    assert(rejected == oldBegins + 7);
    // An intermediary can reject the transport without revoking the binding.
    // Only a complete device-specific denial on renewal invalidates NVS.
    for (auto status : {503U, 429U, 401U, 403U, 403U}) {
        renewalError = status;
        const bool denied = status == 403 && !renewalBody.empty();
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll(); audio.poll();
        assert(!allocations && !rx && oldUploads == uploads && rejected == begins);
        assert(audio.error() && !strcmp(audio.error(), "VOICE_RENEW"));
        assert(audio.voiceBindingStatus().bound != denied && nvsRecord.empty() == denied);
        expect(denied ? Phase::Failed : Phase::Retry);
        if (status == 429 || status == 503)
            assert(strstr(answer, status == 429 ? "续期请求受限 429" : "续期服务不可用 503"));
        if (status == 403) renewalBody = R"({"code":"VOICE_NOT_AUTHORIZED"})";
    }
    renewalError = 0;
    assert(nvsRecord.empty() && !audio.beginVoiceCapture());
    bind(true);
    successfulTurn();
    localHint = "rule-lo-on-0-e781af";
    for (int scenario = 0; scenario < 4; ++scenario) {
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        const auto ticket = audio.pendingVoiceChoice();
        assert(ticket);
        audio.finishVoiceChoice(ticket, true);
        assert(audio.takeVoiceChoice(ticket, action) && audio.voiceDraft(action, draftId, remaining));
        assert(draftId == ticket && remaining == 300000);
        if (scenario == 0) { audio.configure(false); audio.configure(true); }
        if (scenario == 1) { audio.setSuspended(true); audio.setSuspended(false); }
        if (scenario == 2) { audio.configureVoice(false); audio.configureVoice(true); }
        if (scenario == 3) audio.stopAndRevoke();
        assert(!audio.voiceDraft(action, draftId, remaining));
        audio.poll();
        assert(!allocations && audio.voiceBindingStatus().bound);
    }
    localHint.clear();
    audio.configureVoice(false); audio.poll();
    failForget = true;
    assert(!audio.forgetVoiceBinding() && !nvsRecord.empty());
    failForget = false;
    assert(audio.forgetVoiceBinding() && nvsRecord.empty());
    audio.configureVoice(true);
    assert(!audio.voiceBindingStatus().bound && !audio.beginVoiceCapture());
    bind(true);
    const auto beforeDiscard = uploads;
    releaseDuringInit = true;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll(); audio.poll();
    expect(Phase::Cancelled);
    releaseDuringInit = false;
    assert(!rx && uploads == beforeDiscard && !allocations);
    // Re-press immediately while the cancelled notice is still on screen.
    expireInput = true;
    press = audio.beginVoiceCapture();
    assert(press);
    expect(Phase::Starting);
    audio.poll(); audio.poll();
    expect(Phase::TimedOut);
    expireInput = false;
    assert(!rx && uploads == beforeDiscard && !allocations);
    nowMs += 1500;
    expect(Phase::Bound);
    codecDelay = 32;
    successfulTurn();
    codecDelay = 0;
    // A refusal with no action header must never leave a confirmation ticket.
    // A transient shortfall may delay the next press but cannot start RX early.
    replyText = "未执行电机操作。请在触屏核对。";
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && replyText == answer);
    assert(!audio.pendingVoiceChoice());
    replyText = "hello";
    for (unsigned mode = 0; mode < 5; ++mode) {
        const auto starts = begins, sent = commits, beforeHttp = httpWrites, previousReads = reads;
        simulatePressure(true);
        press = audio.beginVoiceCapture();
        assert(press && !audio.beginVoiceCapture());
        nowMs += 49;
        audio.poll();
        expect(Phase::Starting);
        assert(!rx && reads == previousReads && httpWrites == beforeHttp && audio.holdLocalCapture(press));
        if (mode == 0) { // Just the stack was waiting to be reclaimed.
            simulatePressure(false);
            audio.poll();
            assert(begins == starts + 1 && commits == sent + 1 && !rx);
            continue;
        }
        if (mode == 1) assert(!audio.finishLocalCapture(press));
        if (mode == 2) dramBlock = 70000; // insufficient total DRAM
        if (mode == 3) {
            dramFree = 100000;
            dramBlock = 55799;
            stackFromLargest = true; // 55799 - 12800 is one byte below reserve
        }
        if (mode == 4) dramFree = 60415;  // even the cleanup worker cannot start
        ++nowMs;
        audio.poll();
        stackFromLargest = false;
        audio.poll();
        if (mode == 4) {
            expect(Phase::Closing);
            simulatePressure(false);
            nowMs += 999;
            audio.poll();
            assert(allocations == 1 && !audio.beginVoiceCapture() && httpWrites == beforeHttp);
            ++nowMs;
            audio.poll();
        }
        assert(!allocations && !rx && !audio.capturing() && audio.voiceBindingStatus().bound);
        if (mode == 1) expect(Phase::Cancelled);
        else {
            expect(Phase::Retry);
            assert(strstr(answer, "可用内存不足") && !strcmp(audio.error(), "AUDIO_NO_MEMORY"));
        }
        simulatePressure(false);
        audio.poll();
        assert(!audio.holdLocalCapture(press) && !audio.finishLocalCapture(press));
        assert(begins == starts && commits == sent && reads == previousReads);
        successfulTurn();
    }
    const auto rejectedCommit = [&](const char* body, const char* message) {
        commitBody = body;
        const auto oldCommits = commits;
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll(); audio.poll();
        assert(commits == oldCommits + 1 && !allocations && !rx);
        assert(audio.error() && !strcmp(audio.error(), "VOICE_SUBMIT"));
        expect(Phase::Retry);
        assert(!strcmp(answer, message));
    };
    rejectedCommit(R"({"code":"VOICE_ASR_FAILED"})", "语音识别服务异常");
    rejectedCommit(R"({"code":"VOICE_MODEL_FAILED"})", "模型回答失败");
    rejectedCommit(R"({"code":"untrusted"})", "提交服务不可用 502");
    commitBody.clear();
    // Codec failure retains the complete answer and cannot re-submit the turn.
    playbackFailure = true;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    playbackFailure = false;
    assert(audio.voicePresentation(answer, sizeof(answer), nullptr, &textOnly)==Phase::Ready && textOnly);
    assert(replyText == answer && !strcmp(audio.voiceDiagnostics().playback,"AUDIO_TX"));
    successfulTurn();
    // A persistent query consumes its own ticket once. Older servers may
    // still supply a spoken confirmation, which must stay silent here.
    for (const char* hint : {"overview", "memory", "mqtt", "wifi", "uptime", "volume", "weather", "read-e781af"}) {
        localHint = hint;
        const auto priorWrites = writes;
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        const auto ticket = audio.pendingVoiceChoice();
        assert(ticket && writes == priorWrites && !audio.takeImmediateVoiceChoice(ticket + 1, action));
        assert(audio.takeImmediateVoiceChoice(ticket, action) && action.immediate());
        assert(!audio.takeImmediateVoiceChoice(ticket, action) && !audio.takeVoiceChoice(ticket, action));
        const char* result = action.kind == Action::Volume ? "当前音量 50%" :
            action.kind == Action::Weather ? "曲靖，晴，气温-3.2摄氏度" :
            action.kind == Action::Memory ? "内部可用内存 78 KB" :
            action.kind == Action::Overview ? "WiFi 已连接  MQTT 未连接\n内存可用 77 KB  音量 50%\n已运行 1 小时 2 分" :
            action.kind == Action::Mqtt ? "MQTT 已连接" : action.kind == Action::Wifi ? "WiFi 未连接" :
            action.kind == Action::Uptime ? "已运行 0 小时 1 分 2 秒" : "暂无有效读数";
        const auto previous = audio.voiceDiagnostics().local, networkWrites = httpWrites;
        audio.reportVoiceChoice(ticket, result);
        audio.reportVoiceChoice(ticket, "wrong");
        audio.poll();
        audio.voiceLabel(label, sizeof(label));
        assert(!strcmp(label, result) && writes > priorWrites && networkWrites == httpWrites);
        assert(audio.voiceDiagnostics().local == previous + 1 && audio.voiceDiagnostics().released);
    }
    // The first successful release grants only one device in this binding.
    auto proposal = [&](const char* hint, const char* binding, bool automatic, uint32_t rev = 9) {
        localHint = hint;
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        auto t = audio.pendingVoiceChoice();
        assert(t && !audio.takeImmediateVoiceChoice(t, action));
        assert(!audio.peekVoiceChoice(t + 1, action) && audio.peekVoiceChoice(t, action) && action.control());
        assert(audio.prepareVoiceControl(t, binding, rev, FastBee::SensorConfigEpoch::current(), 15, "confirm") == automatic);
        if (!automatic && binding) {
            assert(audio.pendingVoiceChoice() == t && !audio.takeVoiceChoice(t, action));
            audio.voicePresentation(answer, sizeof(answer));
            assert(!strcmp(answer, "confirm"));
            const auto priorWrites = writes;
            audio.poll();
            assert(writes > priorWrites && audio.pendingVoiceChoice()==t);
        }
        return t;
    };
    auto approve = [&](uint32_t t, bool accepted = true) {
        if (audio.pendingVoiceChoice()) audio.finishVoiceChoice(t, true);
        assert(audio.takeVoiceChoice(t, action) && !audio.takeVoiceChoice(t, action));
        const auto before = commits, sent = writes;
        audio.reportVoiceChoice(t, action.kind == Action::MotorStop ? "停止请求已提交，请核对电机" : "submitted", accepted);
        cancelFeedback = action.kind == Action::MotorForward;
        audio.poll();
        assert(commits == before && writes > sent && !audio.pendingVoiceChoice());
        if (cancelFeedback) assert(!strcmp(audio.voiceDiagnostics().playback, "CANCELLED"));
        cancelFeedback = false;
    };
    approve(proposal("vol-35", "local.volume", false));
    approve(proposal("vol-25", "local.volume", true));
    approve(proposal("light-40", "local.brightness", false));
    approve(proposal("motor-forward", "motor.A", false));
    approve(proposal("motor-reverse", "motor.A", true));
    approve(proposal("motor-stop", "motor.A", true));
    approve(proposal("motor-forward", "motor.B", false));
    approve(proposal("motor-forward", "motor.B", false, 10));
    FastBee::SensorConfigEpoch::advance();
    approve(proposal("motor-stop", "motor.B", false, 10));
    nowMs += 15000;
    approve(proposal("motor-forward", "motor.B", false, 10));
    approve(proposal("motor-stop", "motor.B", true, 10), false);
    auto cancelled = proposal("motor-forward", "motor.B", false, 10);
    audio.finishVoiceChoice(cancelled, false);
    assert(!audio.takeVoiceChoice(cancelled, action));
    auto stale = proposal("motor-stop", "motor.B", false, 10);
    FastBee::SensorConfigEpoch::advance();
    audio.finishVoiceChoice(stale, true);
    assert(!audio.takeVoiceChoice(stale, action));
    approve(proposal("on-e781af", "output.1", false));
    approve(proposal("off-e781af", "output.1", true));
    audio.setVoiceCardVisible(false);
    approve(proposal("on-e781af", "output.1", false));
    audio.resetVoiceControls();
    approve(proposal("off-e781af", "output.1", false));
    auto missing = proposal("motor-forward", nullptr, false);
    assert(!audio.pendingVoiceChoice() && !audio.takeVoiceChoice(missing, action));
    for (const char* hint : {"on-e781af", "off-e781af", "light-40", "rule-hi-on-30-e781af", "volume"}) {
        localHint = hint;
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        const auto ticket = audio.pendingVoiceChoice();
        assert(ticket);
        if (localHint == "volume") nowMs += 15000;
        assert(!audio.takeImmediateVoiceChoice(ticket, action));
        audio.finishVoiceChoice(ticket, false);
    }
    localHint.clear();
    audio.configureVoice(false);
    audio.poll();
    assert(!allocations);
    psramBlock = 639999;
    audio.configureVoice(true);
    assert(!audio.beginVoiceCapture() && !allocations);
    expect(Phase::Retry);
    assert(strstr(answer, "可用内存不足"));
    const auto beforeRecovery = httpWrites;
    nowMs += 1500;
    audio.poll();
    expect(Phase::Retry); // Fragmented PSRAM still prevents cold admission.
    psramBlock = 800000;
    dramFree = 72383;
    nowMs += 1500;
    audio.poll();
    expect(Phase::Retry); // Keep the original preflight budget.
    dramFree = 85496;
    dramBlock = 51188;
    nowMs += 1500;
    audio.poll();
    expect(Phase::Retry); // Releasing a failed stack alone is not recovery.
    dramBlock = 57332;
    nowMs += 1499;
    audio.poll();
    expect(Phase::Retry);
    ++nowMs;
    audio.poll();
    expect(Phase::Bound);
    assert(!audio.voiceBindingStatus().failed && !strcmp(audio.voiceDiagnostics().reason, "AUDIO_NO_MEMORY"));
    assert(!allocations && !rx && httpWrites == beforeRecovery && !audio.capturing());
    // A failed task creation gets the same bounded recovery, but cannot
    // reopen the microphone or redeem the failed press when memory returns.
    press = audio.beginVoiceCapture();
    assert(press);
    failStart = true;
    audio.poll();
    failStart = false;
    audio.poll();
    expect(Phase::Retry);
    assert(strstr(answer, "AUDIO_TASK_ALLOC") && !audio.holdLocalCapture(press));
    nowMs += 1500;
    audio.poll();
    expect(Phase::Bound);
    assert(!allocations && !rx && httpWrites == beforeRecovery && !audio.capturing());
    // With the measured idle block, the old stack left only 40948 bytes.
    // The new worker can start even when its stack comes from this block.
    stackFromLargest = true;
    const auto beforeIdleTurn = commits;
    press = audio.beginVoiceCapture();
    assert(press);
    audio.poll();
    assert(commits == beforeIdleTurn + 1 && !rx);
    stackFromLargest = false;
    simulatePressure(false);
    audio.configureVoice(false);
    audio.poll();
    audio.configureVoice(true);
    assert(!audio.setWakeHandsFree(true));
    // Restore a pre-option template. Its missing consent field defaults off.
    audio.configureVoice(false);
    wakeRecord = learned.substr(0, learned.size() - sizeof(uint16_t));
    audio.configureVoice(true);
    assert(audio.wakeStatus().enabled && !audio.wakeStatus().handsFree);
    assert(!audio.setWakeHandsFree(true) && !audio.setWakeHandsFree(true,1999));
    assert(!audio.setWakeHandsFree(true,5001) && !audio.wakeStatus().handsFree);
    assert(audio.setWakeHandsFree(true,2000) && !audio.beginHandsFreeCapture());
    audio.configureVoice(false);
    assert(!allocations && !audio.wakeStatus(true).handsFree);
    // A legacy persisted opt-in cannot grant capture after reload.
    wakeRecord=learned;
    const uint16_t oldConsent=0x4846;
    memcpy(wakeRecord.data()+wakeRecord.size()-sizeof(oldConsent),&oldConsent,sizeof(oldConsent));
    audio.configureVoice(true);
    assert(audio.wakeStatus().enabled && !audio.wakeStatus().handsFree && !audio.beginHandsFreeCapture());
    auto wake = [&]() {
        if (!audio.wakeStatus().handsFree) assert(audio.setWakeHandsFree(true,2000));
        wakeInput = true;
        assert(!audio.serviceWakePage(true));
        const auto priorTLS = handshakes;
        audio.setVoiceCardVisible(true);
        assert(handshakes == priorTLS);
        prompt = Prompt::Normal;
        promptBlocks = 0;
        const auto start = nowMs;
        audio.poll();
        // 600 ms synthetic word + 100 ms endpoint + 435 ms fully drained playback.
        assert(reads == 140 && promptBlocks == fullPrompt && nowMs - start == 1135);
        prompt = Prompt::Off;
        wakeInput = false;
        assert(!rx && audio.serviceWakePage(true));
        audio.setVoiceCardVisible(true); // no speculative TLS ahead of the wake event
    };
    auto resetWindow = [&]() {
        online = true;
        question = Question::Off;
        assert(!audio.serviceWakePage(false));
        audio.setVoiceCardVisible(false);
        audio.configureVoice(false);
        audio.poll();
        audio.poll();
        assert(!rx && !allocations && !audio.beginHandsFreeCapture());
        audio.configureVoice(true);
    };
    // Cold press during wake RX. A held contact may use recovered memory,
    // but release, cancellation, expiry and page loss must never be replayed.
    for (unsigned scenario = 0; scenario < 7; ++scenario) {
        const auto starts = begins, sent = commits, beforeHttp = httpWrites;
        assert(!audio.serviceWakePage(true));
        pressDuringWakeMs = 10;
        wakeInput = true;
        audio.poll();
        wakeInput = false;
        assert(press && !rx && !pressDuringWakeMs && allocations == 1);
        expect(Phase::Starting);
        assert(!audio.beginVoiceCapture() && !audio.cancelVoiceCapture(press + 1));
        audio.poll();
        assert(allocations == 1 && httpWrites == beforeHttp);
        if (scenario == 1) assert(!audio.finishLocalCapture(press));
        if (scenario == 2) assert(audio.cancelVoiceCapture(press));
        if (scenario == 3) audio.setVoiceCardVisible(false);
        if (scenario == 4) nowMs += 251;
        if (scenario == 5) {
            nowMs += 250;
            // Failure takes place a tick after the scheduler sampled 'now'.
            advanceClock = true;
            audio.poll();
            advanceClock = false;
            expect(Phase::Retry);
            assert(strstr(answer, "可用内存不足") && allocations == 1);
        }
        // The screen withdraws wake eligibility while a finger is down.
        assert(!audio.serviceWakePage(false));
        if (scenario == 6) { online = false; audio.poll(); online = true; }
        simulatePressure(false);
        if (!scenario) assert(audio.holdLocalCapture(press));
        audio.poll();
        if (!scenario) assert(begins == starts + 1 && commits == sent + 1);
        else assert(begins == starts && commits == sent && httpWrites == beforeHttp && !audio.capturing());
        resetWindow();
    }
    // The same cold press is admissible with 76036 free and a 51188 block.
    // Only a stack actually taken from that block leaves too little headroom.
    for (bool split : {false, true}) {
        const auto starts = begins, sent = commits, beforeHttp = httpWrites;
        fieldMemory = true;
        stackFromLargest = split;
        assert(!audio.serviceWakePage(true));
        pressDuringWakeMs = 75;
        wakeInput = true;
        audio.poll();
        wakeInput = false;
        assert(!rx && !pressDuringWakeMs && press && audio.holdLocalCapture(press));
        assert(dramFree == 76036 && dramBlock == 51188 && httpWrites == beforeHttp);
        assert(!audio.serviceWakePage(false));
        audio.poll();
        if (split) {
            assert(audio.error() && !strcmp(audio.error(), "AUDIO_NO_MEMORY"));
            audio.poll();
            expect(Phase::Retry);
            assert(allocations == 1 && !rx && httpWrites == beforeHttp && !audio.capturing());
            assert(begins == starts && commits == sent && !audio.holdLocalCapture(press));
            stackFromLargest = false;
            audio.poll();
            assert(httpWrites == beforeHttp); // Recovery itself cannot replay the press.
            press = audio.beginVoiceCapture();
            assert(press);
            audio.poll();
        }
        assert(begins == starts + 1 && commits == sent + 1 && !rx);
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && !strcmp(answer, "hello"));
        fieldMemory = false;
        simulatePressure(false);
        resetWindow();
    }
    // The listener exits 75 ms after the gesture, beyond the old 50 ms
    // grace period. A second case deliberately misses the 250 ms queue cap.
    for (unsigned drain : {75U, 251U}) {
        replyText = "未执行电机操作。请在触屏核对。";
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && replyText == answer);
        assert(!audio.pendingVoiceChoice() && !rx);
        replyText = "hello";
        const auto starts = begins, sent = commits, sessions = opens;
        assert(!audio.serviceWakePage(true));
        pressDuringWakeMs = drain;
        wakeInput = true;
        audio.poll();
        wakeInput = false;
        assert(!pressDuringWakeMs && !rx && audio.holdLocalCapture(press));
        assert(!audio.serviceWakePage(false));
        audio.poll();
        assert(begins == starts && commits == sent);
        if (drain == 75) {
            expect(Phase::Starting);
            nowMs += 49;
            audio.poll();
            expect(Phase::Starting);
            assert(audio.holdLocalCapture(press) && !rx && begins == starts);
            simulatePressure(false);
            audio.poll();
            assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && !strcmp(answer, "hello"));
            assert(begins == starts + 1 && commits == sent + 1 && opens == sessions);
        } else {
            simulatePressure(false);
            audio.poll();
            assert(!audio.capturing() && !audio.holdLocalCapture(press));
            assert(begins == starts && commits == sent && opens == sessions);
        }
        resetWindow();
    }
    for (const auto mode : {Prompt::Mute, Prompt::Cancel, Prompt::Hidden, Prompt::Expire,
                            Prompt::Alert, Prompt::TxError, Prompt::RxStopError}) {
        const auto beforeHttp = httpWrites;
        assert(!audio.serviceWakePage(true));
        wakeInput = true;
        prompt = mode;
        promptBlocks = 0;
        audio.poll();
        assert(promptBlocks == (mode == Prompt::RxStopError ? 0U : 5U));
        prompt = Prompt::Off;
        wakeInput = false;
        audio.setMuted(false);
        assert(!rx && !audio.serviceWakePage(true) && !audio.beginHandsFreeCapture() && beforeHttp == httpWrites);
        if (mode == Prompt::Alert) {
            const auto n = writes;
            audio.poll();
            assert(writes == n + 25);
        }
        resetWindow();
    }
    // A just-retired worker may temporarily occupy the required block.
    // A second admission attempt must neither repeat the prompt nor extend its lease.
    wake();
    psramBlock = 639999;
    assert(!audio.beginHandsFreeCapture());
    nowMs += 500;
    psramBlock = 800000;
    assert(audio.serviceWakePage(true) && audio.beginHandsFreeCapture());
    uint32_t left = 0;
    assert(audio.voicePresentation(nullptr, 0, &left) == Phase::Listening && left == 4000);
    audio.cancelHandsFree();
    resetWindow();
    wake();
    nowMs += 1500;
    assert(!audio.beginHandsFreeCapture());
    resetWindow();
    // A fresh wake clears the previous result, unlike a real follow-up.
    // An exhausted admission window must not strand the listener for 8 s.
    {
        replyText = "上轮结果";
        press = audio.beginVoiceCapture();
        assert(press);
        audio.poll();
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && replyText == answer);
        replyText = "hello";
        const auto starts = begins, submitted = commits, chunks = uploads;
        wake();
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && !answer[0]);
        dramFree = 72383;
        assert(!audio.beginHandsFreeCapture() && audio.wakePending());
        nowMs += 1499;
        assert(audio.serviceWakePage(true) && !audio.beginHandsFreeCapture() && audio.wakePending());
        ++nowMs;
        audio.poll();
        expect(Phase::Retry);
        assert(strstr(answer, "可用内存不足") && !audio.wakePending() && !audio.beginHandsFreeCapture());
        assert(strcmp(audio.wakeStatus().state, "awake") && !rx && allocations == 1);
        simulatePressure(false);
        assert(!audio.serviceWakePage(true));
        // Let the page lease expire before the idle poll. Otherwise the
        // listener starts synchronously here, before wake() supplies audio.
        nowMs += 2500;
        audio.poll();
        expect(Phase::Bound);
        assert(!audio.wakePending() && !audio.beginHandsFreeCapture());
        wake();
        assert(begins == starts && commits == submitted && uploads == chunks);
        assert(audio.beginHandsFreeCapture());
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Listening && !answer[0]);
        question = Question::Speech;
        audio.poll();
        assert(begins == starts + 1 && commits == submitted + 1 && uploads > chunks);
        resetWindow();
    }
    for (auto scenario : {Question::Silence, Question::Tone, Question::Cancel, Question::Hidden,
                          Question::Expire, Question::Alert, Question::Long, Question::Offline, Question::Revoke}) {
        const auto starts = begins, chunks = uploads, sessions = opens;
        wake();
        assert(audio.beginHandsFreeCapture() && !audio.beginHandsFreeCapture());
        question = scenario;
        audio.poll();
        assert(!rx && !audio.capturing() && begins == starts && uploads == chunks && opens == sessions);
        if (scenario == Question::Alert) {
            const auto n = writes;
            audio.poll();
            assert(writes == n + 25);
        }
        resetWindow();
        if (scenario == Question::Revoke) assert(!audio.wakeStatus().handsFree && !audio.beginHandsFreeCapture());
    }
    // A failed synthesis cannot arm another capture after its local prompt.
    for (auto reason : {"TIMEOUT", "RATE", "EMPTY", "LIMIT", "AUDIO", "TRANSPORT", "BUDGET", "TEXT"}) {
        wake();
        assert(audio.beginHandsFreeCapture());
        question = Question::Speech;
        speechReason = reason;
        noTts = true;
        const auto before = commits;
        audio.poll();
        if (speechReason != "TEXT") audio.poll();
        const auto stats = audio.voiceDiagnostics();
        assert(stats.synthesisMs == 731 && speechReason == stats.reason && stats.released);
        assert(commits == before+1 && !strcmp(stats.playback, speechReason=="TEXT" ? "NONE" : "FALLBACK"));
        assert(audio.voicePresentation(answer, sizeof(answer), nullptr, &textOnly)==Phase::Ready && textOnly);
        nowMs += 120;
        assert(!audio.serviceWakePage(true) && !audio.beginHandsFreeCapture());
        assert(commits == before+1 && !rx);
        resetWindow();
    }
    speechReason.clear();
    noTts = false;
    const auto initialCommits = commits;
    for (unsigned n = 0; n < 3; ++n) {
        wake();
        assert(audio.beginHandsFreeCapture() && !audio.beginHandsFreeCapture());
        assert(audio.voicePresentation(answer, sizeof(answer), &remaining) == Phase::Listening && remaining == 4000);
        assert(!answer[0]);
        question = Question::Speech;
        questionLeadReads = n == 1 ? 0 : 40;
        const auto beforeReply = writes;
#if FASTBEE_JC_V3_APP
        Serial.stages.clear();
#endif
        audio.poll();
        assert(writes - beforeReply == (replyBytes / 2 + 79U) / 80U + 5U);
#if FASTBEE_JC_V3_APP
        assert(Serial.stages == "rx renew begin send reply pa done ");
#endif
        assert(!rx && commits == initialCommits + n + 1);
        assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && !strcmp(answer, "hello"));
        assert(!audio.serviceWakePage(true));
        nowMs += 119;
        assert(!audio.serviceWakePage(true));
        ++nowMs;
        assert(!audio.serviceWakePage(true) && !audio.beginHandsFreeCapture());
        resetWindow();
    }
    assert(!audio.beginHandsFreeCapture());
    resetWindow();
    wake();
    assert(audio.beginHandsFreeCapture());
    question = Question::Speech;
    audio.poll();
    const auto spent = begins;
    nowMs += 500;
    assert(!audio.serviceWakePage(true) && !audio.beginHandsFreeCapture());
    assert(begins == spent && !audio.serviceWakePage(true));
    assert(audio.voicePresentation(answer, sizeof(answer)) == Phase::Ready && !strcmp(answer, "hello"));
    resetWindow();
    assert(audio.setWakeHandsFree(false) && !audio.wakeStatus().handsFree);
    assert(audio.setWakeHandsFree(true,2000) && audio.learnWakeWord("你好蜜蜂") && !audio.wakeStatus().handsFree);
    assert(audio.clearWakeWord() && wakeRecord.empty() && !allocations);
#if FASTBEE_JC_V3_APP
    assert(audio.requestTone() && audio.reserveCamera());
    audio.poll();
    assert(audio.cameraReserved() && !audio.beginVoiceCapture());
    audio.releaseCamera();
    for (unsigned reason : {1U, 2U, 3U}) {
        const auto previous = commits, played = writes, uploaded = uploads;
        stopWaiting = reason;
        localHint = "motor-forward";
        press = audio.beginVoiceCapture();
        assert(press && !audio.reserveCamera());
        audio.poll();
        if (reason == 1) expect(Phase::Stopped);
        audio.poll();
        assert(commits == previous + (reason != 3) && (reason != 3 || uploads == uploaded));
        assert(writes == played && !allocations && !audio.pendingVoiceChoice() && !audio.error());
        assert(!audio.capturing() && audio.voiceBindingStatus().bound);
        stopWaiting = 0;
        localHint.clear();
        nowMs += 2000;
        expect(Phase::Bound);
    }
    // Both pages have a voice card. A positive visibility update for the
    // destination must not inherit a late answer, playback or control offer.
    enum class Refresh { OtherPage, NewLayout, DuringPlayback, SamePage };
    static Refresh change;
    for (auto next : {Refresh::OtherPage, Refresh::NewLayout, Refresh::DuringPlayback, Refresh::SamePage}) {
        change = next;
        audio.setVoiceCardVisible(true);
        const auto previous = commits, played = writes;
        const auto cloud = audio.voiceDiagnostics().cloud;
        if (change == Refresh::NewLayout) localHint = "motor-forward";
        refreshVoicePage = [](bool playing) {
            auto& localAudio = FastBee::AudioService::instance();
            if (playing != (change == Refresh::DuringPlayback) ||
                (playing && strcmp(localAudio.toneState(), "replaying"))) return;
            refreshVoicePage = nullptr;
            assert(localAudio.voicePresentation(nullptr, 0) == (playing ? Phase::Speaking : Phase::Sending));
            struct Snapshot { unsigned revision, activePageIndex; };
            const Snapshot target{change == Refresh::NewLayout ? 8U : 7U,
                                  change == Refresh::SamePage || change == Refresh::NewLayout ? 3U : 4U};
            const auto* snapshot = &target;
            struct { bool navigationOpen() const { return false; } } renderer;
            struct { unsigned ticket = 1; } voiceControl;
            const bool sleeping = false;
            const char confirmationCardId[] = "";
            unsigned voiceTurnRevision = 7, voiceTurnPage = 3, displayedTicket = 1, wakeRevision = 1, handsRevision = 1;
            bool handsDisplayed = true;
            const char* handsNotice = "old";
#include "voice_page.inc"
            const bool current = change == Refresh::SamePage;
            assert(bool(voiceTurnRevision) == current && bool(displayedTicket) == current);
            assert(bool(voiceControl.ticket) == current && bool(wakeRevision) == current);
            assert(bool(handsRevision) == current && handsDisplayed == current && bool(handsNotice) == current);
            localAudio.setVoiceCardVisible(true);
        };
        if (change == Refresh::SamePage) {
            successfulTurn();
            assert(audio.voiceDiagnostics().cloud == cloud + 1);
        } else {
            press = audio.beginVoiceCapture();
            assert(press);
            audio.poll();
            audio.poll();
            assert(writes == played + (change == Refresh::DuringPlayback ? 2U : 0U));
            assert(audio.voiceDiagnostics().cloud == cloud && !audio.pendingVoiceChoice());
            assert(!allocations && !audio.capturing() && !task && !rx && audio.voiceBindingStatus().bound);
            expect(Phase::Bound);
        }
        assert(!refreshVoicePage && commits == previous + 1);
        localHint.clear();
    }
#endif
    press = audio.beginVoiceCapture();
    assert(press && audio.forgetVoiceBinding());
    audio.poll();
    assert(!allocations && !audio.beginVoiceCapture() && !audio.voiceBindingStatus().bound);
}
