#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AUDIO
#include "core/ActionValueContract.h"

namespace FastBee {

// A rule receives admission only. Playback, expiry, cancellation and cleanup
// remain owned by AudioService. Never wait for I2C, DMA or a speaker here.
struct AudioRuleResult {
    bool accepted;
    const char* remark;
};

template <typename Service>
AudioRuleResult submitAudioRuleAction(const ExecAction& action, Service& audio) {
    if (const char* issue = validateAudioRuleAction(action)) return {false, issue};
    const auto type = static_cast<ExecActionType>(action.actionType);
    if (type == ExecActionType::ACTION_AUDIO_STOP) {
        audio.cancel();
        return {true, "AUDIO_STOP_REQUESTED"};
    }
    if (!audio.enabled()) return {false, "AUDIO_UNAVAILABLE"};
    if (type == ExecActionType::ACTION_AUDIO_VOLUME) {
        long percent = 0;
        if (!parseStrictActionLong(action.actionValue.c_str(), action.actionValue.length(), percent) ||
            !audio.setVolume(static_cast<uint8_t>(percent))) return {false, "AUDIO_VOLUME_REJECTED"};
        return {true, "AUDIO_VOLUME_SET"};
    }
    if (type == ExecActionType::ACTION_AUDIO_MUTE) {
        audio.setMuted(action.actionValue == "on");
        return {true, "AUDIO_MUTE_SET"};
    }
    if (audio.muted() || !audio.volume()) return {false, "AUDIO_MUTED"};
    const bool alert = action.actionValue == "alert";
    if (!alert && action.actionValue != "tone") {
        if (!audio.requestPhrase(action.actionValue.c_str())) return {false, "AUDIO_BUSY"};
        return {true, "AUDIO_PHRASE_QUEUED"};
    }
    if (!(alert ? audio.requestAlert() : audio.requestTone())) return {false, "AUDIO_BUSY"};
    return {true, alert ? "AUDIO_ALERT_QUEUED" : "AUDIO_TONE_QUEUED"};
}
} // namespace FastBee
#endif
