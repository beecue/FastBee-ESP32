#include "screen/SdBackground.h"
#include "core/AudioService.h"
#include "core/SpiBusInitializer.h"
#include <SD.h>
#include <driver/i2s_std.h>
#include <esp32-hal-periman.h>
#include <freertos/semphr.h>
#include <cassert>
#include <chrono>
#include <thread>
#include <fstream>
#include <iterator>

using namespace FastBee;
using namespace FastBee::SdMedia;
static auto& card = SDCardManager::getInstance();
static auto& features = RuntimeFeatureManager::instance();
static auto& audio = AudioService::instance();
static String error;

static void fixture(const char* file) {
    std::ifstream stream(file, std::ios::binary);
    assert(stream);
    sdFileContent.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    sdFileDeclaredSize = sdFileContent.size();
}

static void storage() {
    Source media{Kind::Music};
    uint8_t b[4] = {};
    assert(!card.readMedia(media, 0, b, 1) && !SD.begins);
    assert(card.configureAndMount("sd", 18, 23, 19, 5, 1000000, error));
    Source invalid{static_cast<Kind>(200)};
    assert(!card.readMedia(invalid, 0, b, 1) && !card.bindMedia(invalid));
    Source song{Kind::Music}, imageFile{Kind::Background};
    const auto opened = SD.opens;
    assert(card.bindMedia(song) && card.bindMedia(imageFile) && SD.opens == opened);
    assert(!card.bindMedia(song) && !card.readMedia(song, 1, b, 1));
    assert(card.writeFile("folder/music.wav", b, 1, false, error, "sd"));
    assert(card.mediaCurrent(song) && card.mediaCurrent(imageFile));
    assert(card.writeFile("./MUSIC.WAV.", b, 1, false, error, "sd"));
    assert(!card.mediaCurrent(song) && card.mediaCurrent(imageFile));
    assert(!card.readMedia(song, 0, b, 1));
    song = {Kind::Music};
    assert(card.bindMedia(song) && card.removeFile("BG.RGB", error, "sd"));
    assert(card.mediaCurrent(song) && !card.mediaCurrent(imageFile));
    assert(card.recover("sd", error) && !card.mediaCurrent(song));
    imageFile = {Kind::Background};
    assert(card.bindMedia(imageFile));
    assert(!card.readMedia(media, 0, b, MaxChunk + 1));
    assert(!card.readMedia(media, 1, b, 1));
    assert(card.readMedia(media, 0, b, 1) && *b == 'a');
    assert(card.readMedia(media, 2, b, 1) && *b == 'c');
    assert(!card.readMedia(media, UINT32_MAX, b, 2));
    ++sdMediaModified;
    assert(!card.readMedia(media, 0, b, 1));
    media = {Kind::Music};
    assert(card.readMedia(media, 0, b, 1));
    assert(card.writeFile("MUSIC.WAV", b, 2, false, error, "sd"));
    assert(!card.readMedia(media, 0, b, 1));
    media = {Kind::Music};
    assert(card.readMedia(media, 0, b, 1));
    sdMediaSeekFail = true;
    assert(!card.readMedia(media, 1, b, 1) && card.getStatus().recoverySuggested);
    assert(card.getStatus().lastFailureCode == "SD_MEDIA_READ_INCOMPLETE");
    assert(!card.mediaCurrent(imageFile) && !card.mediaCurrent(media));
    sdMediaSeekFail = false;
    assert(!card.readMedia(media, 1, b, 1));
    assert(card.recover("sd", error));
    assert(!card.readMedia(media, 0, b, 1));
    assert(card.getStatus().lastFailureCode == "SD_MEDIA_READ_INCOMPLETE");
    imageFile = {Kind::Background};
    assert(card.bindMedia(imageFile));
    media = {Kind::Music};
    assert(card.bindMedia(media));
    const auto failures = card.getStatus().ioFailures;
    sdReadFailAt = 1;
    assert(!card.readMedia(media, 0, b, 2) && card.getStatus().recoverySuggested);
    assert(!card.mediaCurrent(imageFile) && !card.mediaCurrent(media));
    assert(card.getStatus().ioFailures == failures + 1);
    assert(card.getStatus().lastFailureCode == "SD_MEDIA_READ_INCOMPLETE");
    sdReadFailAt = -1;
    assert(card.recover("sd", error));
    assert(card.getStatus().lastFailureCode == "SD_MEDIA_READ_INCOMPLETE");
}

template<class Predicate>
static void eventually(Predicate valid) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!valid()) {
        assert(std::chrono::steady_clock::now() < end);
        std::this_thread::yield();
    }
}

static void background() {
    Screen::SdBackground bg;
    uint16_t stripe[] = {123, 123};
    uint32_t now = 250;
    auto poll = [&]() { return bg.poll(now, 1, 2, false); };
    auto state = [&](const char* s) { return !strcmp(bg.status(), s); };
    auto drain = [&]() {
        eventually([] { return Screen::SdBackground::drained(); });
        assert(readerStarts == readerReaps && !mediaAllocations && !bg.bytes());
    };
    auto begin = [&]() {
        now += 300;
        assert(!poll() && state("loading"));
    };
    auto ready = [&]() {
        eventually(poll);
        assert(state("ready") && bg.bytes()==4 && mediaAllocations==1);
    };
    auto failed = [&](const char* reason) {
        eventually([] { return suspended.load(); });
        assert(!poll() && state(reason));
        drain();
        now += 500;
        assert(!poll() && state(reason));
        bg.reset();
    };
    assert(!poll() && !bg.bytes() && !readerStarts);
    features.background = true;
    gateReader = true;
    const auto opens = SD.opens;
    begin();
    bg.paint(stripe, 0, 2);
    assert(*stripe == 123 && !bg.bytes() && SD.opens==opens);
    gateReader = false;
    ready();
    bg.paint(stripe, 0, 2);
    assert(stripe[0]==0xf800 && stripe[1]==0x001f);
    assert(card.unmount("sd", &error, false));
    // Do not wait for the next scheduled recheck to revoke an unmounted image.
    assert(poll() && state("SD_BACKGROUND_UNAVAILABLE"));
    drain();
    assert(card.mount(error, "sd"));
    now += 500;
    assert(!poll() && !bg.bytes());
    features.background = false;
    assert(!poll() && state("idle"));
    features.background = true;

    sdFileContent.back() ^= 1;
    begin();
    failed("SD_BACKGROUND_CHECKSUM");
    sdFileContent.back() ^= 1;
    mediaLargest = 3;
    begin();
    failed("SD_BACKGROUND_MEMORY");
    mediaLargest = 1000000;
    for (auto mode : {0, 1}) {
        MemoryBudget::freeBytes = mode ? 80000 : 1024;
        denyReader = mode == 1;
        now += 300;
        assert(!poll() && state("SD_BACKGROUND_MEMORY") && !readerTask.joinable());
        bg.reset();
    }
    denyReader = false;
    spiMutexFailTake = true;
    const auto beforeBusy = SD.opens;
    begin();
    assert(spiMutexLastRequest == 0 && !readerTask.joinable());
    now += 2000;
    assert(!poll() && state("SD_BACKGROUND_BUSY") && SD.opens == beforeBusy);
    spiMutexFailTake = false;
    bg.reset();

    const uint8_t byte = 0;
    gateReader = true;
    begin();
    const auto beforeReplace = SD.opens;
    assert(card.recover("sd", error));
    gateReader = false;
    failed("SD_BACKGROUND_UNAVAILABLE");
    assert(SD.opens==beforeReplace);
    begin();
    ready();
    assert(card.writeFile("music.wav", &byte, 1, false, error, "sd"));
    assert(!poll() && state("ready"));
    assert(card.writeFile("./BG.RGB", &byte, 1, false, error, "sd"));
    assert(poll() && state("SD_BACKGROUND_UNAVAILABLE"));
    drain();
    bg.reset();

    // Simulate a blocked initial read and a blocked periodic verification.
    // The UI must continue before allowSdRead, revoke visible pixels, and
    // hold admission until completion and voluntary suspension are both seen.
    for (auto probe : {false,true}) {
        if (probe) { begin(); ready(); }
        sdReadEntered = allowSdRead = false;
        blockSdRead = gateSuspend = true;
        const int starts = readerStarts;
        if (probe) { now += 3000; assert(!poll()); }
        else begin();
        eventually([] { return sdReadEntered.load(); });
        for (int tick = 0; tick < 50; ++tick) {
            now += 10;
            assert(!poll());
        }
        assert(readerStarts == starts + (probe ? 0 : 1));
        features.background = false;
        assert(poll() == probe && state("cleanup_pending"));
        stripe[0] = 123;
        bg.paint(stripe, 0, 1);
        assert(*stripe == 123 && !Screen::SdBackground::drained());
        features.background = true;
        now += 500;
        assert(!poll() && state("cleanup_pending"));
        allowSdRead = true;
        eventually([] { return beforeSuspend.load(); });
        assert(!Screen::SdBackground::drained() && !poll() && state("cleanup_pending"));
        gateSuspend = blockSdRead = false;
        drain();
        assert(state("idle"));
    }

    // The in-flight payload remains private and allocated while VFS writes
    // into it. A timeout must not free the target out from under the reader.
    allowSdRead = sdReadEntered = false;
    mediaAllocationHook = [] { blockSdRead = true; };
    begin();
    eventually([] { return sdReadEntered.load(); });
    now += 30000;
    assert(!poll() && state("SD_BACKGROUND_TIMEOUT") && mediaAllocations==1 && bg.bytes()==4);
    assert(!Screen::SdBackground::drained());
    stripe[0]=123;
    bg.paint(stripe, 0, 1);
    assert(*stripe==123);
    allowSdRead = true;
    drain();
    blockSdRead = false;
    mediaAllocationHook = nullptr;
    bg.reset();

    // Delayed startup across uptime wrap cannot publish to a later screen.
    gateReader = true;
    now = UINT32_MAX - 310;
    begin();
    now += 30000;
    assert(!poll() && state("SD_BACKGROUND_TIMEOUT"));
    gateReader = false;
    drain();
    assert(!poll() && state("SD_BACKGROUND_TIMEOUT"));
    bg.reset();

    begin();
    ready();
    assert(bg.poll(now, 1, 2, true));
    drain();
    begin();
    ready();
    const int starts = readerStarts;
    sdFileContent[8] ^= 1;
    now += 3000;
    assert(!poll());
    eventually([] { return suspended.load(); });
    assert(poll() && state("SD_BACKGROUND_CHANGED") && readerStarts == starts);
    sdFileContent[8] ^= 1;
    drain();
    bg.reset();
    // Completed but not consumed when the renderer is torn down.
    begin();
    eventually([&] { return bg.bytes() == 4; });
    bg.reset();
    drain();

    // Revocation persists across an off/on pair between UI polls.
    gateReader = true;
    begin();
    const auto opensBeforeStop = SD.opens;
    features.background = false;
    Screen::SdBackground::requestStop();
    features.background = true;
    gateReader = false;
    eventually([] { return suspended.load(); });
    assert(!poll() && !bg.bytes() && SD.opens == opensBeforeStop);
    drain();

    sdReadFailAt = HeaderBytes;
    begin();
    failed("SD_BACKGROUND_READ");
    sdReadFailAt = -1;
    assert(card.getStatus().recoverySuggested && card.recover("sd", error));
    features.background = false;
    assert(!image(reinterpret_cast<const uint8_t*>(sdFileContent.data()), 16, 2, 1));
    assert(!image(reinterpret_cast<const uint8_t*>(sdFileContent.data()), 17, 1, 2));
}

static bool parse(const std::string& data) {
    Pcm pcm;
    return wav(reinterpret_cast<const uint8_t*>(data.data()), data.size(),
        [&](uint32_t at, uint8_t* out, size_t length) {
            if (at > data.size() || length > data.size() - at) return false;
            memcpy(out, data.data() + at, length);
            return true;
        }, pcm);
}

static void stopDuringRead() {
    blockSdRead = true;
    sdReadEntered = allowSdRead = false;
    assert(audio.requestSdPlayback());
    std::thread task(runWorker);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sdReadEntered.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool entered = sdReadEntered.load();
    Source pending{Kind::Background};
    if (entered) {
        // A separate caller cannot wait on a slow card or start a second song.
        assert(!card.bindMedia(pending));
        audio.stopSdPlayback();
        assert(!strcmp(audio.sdPlaybackState(), "stopping") && !audio.requestSdPlayback());
    }
    allowSdRead = true;
    task.join();
    blockSdRead = false;
    assert(entered && !strcmp(audio.sdPlaybackState(), "cancelled"));
    assert(!audio.sdPlaybackActive() && framesSent.empty() && !channelCount);
}

static void audioCases() {
    assert(parse(sdFileContent));
    for (int i : {0, 4, 8, 12, 16, 20, 22, 24, 28, 32, 34, 36, 40}) {
        auto corrupt = sdFileContent;
        corrupt[i] ^= 1;
        assert(!parse(corrupt));
    }
    auto metadata = sdFileContent;
    metadata.insert(12, std::string("JUNK\1\0\0\0x\0", 10));
    metadata[4] += 10;
    assert(parse(metadata));
    assert(!audio.requestSdPlayback());
    features.audio = true;
    MemoryBudget::freeBytes = 1024;
    assert(!audio.requestSdPlayback() && !audio.sdPlaybackActive());
    MemoryBudget::freeBytes = 80000;
    auto check = [](const char* expected) {
        assert(audio.requestSdPlayback() && !audio.requestSdPlayback());
        runWorker();
        assert(!strcmp(audio.sdPlaybackState(), expected));
        assert(audio.sdPlaybackActive() == (blockRelease || failDelete));
    };
    stopDuringRead();
    failInit = true;
    check("SD_AUDIO_INIT");
    failInit = false;
    failEnable = failDelete = true;
    check("cleanup_pending");
    assert(channelCount == 1 && !audio.requestSdPlayback() && framesSent.empty());
    MemoryBudget::freeBytes = 1024;
    audio.stopSdPlayback();
    assert(!workerFn && !strcmp(audio.sdPlaybackState(), "cleanup_pending"));
    MemoryBudget::freeBytes = 80000;
    failEnable = failDelete = false;
    audio.stopSdPlayback();
    runWorker();
    assert(!channelCount && !audio.sdPlaybackActive() && framesSent.empty());
    busyPin = 14;
    check("SD_AUDIO_PIN_BUSY");
    busyPin = -1;
    assert(audio.requestSdPlayback());
    audio.stopSdPlayback();
    runWorker();
    assert(!audio.sdPlaybackActive() && framesSent.empty());
    assert(audio.requestSdPlayback() && card.recover("sd", error));
    runWorker();
    assert(!strcmp(audio.sdPlaybackState(), "SD_AUDIO_READ") && framesSent.empty());
    const uint8_t byte = 0;
    assert(audio.requestSdPlayback() && card.writeFile("music.wav", &byte, 1, false, error, "sd"));
    const int opensBefore = SD.opens;
    runWorker();
    assert(!strcmp(audio.sdPlaybackState(), "SD_AUDIO_READ") && framesSent.empty());
    assert(SD.opens == opensBefore);
    onWrite = [] { audio.stopSdPlayback(); };
    check("cancelled");
    assert(framesSent.size() == 160);
    onWrite = [] { features.audio = false; };
    check("cancelled");
    assert(framesSent.size() == 320 && !audio.requestSdPlayback());
    features.audio = true;
    onWrite = nullptr;
    shortWrite = true;
    check("SD_AUDIO_TX");
    assert(framesSent.size() == 480 && !channelCount);
    shortWrite = false;
    framesSent.clear();
    blockRelease = true;
    check("cleanup_pending");
    assert(!audio.requestSdPlayback() && channelCount == 1);
    blockRelease = false;
    audio.stopSdPlayback();
    runWorker();
    assert(!audio.sdPlaybackActive() && !channelCount);
    framesSent.clear();
    onWrite = [] { assert(card.removeFile("MUSIC.WAV", error, "sd")); };
    check("SD_AUDIO_READ");
    assert(framesSent.size() == 160 && !channelCount);
    framesSent.clear();
    onWrite = [] {
        if (framesSent.size() == 12 * 160) assert(card.unmount("sd", &error, false));
    };
    check("SD_AUDIO_READ");
    assert(framesSent.size() == 13 * 160 && !audio.requestSdPlayback());
    assert(card.mount(error, "sd"));
    framesSent.clear();
    onWrite = [] { if (framesSent.size() == 12 * 160) audio.stopSdPlayback(); };
    check("cancelled");
    assert(framesSent.size() == 13 * 160 && !channelCount);
    framesSent.clear();
    onWrite = [] {
        if (framesSent.empty()) {
            const uint8_t b = 0;
            assert(card.writeFile("BG.RGB", &b, 1, false, error, "sd"));
            assert(card.writeFile("album/music.wav", &b, 1, false, error, "sd"));
        }
    };
    check("transmitted");
    assert(framesSent.size() == (9 + 4) * 160);
    assert(framesSent[0] == -4096 && framesSent[1] == -4096);
    assert(framesSent[1280] == 4095 && framesSent[1281] == 4095);
    for (size_t i = 1282; i < framesSent.size(); ++i) assert(framesSent[i] == 0);
    framesSent.clear();
    onWrite = [] { assert(!audio.shutdownSdPlayback() && !audio.requestSdPlayback()); };
    blockRelease = true;
    check("cleanup_pending");
    assert(framesSent.size() == 160 && channelCount == 1);
    blockRelease = false;
    assert(!audio.shutdownSdPlayback());
    runWorker();
    assert(audio.shutdownSdPlayback() && !channelCount && !audio.requestSdPlayback());
    assert(!strcmp(audio.sdPlaybackState(), "cancelled") && framesSent.size() == 160);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    storage();
    fixture(argv[1]);
    background();
    fixture(argv[2]);
    audioCases();
    assert(card.unmount("sd", &error));
    assert(SpiBusInitializer::instance().end(error));
}
