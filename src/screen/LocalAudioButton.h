#pragma once
#include <cstdint>
#include <cstring>

namespace FastBee::Screen {
// Screen-task only. The first deliberate tap grants a short local-only permit.
// A separate contact starts capture. No synthetic tap or HTTP action can arm it.
class LocalAudioButton {
    int card_ = -1;
    uint32_t id_ = 0, last_ = 0, began_ = 0;
    bool granting_ = false;
#if FASTBEE_ENABLE_VOICE_CHAT
    bool voice_ = false;
    uint8_t choice_ = 0;
#endif
public:
    bool down() const { return card_ >= 0; }

    template<class Service>
    void reset(Service& audio) {
#if FASTBEE_ENABLE_VOICE_CHAT
        if (voice_) {
            if (id_ && choice_) audio.finishVoiceChoice(id_, false);
            else if (id_) audio.cancelVoiceCapture(id_);
        }
        else
#endif
        audio.revokeLocalMic();
        *this = {};
    }

#if FASTBEE_ENABLE_VOICE_CHAT
    template<class Service>
    void pressChoice(Service& audio, int card, uint32_t now, int choice) {
        pressChoice(audio, card, now, choice, audio.pendingVoiceChoice());
    }

    template<class Service>
    void pressChoice(Service& audio, int card, uint32_t now, int choice, uint32_t displayed) {
        if (down()) { reset(audio); return; }
        if (card < 0 || (choice != 1 && choice != 2) || !displayed ||
            displayed != audio.pendingVoiceChoice()) return;
        voice_ = true;
        choice_ = static_cast<uint8_t>(choice);
        card_ = card;
        began_ = last_ = now;
        id_ = displayed;
    }

    template<class Service>
    bool pressVoice(Service& audio, int card, uint32_t now) {
        if (down() || card < 0) return false;
        *this = {};
        voice_ = true;
        id_ = audio.beginVoiceCapture();
        // An admission failure is not a held microphone. The caller consumes
        // this contact until release, even if the service becomes ready sooner.
        if (!id_) return false;
        card_ = card;
        began_ = last_ = now;
        return true;
    }
#endif

    template<class Service>
    void press(Service& audio, int card, uint32_t now) {
        *this = {};
        card_ = card;
        began_ = last_ = now;
        if (!audio.acceptsTones() || !std::strcmp(audio.toneState(), "replaying") || audio.capturing()) {
            audio.revokeLocalMic();
            return;
        }
        granting_ = !audio.micPermitRemainingMs();
        if (!granting_) id_ = audio.beginLocalCapture();
    }

    template<class Service>
    bool update(Service& audio, int card, bool pressed, uint32_t now, int choice = 0) {
        if (!down()) {
            *this = {};
            return false;
        }
        if (card != card_ || now - last_ >= 600 ||
            (granting_ && now - began_ > 1000)) {
            reset(audio);
            return false;
        }
        last_ = now;
#if FASTBEE_ENABLE_VOICE_CHAT
        if (choice_) {
            // Never carry a finger across the gutter, another prompt or a stale touch.
            if (choice != choice_ || !id_ || audio.pendingVoiceChoice() != id_ ||
                now - began_ > 1000 || (!pressed && now - began_ < 35)) {
                reset(audio);
                return false;
            }
            if (!pressed) {
                audio.finishVoiceChoice(id_, choice_ == 2);
                *this = {};
            }
            return true;
        }
        if (choice) { reset(audio); return false; }
#else
        (void)choice;
#endif
        if (pressed) {
            if (!id_ || audio.holdLocalCapture(id_)) return true;
            reset(audio);
            return false;
        }
        if (granting_) audio.grantLocalMic();
        else if (id_ && !audio.finishLocalCapture(id_)) reset(audio);
        *this = {};
        return true;
    }

    template<class Service>
    static const char* label(Service& audio) {
        if (!audio.enabled()) return "请先启用音频";
        if (audio.muted() || !audio.volume()) return "当前静音";
        if (audio.captureRemainingMs()) return "录音中，松开回放";
        if (!std::strcmp(audio.toneState(), "replaying")) return "回放中，点击停止";
        if (audio.error() && !audio.micPermitRemainingMs()) return "音频异常，点击授权";
        return audio.micPermitRemainingMs() ? "按住录音，移出取消" : "点击允许本地录放";
    }
};
} // namespace FastBee::Screen
