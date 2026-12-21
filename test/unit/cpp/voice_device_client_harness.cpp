// Synthetic PCM and a loopback-only HTTP peer. No credentials or network.
#include "protocols/VoiceDeviceClient.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>
using Client = FastBee::VoiceDeviceClient;
using State = Client::State;
using Fault = Client::Fault;
using Action = FastBee::VoiceLocalAction;
#if EXPECT_PANEL
constexpr bool panelBuild = true;
#else
constexpr bool panelBuild = false;
#endif

struct Access final : FastBee::VoiceAuthority {
    uint32_t now = 0;
    int64_t epoch = 1800000000;
    bool authorized = true, provider = true, consent = true, microphone = true, online = true;
    uint32_t nowMs() const override { return now; }
    int64_t epochSeconds() const override { return epoch; }
    bool deviceAuthorized() const override { return authorized; }
    bool providerReady() const override { return provider; }
    bool uploadConfirmed(uint32_t press) const override { return press && consent; }
    bool microphoneApproved(uint32_t press) const override { return press && microphone; }
    bool networkReady() const override { return online; }
};

enum class Scenario { Normal, Text, WrongTurn, PriorTurn, Truncated, Redirect, Quota, WrongFormat,
                      Duplicate, InvalidText, CancelCommit, Timeout, OddOutput, NoSession,
                      MissingToken, DuplicateToken, InvalidToken, CancelBegin, CancelChunk };
constexpr char challengeHex[] = "f2fbb5fa6424496f8a7b395487bd1c2faec97723b08892a83e09d0f237bae851";
constexpr char proofHex[] = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
struct Channel final : FastBee::VoiceChannel {
    Scenario scenario = Scenario::Normal;
    bool trustBundle = true, entropy = true;
    unsigned number = 0, turn = 0;
    int64_t expires = 1800000120;
    std::string bindingHeaders;
    std::string localHeaders;
    std::string answer = "hello";
    std::string replyAudio = "1234";
    unsigned opens = 0, begins = 0, chunks = 0, commits = 0, cancels = 0, ends = 0, connects = 0;
    unsigned closes = 0, failConnects = 0, writes = 0;
    bool revokeOnFailure = false, failWrite = false, loseResponse = false;
    uint32_t connectDelay = 0;
    bool expectImmediate = false;
    bool expectPanel = false;
    std::string request, response, uploaded;
    size_t cursor = 0;
    size_t fragment = 3, reads = 0;
    bool surplus = false;
    Client* owner = nullptr;
    Access* access = nullptr;
    bool provisioned() const override { return trustBundle; }
    bool pairingMaterial(uint8_t nonce[32], uint8_t mac[6]) override {
        if (!entropy) return false;
        for (unsigned i = 0; i < 32; ++i) nonce[i] = i;
        const uint8_t station[] = {0x02, 0x12, 0x34, 0xab, 0xcd, 0xef};
        std::memcpy(mac, station, sizeof(station));
        return true;
    }
    bool connect() override {
        ++connects;
        if (connects <= failConnects) {
            access->now += connectDelay;
            if (revokeOnFailure) access->authorized = false;
            return false;
        }
        request.clear();
        response.clear();
        cursor = 0;
        return true;
    }
    void close() override { ++closes; }
    bool sha256(const uint8_t* data, size_t length, uint8_t digest[32]) override {
        if (length == 44) {
            for (unsigned i = 0; i < 32; ++i) assert(data[i] == i);
            assert(!memcmp(data + 32, "021234ABCDEF", 12));
            const auto hex = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
            for (int i = 0; i < 32; ++i)
                digest[i] = hex(challengeHex[2*i]) * 16 + hex(challengeHex[2*i+1]);
            return true;
        }
        assert(uploaded.size() == length && !memcmp(data, uploaded.data(), length));
        std::memset(digest, 0xab, 32);
        return true;
    }
    size_t write(const uint8_t* data, size_t length) override {
        ++writes;
        if (failWrite) return length - 1;
        assert(length > 0 && length <= 1024);
        request.append(reinterpret_cast<const char*>(data), length);
        return length;
    }
    bool has(const std::string& value) const {
        return request.find(value) != std::string::npos;
    }
    void respond() {
        assert(has(" HTTP/1.1\r\nHost: voice.example.test\r\n"));
        assert(has("Content-Type: application/octet-stream\r\n"));
        assert(!has("Cookie:") && !has("Authorization:") && !has("Origin:") && !has("?"));
        const std::string prefix = "POST /device-ai/v1/voice/";
        assert(request.find(prefix) == 0);
        const auto op = request.substr(prefix.size(), request.find(' ', prefix.size()) - prefix.size());
        const size_t offset = request.find("\r\n\r\n") + 4;
        assert(offset >= 4 && offset <= request.size());
        assert(!has("X-Voice-Stepper:"));
        assert(has("X-Voice-Feedback: 1\r\n") == (op == "commit" && expectPanel));
        const auto panel = request.find("X-Voice-Panel:");
        if (op == "commit" && expectPanel) {
            assert(expectImmediate && has("X-Voice-Panel: 1\r\n"));
            assert(panel == request.rfind("X-Voice-Panel:"));
        } else assert(panel == std::string::npos);
        const auto bytes = request.size() - offset;
        assert(has("Content-Length: " + std::to_string(bytes) + "\r\n"));
        assert(op == "chunk" || !bytes);
        response = "HTTP/1.1 204 No Content\r\n\r\n";
        if (op == "open") {
            ++opens;
            number = turn = 0;
        }
        // Request and turn numbers belong to one short session. Never accept
        // a credential from the previous session when the sequence restarts.
        assert(opens && opens < 10);
        const std::string session = "00000000-0000-4000-8000-00000000000" + std::to_string(opens);
        const char tokenByte = opens == 1 ? 'd' : static_cast<char>('0' + opens);
        const std::string token = "X-Voice-Token: " + std::string(64, tokenByte) + "\r\n";
        if (op == "open") {
            if (has("X-Voice-Device: ")) {
                assert(has("X-Voice-Device: " + std::string(64, 'e') + "\r\n"));
                assert(!has("X-Voice-Proof:"));
            } else assert(has(std::string("X-Voice-Proof: ") + proofHex + "\r\n"));
            assert(!has("X-Voice-Request:") && !has("X-Voice-Token:") && !has("X-Voice-Session:") && !has(challengeHex));
            assert(has("X-Voice-Format: pcm-s16le-16000-mono\r\n"));
            assert(has("X-Voice-Max-Input: 10000\r\n") && has("X-Voice-Max-Output: 10000\r\n"));
            std::string json = "{\"id\":\"" + session +
                "\",\"expiresAt\":" + std::to_string(expires) +
                ",\"maxInput\":10000,\"maxOutput\":10000,\"maxChunk\":8192}";
            if (scenario == Scenario::NoSession) json = "{}";
            response = "HTTP/1.1 200 OK\r\n" + bindingHeaders;
            if (scenario == Scenario::InvalidToken) response += "X-Voice-Token: " + std::string(64, 'A') + "\r\n";
            else if (scenario != Scenario::MissingToken) response += token;
            if (scenario == Scenario::DuplicateToken) response += token;
            response += "Content-Type: application/json\r\nContent-Length: " +
                std::to_string(json.size()) + "\r\n\r\n" + json;
            return;
        }
        assert(!has("X-Voice-Device:") && !has("X-Voice-Proof:") && !has(proofHex));
        assert(has(token) && has("X-Voice-Request: " + std::to_string(++number) + "\r\n"));
        assert(has("X-Voice-Session: " + session + "\r\n"));
        if (op == "end") { ++ends; assert(!has("X-Voice-Turn:")); return; }
        if (op == "begin") {
            ++begins;
            ++turn;
            uploaded.clear();
            if (scenario == Scenario::CancelBegin) owner->requestCancel();
            if (scenario == Scenario::Quota) response = "HTTP/1.1 429 Quota\r\nContent-Length: 0\r\n\r\n";
        }
        assert(has("X-Voice-Turn: " + std::to_string(turn) + "\r\n"));
        if (op == "chunk") {
            assert(bytes && !(bytes % 2) && bytes <= 8192);
            assert(has("X-Voice-Seq: " + std::to_string(uploaded.size() / 8192) + "\r\n"));
            uploaded.append(request.data() + offset, bytes);
            ++chunks;
            if (scenario == Scenario::CancelChunk) owner->requestCancel();
        } else if (op == "cancel") {
            ++cancels;
        } else if (op == "commit") {
            ++commits;
            assert(has("X-Voice-Local: 1\r\n"));
            assert(has("X-Voice-Overview: 1\r\n"));
            assert(has("X-Voice-Immediate: 1\r\n") == expectImmediate);
            assert(has("X-Voice-Length: " + std::to_string(uploaded.size()) + "\r\n"));
            std::string digest;
            for (int i = 0; i < 32; ++i) digest += "ab";
            assert(has("X-Voice-SHA256: " + digest + "\r\n"));
            if (scenario == Scenario::CancelCommit) owner->requestCancel();
            if (scenario == Scenario::Redirect) {
                response = "HTTP/1.1 307 Redirect\r\nLocation: https://elsewhere.invalid\r\n\r\n";
                return;
            }
            const unsigned replyTurn = scenario == Scenario::WrongTurn ? turn + 1 :
                                       scenario == Scenario::PriorTurn ? turn - 1 : turn;
            const std::string text = scenario == Scenario::InvalidText ? "\xc0\x80" : answer;
            std::string audio = scenario == Scenario::Text ? "" : replyAudio;
            if (scenario == Scenario::OddOutput) audio += "a";
            response = "HTTP/1.1 200 OK\r\nContent-Type: ";
            response += scenario == Scenario::WrongFormat ? "text/html" : "application/octet-stream";
            response += "\r\nContent-Length: " + std::to_string(text.size() + audio.size()) +
                "\r\nX-Voice-Turn: " + std::to_string(replyTurn) +
                "\r\nX-Voice-Text-Length: " + std::to_string(text.size()) +
                "\r\nX-Voice-Audio-Length: " + std::to_string(audio.size()) + "\r\n";
            if (scenario == Scenario::Duplicate) response += "X-Voice-Turn: 1\r\n";
            response += localHeaders + "\r\n" + text + audio;
            if (scenario == Scenario::Truncated) response.pop_back();
        } else assert(op == "begin");
    }
    int read(uint8_t* destination, size_t length) override {
        ++reads;
        if (loseResponse) return 0;
        if (response.empty()) {
            respond();
            if (surplus && has("/begin ")) response += "unexpected";
        }
        if (scenario == Scenario::Timeout && has("/commit ")) {
            access->now += 50000;
            return -1;
        }
        const auto n = std::min({length, response.size() - cursor, fragment});
        std::memcpy(destination, response.data() + cursor, n);
        cursor += n;
        return static_cast<int>(n);
    }
};

struct Test {
    Access access;
    Channel channel;
    uint8_t buffer[10000]{};
    uint8_t sample[9000]{};
    Client client{channel, access, buffer, sizeof(buffer)};
    Test() {
        channel.owner = &client;
        channel.access = &access;
        std::memset(sample, 0x55, sizeof(sample));
    }
    bool pair() {
        char challenge[65];
        if (!client.createChallenge(challenge)) return false;
        assert(!strcmp(challenge, challengeHex) && !channel.connects);
        assert(client.challengeRemainingMs() == 120000 && !client.begin(1));
        const bool opened = client.open();
        assert(!client.challengeRemainingMs() && !client.open() && client.sessionReady() == opened);
        return opened;
    }
    void wiped() const { for (uint8_t b : buffer) assert(b == 0); }
    void noReply() const {
        const auto reply = client.reply();
        assert(!reply.text && !reply.pcm && !reply.bytes && reply.action.kind == Action::None);
        wiped();
    }
    void record(unsigned press, size_t bytes) {
        assert(client.begin(press) && !client.uploadAttempted());
        assert(bytes >= 320 && bytes <= sizeof(sample));
        for (size_t i = 0; i < bytes; ++i)
            sample[i] = static_cast<uint8_t>(0x80 + press + i / 320);
        assert(client.append(press, sample, 320));
        assert(!client.append(press - 1, sample, 320) && !client.release(press - 1));
        if (bytes > 320) assert(client.append(press, sample + 320, bytes - 320));
        assert(channel.uploaded.empty() && !client.uploadAttempted());
    }
    void success(unsigned press) {
        const auto writes = channel.writes;
        assert(!client.begin(press - 1) && channel.writes == writes);
        const size_t bytes = press % 2 ? sizeof(sample) : 320;
        const bool textOnly = press % 3 == 0;
        const bool proposal = press % 3 == 2;
        channel.answer = "第" + std::to_string(press) + "轮回答";
        channel.replyAudio.assign(2 * press, static_cast<char>(press));
        channel.replyAudio[1] = '\0';
        channel.localHeaders = proposal ? "X-Voice-Local: vol-" + std::to_string(press) + "\r\n" : "";
        channel.scenario = textOnly ? Scenario::Text : Scenario::Normal;
        client.setImmediate(channel.expectImmediate = true);
        channel.expectPanel = panelBuild;
        record(press, bytes);
        assert(client.release(press) && client.uploadAttempted() && client.fault() == Fault::None);
        assert(channel.uploaded.size() == bytes && !memcmp(sample, channel.uploaded.data(), bytes));
        assert(!client.release(press) && !client.begin(press + 1));
        const auto reply = client.reply();
        assert(reply.text && channel.answer == reply.text);
        assert(reply.action.kind == (proposal ? Action::SetVolume : Action::None));
        assert(reply.action.value == (proposal ? press : 0));
        if (textOnly) assert(!reply.pcm && !reply.bytes);
        else {
            assert(reply.pcm && reply.bytes == channel.replyAudio.size());
            assert(!memcmp(reply.pcm, channel.replyAudio.data(), reply.bytes));
        }
        client.consumed();
        assert(client.sessionReady());
        noReply();
    }
};

static void thirtyBoundTurns() {
    Test t;
    t.access.now = UINT32_MAX - 25000;
    char challenge[65], credential[65]{};
    t.channel.bindingHeaders = "X-Voice-Device: " + std::string(64, 'e') + "\r\n";
    assert(t.client.createChallenge(challenge) && t.client.open(&credential));
    t.channel.bindingHeaders.clear();
    // Each simulated cycle costs six seconds. The negotiated playback
    // reserve forces two renewals without another pairing or a second client.
    for (unsigned press = 1; press <= 30; ++press) {
        t.client.poll();
        assert(t.client.sessionReady());
        assert(t.client.needsRenewal() == (press == 11 || press == 21));
        if (t.client.needsRenewal()) {
            const unsigned connects = t.channel.connects;
            if (press == 11) t.channel.failConnects = connects + 1;
            t.channel.expires = t.access.epoch + 120;
            assert(t.client.renew(credential) && t.channel.has("X-Voice-Device: "));
            assert(t.channel.connects == connects + (press == 11 ? 2 : 1));
            assert(!t.client.needsRenewal());
        }
        t.channel.fragment = press % 2 ? 7 : 768;
        t.success(press);
        assert(t.channel.opens == 1 + (press - 1) / 10 && t.channel.turn == 1 + (press - 1) % 10);
        assert(t.channel.begins == press && t.channel.commits == press);
        assert(t.channel.chunks == press + (press + 1) / 2);
        t.access.now += 6000;
        t.access.epoch += 6;
    }
    assert(t.client.end() && !t.channel.cancels && t.channel.ends == 1);
    t.noReply();
}

static void recoverWithoutReplay() {
    for (auto failure : {Scenario::PriorTurn, Scenario::Truncated, Scenario::Timeout,
                         Scenario::Quota, Scenario::MissingToken}) {
        Test t;
        char credential[65]{};
        std::memset(credential, 'e', 64);
        assert(t.client.renew(credential));
        t.success(1);
        t.channel.scenario = failure;
        const bool renewal = failure == Scenario::MissingToken;
        const bool refused = failure == Scenario::Quota;
        if (renewal) {
            t.access.now += 60000;
            t.access.epoch += 60;
            t.channel.expires = t.access.epoch + 120;
            assert(t.client.needsRenewal() && !t.client.renew(credential));
        } else if (refused) {
            assert(!t.client.begin(2));
        } else {
            // Even a valid proposal in a late or incomplete reply must not escape.
            t.channel.localHeaders = "X-Voice-Local: vol-99\r\n";
            t.record(2, 320);
            assert(!t.client.release(2) && t.client.uploadAttempted());
        }
        assert(t.client.state() == State::Failed);
        assert(t.client.fault() == (refused ? Fault::Quota : failure == Scenario::Timeout ? Fault::Timeout :
                                    failure == Scenario::Truncated ? Fault::Network : Fault::Protocol));
        assert(t.channel.opens == (renewal ? 2U : 1U));
        assert(t.channel.cancels == (renewal ? 0U : 1U) && t.channel.ends == t.channel.cancels);
        t.noReply();
        const unsigned writes = t.channel.writes;
        t.client.poll();
        assert(!t.client.release(2) && !t.client.begin(2) && !t.client.renew(credential));
        assert(t.client.end() && t.channel.writes == writes);
        t.channel.scenario = Scenario::Normal;
        assert(t.client.renew(credential) && t.client.sessionReady());
        // A failed renewal did not consume press 2. All failed turns did,
        // and their recovery reply on press 3 must be text only.
        t.success(renewal ? 2 : 3);
        assert(t.channel.opens == (renewal ? 3U : 2U) && t.channel.turn == 1);
        assert(t.channel.begins == (renewal ? 2U : 3U));
        assert(t.channel.commits == (renewal || refused ? 2U : 3U));
        assert(t.channel.chunks == (renewal ? 3U : refused ? 4U : 5U));
        assert(t.client.end());
        t.noReply();
    }
}

int main() {
    if (std::string(FastBee::kVoiceHost) != "voice.example.test") {
        Test t;
        assert(!t.pair() && !t.client.begin(1) && !t.channel.connects);
        return 0;
    }
    thirtyBoundTurns();
    recoverWithoutReplay();
    for (size_t fragment : {1U, 11U, 128U, 768U}) {
        Test t;
        t.channel.fragment = fragment;
        assert(t.pair() && t.client.begin(1));
        // Whole responses require just one transport read each, including
        // the session JSON that arrived together with its HTTP header.
        if (fragment == 768) assert(t.channel.reads == 2);
        assert(t.client.append(1, t.sample, 2) && t.client.release(1));
        assert(!strcmp(t.client.reply().text, "hello") && t.client.reply().bytes == 4);
        t.client.consumed();
        assert(t.client.end());
    }
    {
        Test t;
        t.channel.fragment = 768;
        t.channel.surplus = true;
        assert(t.pair() && !t.client.begin(1) && !t.channel.chunks);
    }
    {
        Test t;
        t.access.now = 0xfffff000U;
        assert(t.pair() && !t.client.needsRenewal());
        // Negotiated 10000 bytes, rounded up to 313 ms plus 500 ms.
        t.access.now += 59186;
        assert(!t.client.needsRenewal());
        ++t.access.now;
        assert(t.client.needsRenewal());
    }
    {
        Test t;
        assert(t.pair());
        t.access.epoch += 58;
        assert(!t.client.needsRenewal());
        ++t.access.epoch;
        assert(t.client.needsRenewal() && t.client.sessionReady());
    }
    for (int skew : {1, 3, 4, -120}) {
        Test t;
        t.access.epoch -= skew;
        if (skew > 3 || skew == -120) {
            assert(!t.pair() && t.client.fault() == Fault::Clock);
        } else {
            assert(t.pair());
            t.access.now += 120000;
            assert(!t.client.sessionReady());
        }
    }
    for (int missing = 0; missing < 6; ++missing) {
        Test t;
        if (!missing) t.channel.trustBundle = false;
        if (missing == 1) t.access.authorized = false;
        if (missing == 2) t.access.provider = false;
        if (missing == 3) t.channel.entropy = false;
        if (missing == 4) t.access.online = false;
        if (missing == 5) t.access.epoch = 0;
        assert(!t.pair() && !t.client.begin(1) && !t.channel.connects && t.client.fault() == Fault::Denied);
    }
    const std::string issued = "X-Voice-Device: " + std::string(64, 'e') + "\r\n";
    for (uint32_t idle : {29999U, 30000U, 65001U}) {
        Test t;
        t.access.now = UINT32_MAX - 10000;
        assert(t.pair());
        const unsigned prior = t.channel.closes;
        t.access.now += idle;
        if (t.client.needsRenewal()) {
            char credential[65]{};
            std::memset(credential, 'e', 64);
            assert(t.client.renew(credential));
        }
        assert(t.client.begin(1));
        assert(t.channel.closes == prior + (idle >= 30000));
    }
    for (int failure = 0; failure < 7; ++failure) {
        Test t;
        char credential[65]{};
        std::memset(credential, 'e', 64);
        t.channel.failConnects = failure == 1 ? 2 : failure >= 4 && failure <= 5 ? 0 : 1;
        t.channel.revokeOnFailure = failure == 2;
        t.channel.connectDelay = failure == 3 ? 2500 : 30;
        t.channel.failWrite = failure == 4;
        t.channel.loseResponse = failure == 5;
        if (failure == 6) assert(!t.pair());
        else assert(t.client.renew(credential) == (failure == 0));
        assert(t.channel.connects == (failure < 2 ? 2U : 1U));
        assert(t.channel.writes == (failure == 0 || failure == 4 || failure == 5 ? 1U : 0U));
        assert(!t.channel.chunks && !t.channel.commits && !t.channel.begins);
    }
    for (const auto& headers : {std::string{}, issued + issued, "X-Voice-Device: " + std::string(64, 'E') + "\r\n",
                                "X-Voice-Device: " + std::string(64, 'd') + "\r\n", issued}) {
        Test t;
        char challenge[65], credential[65]{};
        t.channel.bindingHeaders = headers;
        if (headers == issued) t.channel.scenario = Scenario::NoSession;
        assert(t.client.createChallenge(challenge) && !t.client.open(&credential));
        for (char c : credential) assert(!c);
        assert(!t.channel.begins && !t.channel.chunks && !t.client.sessionReady());
    }
    {
        Test t;
        char credential[65]{};
        assert(!t.client.renew(credential));
        std::memset(credential, 'e', 64);
        t.access.authorized = false;
        assert(!t.client.renew(credential) && !t.channel.connects);
        t.access.authorized = true;
        char challenge[65];
        assert(t.client.createChallenge(challenge));
        assert(!t.client.renew(credential) && !t.channel.connects);
    }
    for (int revoke = 0; revoke < 4; ++revoke) {
        Test t;
        t.access.now = UINT32_MAX - 20;
        char challenge[65];
        assert(t.client.createChallenge(challenge));
        if (!revoke) t.access.now += 120000;
        if (revoke == 1) t.client.requestCancel();
        if (revoke == 2) assert(t.client.end());
        if (revoke == 3) t.access.online = false;
        t.client.poll();
        assert(!t.client.challengeRemainingMs() && !t.client.open() && !t.channel.connects);
    }
    for (int missing = 0; missing < 2; ++missing) {
        Test t;
        t.access.microphone = missing == 1;
        t.access.consent = !t.access.microphone;
        assert(t.pair() && !t.client.begin(1) && !t.channel.begins && !t.channel.chunks);
    }
    for (int gate = 0; gate < 5; ++gate) {
        Test t;
        assert(t.pair() && t.client.sessionReady());
        if (gate == 0) t.access.online = false;
        if (gate == 1) t.access.epoch = 0;
        if (gate == 2) t.access.epoch += 120;
        if (gate == 3) t.access.now += 120000;
        if (gate == 4) t.access.authorized = false;
        assert(!t.client.sessionReady()); // A confirmation must fail even before the next worker poll.
    }
    {
        Test t;
        t.access.now = UINT32_MAX - 10;
        assert(t.pair() && !t.channel.begins && !t.channel.chunks);
        assert(t.client.begin(1) && t.client.state() == State::Recording);
        t.access.now += 200;
        assert(!t.client.begin(2) && !t.client.append(2, t.sample, 2));
        assert(t.client.append(1, t.sample, sizeof(t.sample)));
        assert(!t.channel.chunks && !t.client.uploadAttempted() && !t.client.release(2));
        assert(t.client.release(1) && t.client.state() == State::Reply && t.client.uploadAttempted());
        assert(!t.client.release(1) && t.channel.chunks == 2 && t.channel.commits == 1);
        const auto result = t.client.reply();
        assert(result.bytes == 4 && !std::memcmp(result.pcm, "1234", 4) && !strcmp(result.text, "hello"));
        t.client.consumed(); t.wiped();
        assert(!t.client.begin(1) && t.client.begin(2));
        t.channel.scenario = Scenario::Text;
        assert(t.client.append(2, t.sample, 2) && t.client.release(2));
        assert(t.client.reply().text && !t.client.reply().pcm && !t.client.reply().bytes);
        t.client.consumed(); t.wiped();
        assert(t.client.end() && t.channel.opens == 1 && t.channel.ends == 1);
        assert(!t.client.sessionReady() && !t.client.begin(3) && !t.client.open());
    }
    for (int action = 0; action < 7; ++action) {
        Test t;
        assert(t.pair());
        assert(t.client.begin(1) && t.client.append(1, t.sample, 2));
        if (!action) t.client.requestCancel();
        if (action == 1) t.access.consent = false;
        if (action == 2) t.access.microphone = false;
        if (action == 3) t.access.online = false;
        if (action == 4) t.access.now += 5000;
        if (action == 5) t.access.epoch += 120;
        if (action == 6) assert(!t.client.append(1, t.sample, 1));
        t.client.poll();
        assert(!t.client.release(1) && !t.channel.chunks && !t.client.uploadAttempted());
        assert(!t.client.begin(1));
        if (!action) assert(t.client.remoteStop() == Client::RemoteStop::Confirmed && t.channel.ends == 1);
        if (action == 3) assert(t.client.remoteStop() == Client::RemoteStop::Unknown);
        t.wiped();
    }
    for (const char* invalid : {"motor", "Motor-stop", "motor-forward-8", "motor-stop ",
                                "motor-reverse,motor-forward", "weather-today", "weather\n"})
        assert(Action::parse(invalid).kind == Action::None);
    struct PanelCase { const char* code; Action::Kind kind; const char* label; };
    const PanelCase panelCases[] = {
        {"motor-forward", Action::MotorForward, "步进电机正转？"},
        {"motor-reverse", Action::MotorReverse, "步进电机反转？"},
        {"motor-stop", Action::MotorStop, "停止步进电机？"},
        {"brightness", Action::Brightness, "查看当前亮度？"},
        {"temperature", Action::Temperature, "查看当前气温？"},
        {"motor-status", Action::MotorStatus, "查看电机指令状态？"},
        {"weather", Action::Weather, "查看本机天气？"}
    };
    enum class Mode { Trial, TrialFastPath, BoundNoImmediate, Issued, Renewed };
    for (const auto& entry : panelCases) {
        const auto action = Action::parse(entry.code);
        assert(action.kind == entry.kind && action.motor() == (entry.kind >= Action::MotorForward && entry.kind <= Action::MotorStop));
        assert(action.immediate() == !action.motor());
        char label[64]{};
        action.describe(label, sizeof(label));
        assert(!strcmp(label, entry.label));
        for (auto mode : {Mode::Trial, Mode::TrialFastPath, Mode::BoundNoImmediate, Mode::Issued, Mode::Renewed}) {
            Test t;
            char credential[65]{};
            std::memset(credential, 'e', 64);
            if (mode == Mode::Issued) {
                t.channel.bindingHeaders = issued;
                char challenge[65];
                assert(t.client.createChallenge(challenge) && t.client.open(&credential));
            } else if (mode == Mode::Trial || mode == Mode::TrialFastPath) {
                assert(t.pair());
                if (mode == Mode::TrialFastPath) {
                    // A no-op renew and a forged response header cannot upgrade a trial.
                    assert(!t.client.needsRenewal() && t.client.renew(credential) && t.channel.opens == 1);
                    t.channel.localHeaders = "X-Voice-Panel: 1\r\n";
                }
            } else assert(t.client.renew(credential));
            t.client.setImmediate(t.channel.expectImmediate = mode != Mode::BoundNoImmediate);
            t.channel.expectPanel = panelBuild && (mode == Mode::Issued || mode == Mode::Renewed);
            t.channel.localHeaders += std::string("X-Voice-Local: ") + entry.code + "\r\n";
            assert(t.client.begin(1) && t.client.append(1, t.sample, 2));
            assert(t.client.release(1) == t.channel.expectPanel && t.channel.commits == 1);
            if (t.channel.expectPanel) {
                assert(t.client.reply().action.kind == entry.kind);
                t.client.consumed();
                t.channel.localHeaders.clear();
                t.channel.answer = entry.code;
                t.channel.scenario = Scenario::Text;
                assert(t.client.begin(2) && t.client.append(2, t.sample, 2) && t.client.release(2));
                assert(t.client.reply().action.kind == Action::None);
                t.client.consumed();
            } else {
                assert(t.client.fault() == Fault::Protocol);
                assert(t.client.reply().action.kind == Action::None && !t.client.reply().text);
            }
            t.wiped();
        }
    }
    for (const char* code : {"overview", "memory", "mqtt", "wifi", "uptime", "volume", "vol-1", "vol-100",
                             "read-e6b8a9e5baa6", "light-10", "on-e781af", "off-e781af", "rule-lo-off-99-e781af"}) {
        Test t;
        t.client.setImmediate(t.channel.expectImmediate = true);
        t.channel.localHeaders = std::string("X-Voice-Local: ") + code + "\r\n";
        t.channel.answer = "vol-95";
        assert(t.pair() && t.client.begin(1) && t.client.append(1, t.sample, 2) && t.client.release(1));
        const auto proposal = t.client.reply().action;
        const auto expected = Action::parse(code);
        assert(expected.kind != Action::None && proposal.kind == expected.kind && proposal.value == expected.value);
        assert(proposal.immediate() == (expected.kind != Action::Light && expected.kind != Action::On &&
            expected.kind != Action::Off && expected.kind != Action::Draft));
        assert(proposal.enable == expected.enable && proposal.above == expected.above && !strcmp(proposal.name, expected.name));
        t.client.consumed();
        t.wiped();
        // Old peer sends text only. No action leaks in from the previous
        // turn or from text which happens to resemble a control frame.
        t.channel.localHeaders.clear();
        t.client.setImmediate(t.channel.expectImmediate = false);
        t.channel.scenario = Scenario::Text;
        assert(t.client.begin(2) && t.client.append(2, t.sample, 2) && t.client.release(2));
        assert(!strcmp(t.client.reply().text, "vol-95") && t.client.reply().action.kind == Action::None);
        t.client.consumed();
        t.wiped();
    }
    for (const char* headers : {"X-Voice-Local: vol-90\r\nx-voice-local: volume\r\n",
                                "X-Voice-Local: vol-90\r\nX-Voice-Local : memory\r\n",
                                "X-Voice-Local: vol-101\r\n", "X-Voice-Local: on-\r\n",
                                "X-Voice-Local: on-e781af,off-e781af\r\n", "X-Voice-Local: reboot\r\n"}) {
        Test t;
        t.channel.localHeaders = headers;
        assert(t.pair() && t.client.begin(1) && t.client.append(1, t.sample, 2));
        assert(!t.client.release(1) && t.client.fault() == Fault::Protocol);
        assert(t.client.reply().action.kind == Action::None && !t.client.reply().text);
        t.wiped();
    }
    for (auto stage : {Scenario::CancelBegin, Scenario::CancelChunk, Scenario::CancelCommit}) {
        Test t;
        t.channel.scenario = stage;
        assert(t.pair());
        if (stage == Scenario::CancelBegin) assert(!t.client.begin(1));
        else {
            assert(t.client.begin(1) && t.client.append(1, t.sample, sizeof(t.sample)));
            assert(!t.client.release(1));
        }
        assert(t.channel.chunks == (stage == Scenario::CancelBegin ? 0U : stage == Scenario::CancelChunk ? 1U : 2U));
        assert(t.channel.commits == (stage == Scenario::CancelCommit ? 1U : 0U));
        assert(t.client.remoteStop() == Client::RemoteStop::Confirmed && t.channel.cancels == 1 && t.channel.ends == 1);
        assert(t.client.fault() == Fault::Cancelled && !t.client.begin(1) && !t.client.reply().text);
        t.wiped();
    }
    for (auto scenario : {Scenario::Quota, Scenario::NoSession, Scenario::MissingToken,
                          Scenario::DuplicateToken, Scenario::InvalidToken}) {
        Test t;
        t.channel.scenario = scenario;
        assert(t.pair() == (scenario == Scenario::Quota));
        assert(!t.client.begin(1) && !t.channel.chunks);
        assert(t.client.fault() == (scenario == Scenario::Quota ? Fault::Quota : Fault::Protocol));
    }
    for (auto scenario : {Scenario::WrongTurn, Scenario::Truncated, Scenario::Redirect,
                          Scenario::WrongFormat, Scenario::Duplicate, Scenario::InvalidText,
                          Scenario::CancelCommit, Scenario::Timeout, Scenario::OddOutput}) {
        Test t;
        t.channel.scenario = scenario;
        assert(t.pair());
        assert(t.client.begin(1) && t.client.append(1, t.sample, 2));
        assert(!t.client.release(1) && !t.client.release(1) && t.client.state() == State::Failed);
        assert(!t.client.reply().text && t.channel.commits == 1 && t.channel.chunks == 1);
        assert(t.client.uploadAttempted());
        if (scenario == Scenario::CancelCommit) assert(t.client.fault() == Fault::Cancelled);
        if (scenario == Scenario::Timeout) assert(t.client.fault() == Fault::Timeout);
        t.wiped();
    }
}
