"""Exercise production rule admission and dispatch without starting an audio device."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

SOURCE = r'''
#include <cstdio>
#include "core/AudioRuleAction.h"
#include "core/PeriphExecConfigValidation.h"

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (false)
using namespace FastBee;
struct Sound {
    bool active = true, silent = false, busy = false;
    uint8_t level = 70;
    int tones = 0, alerts = 0, stops = 0;
    const char* phrase = nullptr;
    bool enabled() const { return active; }
    bool muted() const { return silent; }
    uint8_t volume() const { return level; }
    bool setVolume(uint8_t percent) { level = percent; return true; }
    void setMuted(bool mute) { silent = mute; }
    bool requestTone() { if (busy) return false; ++tones; return true; }
    bool requestAlert() { ++alerts; return true; }
    bool requestPhrase(const char* key) { if (busy) return false; phrase = key; return true; }
    void cancel() { ++stops; }
};

int main() {
    PeriphExecRule rule;
    rule.id = "audio"; rule.name = "test";
    rule.triggers.emplace_back();
    rule.actions.emplace_back();
    auto& action = rule.actions.front();
    JsonDocument raw;
    raw["id"] = "audio"; raw["name"] = "test";
    raw["triggers"].to<JsonArray>().add<JsonObject>()["triggerType"] = 1;
    JsonObject item = raw["actions"].to<JsonArray>().add<JsonObject>();
    auto accepted = [&](uint8_t type, const char* value, bool valid) {
        item["actionType"] = action.actionType = type;
        item["actionValue"] = value; action.actionValue = value;
        item["targetPeriphId"] = action.targetPeriphId.c_str();
        item["useReceivedValue"] = action.useReceivedValue;
        raw["allowPanelControl"] = rule.allowPanelControl;
        return !raw.overflowed() && ((PeriphExecConfig::validateRule(rule) == nullptr) == valid) &&
            ((PeriphExecConfig::validateRule(raw.as<JsonObjectConst>()) == nullptr) == valid);
    };
    CHECK(accepted(40, "{}", true));
    CHECK(accepted(45, "", false));
    CHECK(accepted(41, "tone", FASTBEE_ENABLE_AUDIO));
    CHECK(accepted(41, "notice", FASTBEE_ENABLE_AUDIO));
    CHECK(accepted(42, "", FASTBEE_ENABLE_AUDIO));
    CHECK(accepted(43, "0", FASTBEE_ENABLE_AUDIO));
    CHECK(accepted(44, "on", FASTBEE_ENABLE_AUDIO));
#if FASTBEE_ENABLE_AUDIO
    CHECK(accepted(41, "alert", true));
    CHECK(accepted(41, "file", false));
    CHECK(accepted(41, "tts", false));
    CHECK(accepted(41, "warning extra", false));
    CHECK(accepted(42, "stop", false));
    CHECK(accepted(44, "toggle", false));
    for (const char* bad : {"-1", "101", "1.5", "99%", "", "$value", "99999999999999999999"})
        CHECK(accepted(43, bad, false));
    CHECK(accepted(43, "100", true));
    Sound audio;
    const auto run = [&](const char* status, bool expected) {
        const auto result = submitAudioRuleAction(action, audio);
        return result.accepted == expected && !std::strcmp(result.remark, status);
    };
    CHECK(run("AUDIO_VOLUME_SET", true) && audio.level == 100);
    CHECK(accepted(44, "on", true) && run("AUDIO_MUTE_SET", true) && audio.silent);
    CHECK(accepted(41, "alert", true) && run("AUDIO_MUTED", false) && !audio.alerts);
    CHECK(accepted(41, "notice", true) && run("AUDIO_MUTED", false) && !audio.phrase);
    CHECK(accepted(44, "off", true) && run("AUDIO_MUTE_SET", true) && !audio.silent);
    for (const char* key : {"notice", "warning", "restored", "done"}) {
        CHECK(accepted(41, key, true) && run("AUDIO_PHRASE_QUEUED", true));
        CHECK(audio.phrase && !std::strcmp(audio.phrase, key) && !audio.tones && !audio.alerts);
        audio.phrase = nullptr;
    }
    CHECK(accepted(41, "tone", true) && run("AUDIO_TONE_QUEUED", true) && audio.tones == 1);
    audio.busy = true;
    CHECK(run("AUDIO_BUSY", false) && audio.tones == 1);
    CHECK(accepted(41, "warning", true) && run("AUDIO_BUSY", false) && !audio.phrase);
    CHECK(accepted(41, "alert", true) && run("AUDIO_ALERT_QUEUED", true) && audio.alerts == 1);
    CHECK(accepted(43, "0", true) && run("AUDIO_VOLUME_SET", true) && !audio.level);
    CHECK(accepted(41, "tone", true) && run("AUDIO_MUTED", false));
    audio.active = false;
    CHECK(run("AUDIO_UNAVAILABLE", false));
    CHECK(accepted(42, "", true) && run("AUDIO_STOP_REQUESTED", true) && audio.stops == 1);
    action.useReceivedValue = true;
    CHECK(accepted(41, "done", false) && run("AUDIO_TONE_INVALID", false));
    CHECK(accepted(42, "", false) && run("AUDIO_STOP_INVALID", false));
    action.useReceivedValue = false;
    action.targetPeriphId = "gpio";
    CHECK(accepted(41, "restored", false) && run("AUDIO_TARGET_NOT_ALLOWED", false));
    CHECK(accepted(42, "", false) && !submitAudioRuleAction(action, audio).accepted);
    CHECK(audio.stops == 1 && audio.alerts == 1 && audio.tones == 1);
    action.targetPeriphId = "";
    rule.allowPanelControl = true;
    CHECK(accepted(41, "tone", false));
#endif
    return 0;
}
'''


class AudioRuleActionTests(unittest.TestCase):
    def test_import_save_and_nonblocking_dispatch(self):
        compiler = shutil.which('g++') or shutil.which('clang++')
        self.assertIsNotNone(compiler, 'C++17 compiler required')
        headers = os.environ.get('FASTBEE_TEST_ARDUINOJSON_INCLUDE')
        if not headers:
            headers = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h')).parent
        work = ROOT / 'tmp'
        work.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='fastbee-audio-rules-', dir=work) as directory:
            source = Path(directory) / 'rules.cpp'
            binary = Path(directory) / ('rules.exe' if os.name == 'nt' else 'rules')
            source.write_text(SOURCE, encoding='utf-8')
            for enabled in (0, 1):
                with self.subTest(audio=enabled):
                    build = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-DUNIT_TEST',
                             f'-DFASTBEE_ENABLE_AUDIO={enabled}', f'-I{headers}',
                             f'-I{ROOT / "test/mocks"}', f'-I{ROOT / "include"}', str(source), '-o', str(binary)]
                    for args in (build, [str(binary)]):
                        result = subprocess.run(args, capture_output=True, text=True, timeout=90,
                                                encoding='utf-8', errors='replace')
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
