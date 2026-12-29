"""Offline audio ownership, failure recovery and voice dependency checks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class OsptekAudioTests(unittest.TestCase):
    def execute(self, command):
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_real_audio_worker_with_fake_io(self):
        self.run_audio_worker(["-DFASTBEE_BOARD_OSPTEK_4PRO=1"])

    def test_jc_audio_worker_with_direct_amplifier(self):
        self.run_audio_worker(["-DCONFIG_IDF_TARGET_ESP32P4=1", "-DFASTBEE_BOARD_JC1060P470C=1"])

    def run_audio_worker(self, board):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-audio-", dir=ROOT / "tmp") as folder:
            target = Path(folder)
            for path in ("driver/i2s_std.h", "core/I2CBusManager.h", "core/MemoryBudget.h",
                         "Arduino.h", "esp_heap_caps.h", "peripherals/OsptekPca9557.h",
                         "driver/gpio.h", "esp32-hal-periman.h"):
                stub = target / path
                stub.parent.mkdir(exist_ok=True)
                stub.touch()
            # FeatureFlags only names JsonDocument in two aliases. This test has no serializer.
            (target / "ArduinoJson.h").write_text("class JsonDocument;\n", encoding="utf-8")
            binary = target / ("audio.exe" if os.name == "nt" else "audio")
            self.execute([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DUNIT_TEST",
                          "-DFASTBEE_ENABLE_AUDIO=1", *board,
                          "-I" + str(target), "-Iinclude", "-I.",
                          "test/unit/cpp/osptek_audio_harness.cpp", "-o", str(binary)])
            # Fresh service and fake-driver counters for each scenario.
            for args in ([], ["lifecycle"], ["recovery"]):
                with self.subTest(scenario=args[0] if args else "worker"):
                    self.execute([str(binary), *args])

    def test_audio_voice_switches(self):
        self.execute(["node", "-e", r"""
const assert = require("node:assert/strict");
let moduleState, hide;
global.AppState = {
    registerModule: (_, f) => { moduleState = f; },
    onPageHide: (_, cb) => { hide = cb; }, isDeveloperModeEnabled: () => true
};
global.document = { getElementById: () => null };
global.escapeHtml = s => s;
require("./web-src/modules/runtime/feature-config.js");
const app = moduleState;
app.renderFeatureList = () => {};
const audio = { key: "audio", name: "音频提示音", compiled: true, savedUserEnabled: false, userEnabled: false };
const voice = { key: "voiceChat", name: "AI 语音助手", dependsOn: "audio", compiled: false, savedUserEnabled: false, userEnabled: false };
app._featureState = [audio, voice];
const row = app.buildFeatureRow(voice);
assert.ok(row.includes("disabled") && !row.includes("fb-hidden"));
assert.ok(!app.buildFeatureRow(audio).includes("disabled"));
assert.ok(app.buildFeatureRow({ ...audio, instanceState: "cleanup_pending" }).includes("自动重试中"));
for (const [toneState, label] of Object.entries({
    queued: "等待播放", playing: "正在发送提示音", transmitted: "上次音频数据已发送",
    expired: "已丢弃", cancelled: "已取消", failed: "最近播放失败"
})) {
    const rendered = app.buildFeatureRow({ ...audio, userEnabled: true, savedUserEnabled: true,
        toneState, busyDrops: 3, lastError: toneState === "failed" ? "AUDIO_TX" : null });
    assert.ok(rendered.includes(label) && rendered.includes("忙时忽略 3 次"));
    if (toneState === "failed") assert.ok(rendered.includes("AUDIO_TX"));
}
(async () => {
    await app.onFeatureToggle("voiceChat", true);
    assert.ok(!voice.userEnabled && !audio.userEnabled);
    voice.compiled = true;
    global.FBConfirm = async () => false;
    await app.onFeatureToggle("voiceChat", true);
    assert.ok(!voice.userEnabled && !audio.userEnabled);
    global.FBConfirm = async () => { hide(); return true; };
    await app.onFeatureToggle("voiceChat", true);
    assert.ok(!voice.userEnabled && !audio.userEnabled);
    global.FBConfirm = async () => true;
    await app.onFeatureToggle("voiceChat", true);
    assert.ok(voice.userEnabled && audio.userEnabled && app._featureDirty);
    global.FBConfirm = async () => false;
    await app.onFeatureToggle("audio", false);
    assert.ok(voice.userEnabled && audio.userEnabled);
    global.FBConfirm = async () => true;
    await app.onFeatureToggle("audio", false);
    assert.ok(!voice.userEnabled && !audio.userEnabled && !app._featureDirty);
    await app.onFeatureToggle("audio", true);
    assert.ok(!voice.userEnabled && audio.userEnabled);
})().catch(e => { console.error(e); process.exitCode = 1; });
"""])


if __name__ == "__main__":
    unittest.main()
