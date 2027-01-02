"""Focused contracts for screen backend ownership and runtime teardown."""

from __future__ import annotations

import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
DEVICE_HEADER = ROOT / "include/screen/ScreenDevice.h"
DEVICE_SOURCE = ROOT / "src/screen/ScreenDevice.cpp"
RUNTIME_HEADER = ROOT / "include/screen/ScreenRuntime.h"
RUNTIME_SOURCE = ROOT / "src/screen/ScreenRuntime.cpp"
PANEL_SOURCE = ROOT / "src/core/ScreenPanelManager.cpp"
PERIPHERAL_SOURCE = ROOT / "src/core/PeripheralManager.cpp"
PERIPHERAL_HEADER = ROOT / "include/core/PeripheralConfig.h"
PERIPHERAL_PERSISTENCE = ROOT / "src/core/PeripheralManagerPersistence.cpp"
PERIPHERAL_ROUTE = ROOT / "src/network/handlers/PeripheralRouteHandler.cpp"
PERIPHERAL_ROUTE_MAPPER = ROOT / "src/core/PeripheralRouteMapper.cpp"
PERIPHERAL_PARAM_APPLY = ROOT / "src/core/PeripheralParamApply.cpp"
FRAMEWORK_SOURCE = ROOT / "src/core/FastBeeFramework.cpp"
FEATURE_SOURCE = ROOT / "src/core/RuntimeFeatureManager.cpp"
SPI_SOURCE = ROOT / "src/screen/SpiTftDisplayBackend.cpp"
TOUCH_SOURCE = ROOT / "src/screen/Gt911TouchBackend.cpp"
HARNESS = ROOT / "test/unit/cpp/screen_device_harness.cpp"
GEOMETRY_HARNESS = ROOT / "test/unit/cpp/screen_geometry_harness.cpp"
MOCKS = ROOT / "test/unit/cpp/screen_device_mocks"


def braced_block(source: str, marker: str) -> str:
    marker_at = source.find(marker)
    if marker_at < 0:
        raise AssertionError(f"missing source marker {marker!r}")
    opening = source.find("{", marker_at + len(marker))
    if opening < 0:
        raise AssertionError(f"missing block after {marker!r}")
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"unterminated block after {marker!r}")


class ScreenRuntimeLifecycleTests(unittest.TestCase):
    def test_feedback_recovery_and_global_picture_brightness(self):
        from test.unit.test_panel_runtime_regressions import PanelRuntimeRegressionTests
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        # Keep the production availability logic, omitting unrelated mic and voice cards.
        start = runtime.index('const bool feedback = !strcmp(card.systemActionId, "touch-beep")')
        audio = runtime.index('if (!strcmp(card.systemActionId, "local-audio"))', start)
        sleep = runtime.index("const bool sleepControl =", audio)
        slider = runtime.index("if (card.visualType == ScreenVisualType::SLIDER)", sleep)
        availability = runtime[start:audio] + "\n#endif\n" + runtime[sleep:runtime.rindex("}", sleep, slider)]
        marker = "if (card.visualType == ScreenVisualType::SLIDER)"
        brightness = marker + "{" + braced_block(runtime[slider:], marker) + "}"
        update = runtime.index("if (renderer.setPictureBrightness(")
        final = runtime[update:runtime.index("#endif", update)]
        voice = braced_block(runtime, "else if (action.kind == VoiceLocalAction::Light)")
        cpp = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#define FASTBEE_BOARD_OSPTEK_4PRO 1
#define FASTBEE_ENABLE_AUDIO 1
#include "screen/ScreenInteraction.h"
using namespace FastBee::Screen;
void strlcpy(char* dest,const char* source,size_t n){std::snprintf(dest,n,"%s",source);}
struct Audio {
    bool on=true,mute=false,cleaning=false; int level=50;
    bool enabled()const{return on;}
    bool muted()const{return mute;}
    int volume()const{return level;}
    bool acceptsTones()const{return on && !mute && level;}
    const char* toneState()const{return cleaning?"cleanup_pending":"idle";}
} localAudio;
struct Caps {bool buzzer=false,sleep=true,brightness=true,brightnessContinuous=false; unsigned minVisibleBrightnessPercent=10;} caps;
struct Device {
    bool connected=true; unsigned last=0;
    Device* touch(){return this;} bool ready(){return connected;}
    Device* display(){return this;} Caps capabilities(){return caps;}
    bool setBrightness(unsigned n){last=n;return true;}
} device;
struct Snapshot {unsigned revision=1,brightnessPercent=70;} state,*snapshot=&state;
struct Renderer {
    unsigned level=100;
    bool setPictureBrightness(unsigned n){bool changed=level!=n;level=n;return changed;}
} renderer;
enum class ScreenVisualType { SWITCH, SLIDER };
struct Card {
    const char* systemActionId="touch-beep"; bool interactive=true;
    char error[96]{}; ScreenVisualType visualType=ScreenVisualType::SWITCH; unsigned numericValue=0;
} card;
bool brightnessOverridden=false,forceRender=false,accepted=false;
unsigned appliedBrightness=255,brightnessOverrideRevision=0;
void refresh(){
    card.error[0]=0; // The active snapshot clears errors but reuses interactive.
    @AVAILABILITY@
    @SLIDER@
}
void render(){
    forceRender=false;
    @UPDATE@
}
void byVoice(){
    struct {unsigned value=7;} action;
    char response[96]{};
    @VOICE@
}
int main(){
    for (unsigned type=0;type<3;++type) {
        localAudio.on=type!=0;localAudio.mute=type==1;localAudio.level=type==2?0:50;
        refresh();assert(!card.interactive && card.error[0]);
        localAudio=Audio{};refresh();assert(card.interactive && !card.error[0]);
    }
    caps.buzzer=true;localAudio.on=false;refresh();assert(card.interactive && !card.error[0]);
    card.systemActionId="sleep-time";
    device.connected=false;refresh();assert(!card.interactive && card.error[0]);
    device.connected=true;refresh();assert(card.interactive && !card.error[0]);
    render();assert(forceRender && renderer.level==70);
    render();assert(!forceRender);
    byVoice();assert(accepted && forceRender && device.last==7 && brightnessOverrideRevision==state.revision);
    render();assert(forceRender && renderer.level==7);
    card.systemActionId="brightness";card.visualType=ScreenVisualType::SLIDER;
    refresh();assert(card.interactive && card.numericValue==7);
    card.systemActionId="volume";localAudio=Audio{};
    refresh();assert(card.interactive && card.numericValue==50 && device.last==7);
    localAudio.level=0;localAudio.mute=true;
    refresh();assert(card.interactive && card.numericValue==0 && localAudio.mute && !card.error[0]);
    localAudio.on=false;refresh();assert(!card.interactive && card.error[0]);
    localAudio.on=true;localAudio.cleaning=true;refresh();assert(!card.interactive && card.error[0]);
    localAudio.cleaning=false;localAudio.level=82;refresh();
    assert(card.interactive && card.numericValue==82 && !card.error[0] && appliedBrightness==7);
    card.systemActionId="brightness";
    brightnessOverridden=false;state.brightnessPercent=0;refresh();render();
    assert(forceRender && renderer.level==0 && card.numericValue==0);
}
'''
        PanelRuntimeRegressionTests.compile_run(
            self, cpp.replace("@AVAILABILITY@", availability).replace("@SLIDER@", brightness)
            .replace("@UPDATE@", final).replace("@VOICE@", voice), [ROOT / "include"])

    def test_wake_routes_only_to_a_visible_full_voice_card_after_render(self):
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        compiler = shutil.which("g++") or shutil.which("clang++")
        if compiler is None:
            self.skipTest("A C++17 compiler is required")
        cpp = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
enum class ScreenCardKind { SYSTEM, CONTROL };
enum class ScreenVisualType { ACTION, SWITCH };
struct Card {
    ScreenCardKind kind = ScreenCardKind::SYSTEM;
    ScreenVisualType visualType = ScreenVisualType::ACTION;
    const char* systemActionId = "voice-chat";
};
struct Page { size_t firstCard, cardCount; bool large = true; };
struct ScreenPanelSnapshot {
    uint8_t activePageIndex = 0, pageCount = 4, cardCount = 5;
    Page pages[4]{{0,1},{1,1},{2,1},{3,2}};
    Card cards[5]{};
};
struct StripeRenderer {
    bool canWakeOnCard(const Card&, const Page& page) const { return page.large; }
};
int voiceWakePage(const ScreenPanelSnapshot& panel, const StripeRenderer& renderer) {
''' + braced_block(runtime, "int voiceWakePage(") + r'''
}
int main() {
    ScreenPanelSnapshot panel;
    StripeRenderer renderer;
    panel.cards[0].systemActionId = "clock";
    panel.cards[2].kind = ScreenCardKind::CONTROL;
    panel.cards[3].systemActionId = "local-audio";
    panel.cards[4].visualType = ScreenVisualType::SWITCH;
    for (unsigned i = 0; i < panel.pageCount; ++i) {
        panel.activePageIndex = i;
        assert(voiceWakePage(panel, renderer) == 1);
    }
    panel.cards[4].visualType = ScreenVisualType::ACTION;
    assert(voiceWakePage(panel, renderer) == 3);
    panel.cards[3].systemActionId = "jc-snapshot";
    assert(voiceWakePage(panel, renderer) == (FASTBEE_JC_V3_APP ? -1 : 3));
    panel.activePageIndex = 2;
    assert(voiceWakePage(panel, renderer) == 1);
    panel.pages[1].large = false;
    assert(voiceWakePage(panel, renderer) == 3);
    panel.cardCount = 4;
    assert(voiceWakePage(panel, renderer) == -1);
    panel.pageCount = 0;
    assert(voiceWakePage(panel, renderer) == -1);
}
'''
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-screen-wake-", dir=ROOT / "tmp") as tmp:
            path = pathlib.Path(tmp) / "wake.cpp"
            binary = path.with_suffix(".exe")
            path.write_text(cpp, encoding="utf-8")
            for v3 in (0, 1):
                subprocess.run([compiler, "-std=c++17", "-Wall", "-Werror", f"-DFASTBEE_JC_V3_APP={v3}",
                                str(path), "-o", str(binary)], check=True, timeout=45)
                subprocess.run([str(binary)], check=True, timeout=10)
        route = braced_block(runtime, "if (localAudio.serviceWakePage(wakeEligible))")
        self.assertLess(route.index("controlSession.reset()"), route.index("setActivePage("))
        self.assertIn("localAudio.cancelHandsFree()", route)
        self.assertIn("wakePage != snapshot->activePageIndex) continue", route)
        self.assertNotIn("beginHandsFreeCapture", route)
        gate = runtime[runtime.index("const bool wakeEligible"):runtime.index("if (localAudio.serviceWakePage")]
        for key in ("destination >= 0", "!gesture.down", "!renderer.navigationOpen()", "!confirmationCardId[0]",
                    "wakeRevision != snapshot->revision", "destination != wakePage", "now - wakeRoutedAt",
                    "requestedRefresh", "localAudio.cancelHandsFree()"):
            self.assertIn(key, gate)
        start = runtime.index("if (!renderer.render(*snapshot, confirmationCardId")
        admit = runtime.index("localAudio.beginHandsFreeCapture()")
        self.assertEqual(runtime.count("localAudio.beginHandsFreeCapture()"), 1)
        self.assertLess(start, admit)
        self.assertIn("wakeRevision && !sleeping", runtime[start:admit])
        self.assertIn("!voiceVisible || faultFlags || renderRetryPending", runtime[start:admit])
        self.assertIn("wakeRevision && point.pressed) gesture.suppressUntilRelease", runtime)

    def test_outgoing_voice_turn_is_invalidated_before_reading_the_next_card(self):
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        start = runtime.index("bool voiceVisible = false;")
        check = runtime.index("if (voiceTurnRevision && (", start)
        revoke = runtime.index("invalidateTurn();", check)
        # A second voice card may be present. Waiting for !voiceVisible would
        # let the next renderer snapshot pick up the previous page's response.
        self.assertLess(revoke, runtime.index("renderer.updateVoice(localAudio)", start))
        self.assertLess(revoke, runtime.index("for (size_t cardIndex = visible.first;", start))
        self.assertIn("voiceTurnRevision != snapshot->revision", runtime[check:revoke])
        self.assertIn("voiceTurnPage != snapshot->activePageIndex", runtime[check:revoke])

    def test_wake_consent_needs_a_continuous_hold_on_the_same_visible_page(self):
        source = RUNTIME_SOURCE.read_text(encoding="utf-8")
        consent = braced_block(source, "if (gesture.handsChoice ||")
        for check in ("handsHit != gesture.handsChoice", "gesture.tapTarget != audioHit",
                      "gesture.pageIndex != snapshot->activePageIndex", "gesture.tapCancelled",
                      "state.refreshRequested.load", "handsRevision && handsDisplayed",
                      "now - handsAt < 15000U", "handsHit == 2 && confirm && !wake.handsFree",
                      "handsHit == 4 && wake.handsFree", "localAudio.setWakeHandsFree(enable, heldMs)",
                      "now - gesture.lastHandsContact >= 500U", "heldMs >= 2000U"):
            self.assertIn(check, consent)
        self.assertNotIn("beginVoiceCapture", consent)
        self.assertIn("handsDisplayed = !faultFlags && handsRevision && !displayedTicket", source)
        self.assertIn("localAudio.wakePending()", source)
        self.assertNotIn("我在，请按住说话", source)

    def test_task_handle_survives_cleanup_and_state_lock_contention(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if compiler is None:
            self.skipTest("A C++17 compiler is required")
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        definitions = '\n'.join(signature + ' {' + braced_block(runtime, signature) + '}'
                                for signature in ("void finishTask()", "void screenTask(void*)"))
        source = r'''
#include <cassert>
#include <string>
using String=std::string;
enum class ScreenSystemAction { NONE, SLEEP };
struct RuntimeState {
 bool running=true,sleeping=true; int pendingSystemValue=1,systemActionCapabilities=1,allocated=1024;
 ScreenSystemAction pendingSystemAction=ScreenSystemAction::SLEEP;
 void* task=reinterpret_cast<void*>(1); String lastError;
} state;
RuntimeState& runtimeState(){return state;}
int lockFailures=0,attempts=0,waits=0,deletes=0; bool workerReturned=false;
#define FASTBEE_JC_V3_APP 1
namespace Camera::JcStill {
 int tries=0;
 bool close(){
  assert(workerReturned && !state.running && state.task && !attempts);
  if (tries) assert(state.lastError=="CAMERA_CLEANUP_PENDING");
  return ++tries==5;
 }
}
struct StateLock { bool acquired; StateLock():acquired(lockFailures==0){if(lockFailures)--lockFailures;}
 bool locked() const{return acquired;} };
#define pdMS_TO_TICKS(x) (x)
void vTaskDelay(int ms){
 assert(state.task && deletes==0);
 if(Camera::JcStill::tries<5) assert(ms==500);
 ++waits;
}
void vTaskDelete(void*){assert(state.task==nullptr && attempts==3);++deletes;}
void runScreenTask(){workerReturned=true;}
struct ScreenPanelManager {
 static ScreenPanelManager& instance(){static ScreenPanelManager m; return m;}
 int tries = 0;
 bool releaseActiveLayout(){assert(attempts == 3 && state.task);return ++tries == 2;}
};
struct ScreenDevice {
 static ScreenDevice& instance(){static ScreenDevice device;return device;}
 bool deactivate(String* error){
  assert(workerReturned && state.task && deletes==0 && !state.running);
  if(++attempts<3){*error="SPI_BUSY";return false;}
  lockFailures=2;return true;
 }
};
bool deactivateScreenDeviceResources(String* error){return ScreenDevice::instance().deactivate(error);}
DEFINITIONS
int main(){screenTask(nullptr);assert(attempts==3 && waits==9 && deletes==1 && Camera::JcStill::tries==5);
 assert(!state.running && !state.sleeping && state.allocated==0 && state.pendingSystemValue==0);}
'''.replace('DEFINITIONS', definitions)
        with tempfile.TemporaryDirectory(prefix="fastbee-screen-stop-") as tmp:
            cpp = pathlib.Path(tmp) / 'stop.cpp'
            binary = pathlib.Path(tmp) / ('stop.exe' if os.name == 'nt' else 'stop')
            cpp.write_text(source, encoding='utf-8')
            built = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                    str(cpp), '-o', str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_rgb_memory_admission_requires_full_contiguous_psram_frame(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if compiler is None:
            self.skipTest("A C++17 compiler is required")
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        renderer = (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf-8")
        definitions = []
        for constant in ("TASK_STACK_BYTES", "SCREEN_INTERNAL_RESERVE_PSRAM",
                         "SCREEN_INTERNAL_RESERVE_NO_PSRAM", "SCREEN_PSRAM_RESERVE"):
            definitions.append(re.search(r"constexpr [^\n]+ " + constant + r" = [^;]+;", runtime + renderer).group(0))
        for signature in ("size_t screenFramebufferBytes(const DisplayConfigParams* config)",
                          "bool screenMemoryAvailable(const DisplayConfigParams* config, String& error)"):
            definitions.append(signature + " {" + braced_block(runtime, signature) + "}")
        source = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
using String=std::string;
struct DisplayConfigParams { char backend[16]; uint16_t width=480,height=480; uint8_t bufferLines=16,rotation=0; };
struct ScreenPanelSnapshot { char representativePayload[8192]; };
struct ScreenPanelManager {
    static ScreenPanelManager& instance(){static ScreenPanelManager m;return m;}
    size_t snapshotPayloadBytes(){return 0;}
};
enum { MALLOC_CAP_INTERNAL=1, MALLOC_CAP_8BIT=2, MALLOC_CAP_SPIRAM=4 };
size_t internalFree=128*1024,internalLargest=64*1024,psramTotal=8*1024*1024;
size_t psramFree=1024*1024,psramLargest=1024*1024;
size_t heap_caps_get_free_size(int caps){return caps & MALLOC_CAP_SPIRAM ? psramFree : internalFree;}
size_t heap_caps_get_largest_free_block(int caps){return caps & MALLOC_CAP_SPIRAM ? psramLargest : internalLargest;}
size_t heap_caps_get_total_size(int){return psramTotal;}
DEFINITIONS
int main(){
    DisplayConfigParams config; std::strcpy(config.backend,"rgb"); String error;
    assert(screenFramebufferBytes(&config)==460800);
    assert(screenMemoryAvailable(&config,error));
    for (int d : {-1,0,1}) {
        internalFree=77824+d;
        psramLargest=460800+4096+d;
        assert(screenMemoryAvailable(&config,error)==(d>=0));
        psramLargest=psramFree;
        internalLargest=TASK_STACK_BYTES+d;
        assert(screenMemoryAvailable(&config,error)==(d>=0));
        internalLargest=64*1024;
    }
    psramTotal=0; internalFree=2*1024*1024; internalLargest=1024*1024;
    assert(!screenMemoryAvailable(&config,error) && error=="SCREEN_RGB_PSRAM_REQUIRED");
    psramTotal=8*1024*1024; psramLargest=460799;
    assert(!screenMemoryAvailable(&config,error));
    psramLargest=psramFree=460800+sizeof(ScreenPanelSnapshot)+480*16*2+SCREEN_PSRAM_RESERVE-1;
    assert(!screenMemoryAvailable(&config,error));
    ++psramLargest; ++psramFree; assert(screenMemoryAvailable(&config,error));
    internalFree=SCREEN_INTERNAL_RESERVE_PSRAM-1;
    assert(!screenMemoryAvailable(&config,error));
    internalFree=SCREEN_INTERNAL_RESERVE_PSRAM+TASK_STACK_BYTES-1;
    assert(!screenMemoryAvailable(&config,error));
    ++internalFree; assert(screenMemoryAvailable(&config,error));
    // Rotating the panel changes the stripe width, never the physical frame.
    config.width=800;
    assert(screenFramebufferBytes(&config)==768000);
    for (int rotation : {0,1,2,3}) for (int lines : {1,16}) {
        config.rotation=rotation; config.bufferLines=lines;
        const size_t stripe=(rotation & 1 ? 480U : 800U)*lines*2U;
        psramLargest=768000+4096;
        psramFree=768000+sizeof(ScreenPanelSnapshot)+stripe+SCREEN_PSRAM_RESERVE-1;
        assert(!screenMemoryAvailable(&config,error));
        ++psramFree; assert(screenMemoryAvailable(&config,error));
        --psramLargest; assert(!screenMemoryAvailable(&config,error));
    }
    config.width=480; config.rotation=0; config.bufferLines=16;
    internalFree=2*1024*1024; std::strcpy(config.backend,"spi_tft");psramTotal=0;
    assert(screenFramebufferBytes(&config)==0 && screenMemoryAvailable(&config,error));
    for (int d : {-1,0,1}) {
        internalLargest=480*16*2+d; // stripe is larger than the test snapshot and stack
        assert(screenMemoryAvailable(&config,error)==(d>=0));
    }
    internalLargest=1024*1024;
    config.width=240;config.height=320;config.bufferLines=8;
    for(int i=0;i<4;++i){
      config.rotation=i;
      internalFree=SCREEN_INTERNAL_RESERVE_NO_PSRAM+TASK_STACK_BYTES+sizeof(ScreenPanelSnapshot)+((i&1)?5120:3840)-1;
      assert(!screenMemoryAvailable(&config,error));
      ++internalFree;assert(screenMemoryAvailable(&config,error));
    }
    assert(!screenMemoryAvailable(nullptr,error));
}
'''.replace("DEFINITIONS", "\n".join(definitions))
        with tempfile.TemporaryDirectory(prefix="fastbee-screen-memory-") as tmp:
            cpp = pathlib.Path(tmp) / "memory.cpp"
            executable = pathlib.Path(tmp) / ("memory.exe" if os.name == "nt" else "memory")
            cpp.write_text(source, encoding="utf-8")
            result = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)],
                                    capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_page_rotation_geometry_and_hit_boundaries(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if compiler is None:
            self.skipTest("A C++17 compiler is required")
        with tempfile.TemporaryDirectory(prefix="fastbee-screen-geometry-") as tmp:
            executable = pathlib.Path(tmp) / (
                "screen-geometry.exe" if os.name == "nt" else "screen-geometry"
            )
            compiled = subprocess.run(
                [compiler, "-std=c++17", f"-I{ROOT / 'include'}",
                 str(GEOMETRY_HARNESS), "-o", str(executable)],
                cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=30,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            executed = subprocess.run(
                [str(executable)], cwd=ROOT, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=15,
            )
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_device_ownership_harness(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if compiler is None:
            self.skipTest("A C++17 compiler is required")

        with tempfile.TemporaryDirectory(prefix="fastbee-screen-device-") as tmp:
            executable = pathlib.Path(tmp) / (
                "screen-device.exe" if os.name == "nt" else "screen-device"
            )
            command = [
                compiler,
                "-std=c++17",
                "-DUNIT_TEST",
                "-DFASTBEE_ENABLE_SCREEN_PANEL=1",
                "-DFASTBEE_ENABLE_SCREEN_UI=1",
                "-include",
                "math.h",
                f"-I{MOCKS}",
                f"-I{ROOT / 'test/unit/cpp/mocks'}",
                f"-I{ROOT / 'test/mocks'}",
                f"-I{ROOT / 'include'}",
                str(HARNESS),
                str(DEVICE_SOURCE),
                "-o",
                str(executable),
            ]
            compiled = subprocess.run(
                command,
                cwd=ROOT,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=30,
            )
            self.assertEqual(
                compiled.returncode,
                0,
                f"ScreenDevice harness did not compile:\n{compiled.stdout}\n{compiled.stderr}",
            )
            executed = subprocess.run(
                [str(executable)],
                cwd=ROOT,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=30,
            )
            self.assertEqual(
                executed.returncode,
                0,
                f"ScreenDevice harness failed:\n{executed.stdout}\n{executed.stderr}",
            )

    def test_teardown_waits_for_ui_task_before_unconfigure(self):
        device = DEVICE_SOURCE.read_text(encoding="utf-8")
        runtime_header = RUNTIME_HEADER.read_text(encoding="utf-8")
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        peripheral = PERIPHERAL_SOURCE.read_text(encoding="utf-8")
        framework = FRAMEWORK_SOURCE.read_text(encoding="utf-8")

        unconfigure = braced_block(
            device, "bool ScreenDevice::unconfigure(const String& peripheralId)"
        )
        self.assertIn("if (_active || _display || _touch) return false;", unconfigure)
        self.assertNotIn("deactivate();", unconfigure)
        self.assertIn("bool stop(String* error = nullptr);", runtime_header)

        stop = braced_block(runtime, "bool ScreenRuntime::stop(String* error)")
        self.assertIn("state.stopRequested.store(true", stop)
        self.assertIn("SCREEN_RUNTIME_STOP_TIMEOUT", stop)
        self.assertRegex(stop, re.compile(r"if \(task\).*?return false;", re.DOTALL))

        teardown = braced_block(
            peripheral, "bool PeripheralManager::teardownHardware(const PeripheralConfig& config)"
        )
        stop_at = teardown.index("ScreenRuntime::instance().stop(&stopError)")
        unconfigure_at = teardown.index("device.unconfigure(config.id)")
        self.assertLess(stop_at, unconfigure_at)
        self.assertIn("SCREEN_DEVICE_STILL_ACTIVE", teardown)

        shutdown = braced_block(framework, "void FastBeeFramework::shutdown()")
        self.assertIn("ScreenRuntime::instance().stop(&screenStopError)", shutdown)

    def test_system_actions_are_queued_and_buzzer_shutdown_is_fail_safe(self):
        runtime_header = RUNTIME_HEADER.read_text(encoding="utf-8")
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        backend = (ROOT / "src/screen/RgbDisplayBackend.cpp").read_text(
            encoding="utf-8"
        )
        self.assertIn("requestSystemAction(ScreenSystemAction action", runtime_header)
        request = braced_block(
            runtime,
            "bool ScreenRuntime::requestSystemAction(ScreenSystemAction action",
        )
        self.assertIn("state.pendingSystemAction", request)
        self.assertIn("xTaskNotifyGive(state.task)", request)
        self.assertNotIn("restartNetwork", request)
        self.assertIn("BUZZER_PULSE_MS = 80", runtime)
        self.assertIn("BUZZER_OFF_RETRY_MS = 100", runtime)
        self.assertIn("buzzer off write failed; retrying", runtime)
        self.assertIn("for (uint8_t attempt = 0; attempt < 3; ++attempt)", runtime)
        self.assertIn("setBuzzer(false)", backend)
        self.assertIn("updateRegister(outputRegister(), _config.controlBuzzerMask", backend)

    def test_buzzer_mask_is_persisted_routed_and_defaults_to_disabled(self):
        header = PERIPHERAL_HEADER.read_text(encoding="utf-8")
        persistence = PERIPHERAL_PERSISTENCE.read_text(encoding="utf-8")
        route = PERIPHERAL_ROUTE.read_text(encoding="utf-8")

        self.assertIn("uint8_t controlBuzzerMask", header)
        defaults = braced_block(
            header, "inline void initializeDisplayDefaults(PeripheralConfig& config)"
        )
        self.assertIn("config.params.display.controlBuzzerMask = 0", defaults)
        self.assertIn(
            'FastBee::setFixedJsonField(params, "controlBuzzerMask", display.controlBuzzerMask)', persistence
        )
        self.assertIn("LOAD_DISPLAY_EXTRA(controlBuzzerMask, 0, 255)", persistence)
        route_serializer = PERIPHERAL_ROUTE_MAPPER.read_text(encoding="utf-8")
        route_params = PERIPHERAL_PARAM_APPLY.read_text(encoding="utf-8")
        self.assertIn(
            'FastBee::setFixedJsonField(params, "controlBuzzerMask", display.controlBuzzerMask)', route_serializer
        )
        self.assertIn("READ_DISPLAY_EXTRA(controlBuzzerMask, 0, 255)", route_params)
        self.assertIn(
            'controlBuzzerMask && control != "ch32v003"', route_params
        )

    def test_saved_layout_is_refreshed_but_display_change_requires_restart(self):
        panel = PANEL_SOURCE.read_text(encoding="utf-8")
        save = braced_block(panel, "ScreenPanelManager::SaveResult ScreenPanelManager::saveConfig(")
        self.assertIn("displayChanged = _displayRef != nextDisplayRef", save)
        self.assertIn("runtime.stop(&stopError)", save)
        self.assertIn("SCREEN_DISPLAY_RESTART_REQUIRED", save)
        self.assertIn("runtime.requestRefresh()", save)
        self.assertNotIn("reportApplication(true, false)", save)
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        self.assertIn("reportRenderedRevision(snapshot->revision)", runtime)

    def test_resource_metadata_covers_snapshot_stripe_and_stack(self):
        feature = FEATURE_SOURCE.read_text(encoding="utf-8")
        framework = FRAMEWORK_SOURCE.read_text(encoding="utf-8")
        self.assertRegex(feature, re.compile(
            r'registerFeature\(\{"screenPanel".*?80,\s*69632,.*?nullptr,\s*20,\s*false\}\);',
            re.DOTALL,
        ))
        self.assertIn('{"screenPanel", 20}', framework)
        self.assertIn("screenMemoryAvailable", RUNTIME_SOURCE.read_text(encoding="utf-8"))
        self.assertIn("MALLOC_CAP_SPIRAM", RUNTIME_SOURCE.read_text(encoding="utf-8"))

    def test_renderer_exposes_rotation_icons_and_restart_warning(self):
        runtime = (RUNTIME_SOURCE.read_text(encoding="utf-8") + "\n"

                   + (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf-8"))
        self.assertIn("mapScreenRect(", runtime)
        self.assertIn("screenRectContains(rect, x, y)", runtime)
        self.assertNotIn("card.forecastCount", runtime)
        for icon in ("temperature", "humidity", "light", "power", "switch",
                     "wifi", "home", "chart", "clock", "warning"):
            self.assertIn(f'id == "{icon}"', runtime)
        for condition in ("clear-night", "thunder", "fog", "wind", "cold", "hot"):
            self.assertIn(f'"{condition}"', runtime)
        self.assertIn('"历史保存失败"', runtime)
        self.assertIn('"仍不保存并重启?"', runtime)
        self.assertIn('"仍重启"', runtime)
        self.assertIn('"确认重启设备?"', runtime)

    def test_spi_controller_dimensions_are_rejected_at_both_layers(self):
        peripheral = (ROOT / "src/core/PeripheralManagerValidation.cpp").read_text(encoding="utf-8")
        spi = SPI_SOURCE.read_text(encoding="utf-8")
        self.assertIn("shortSide > 240 || longSide > 320", peripheral)
        self.assertIn("DISPLAY_DIMENSIONS_UNSUPPORTED", peripheral)
        self.assertIn("shortSide > 240 || longSide > 320", spi)
        self.assertIn("SCREEN_DISPLAY_DIMENSIONS_UNSUPPORTED", spi)

    def test_spi_and_gt911_backends_keep_shared_bus_and_input_contracts(self):
        spi = SPI_SOURCE.read_text(encoding="utf-8")
        touch = TOUCH_SOURCE.read_text(encoding="utf-8")
        self.assertIn("Do not call SPI.end()", spi)
        self.assertIn("pixelCount < static_cast<size_t>(width) * height", spi)
        self.assertIn("beginTransaction();", spi)
        self.assertIn("endTransaction();", spi)
        self.assertIn("GT911_ADDRESS_PRIMARY = 0x5D", touch)
        self.assertIn("GT911_ADDRESS_SECONDARY = 0x14", touch)
        self.assertIn("auto& bus = I2CBusManager::instance()", touch)
        self.assertIn("_leased = bus.acquire(this, config.touchSda, config.touchScl,", touch)
        self.assertIn("_alternateLeased = bus.acquire(&_alternateOwner, config.touchSda,", touch)
        self.assertIn("I2CBusManager::instance().deferRelease", touch)
        self.assertIn("if (!clearStatus())", touch)
        for rotation in ("case 1:", "case 2:", "case 3:"):
            self.assertIn(rotation, touch)

    def test_render_and_touch_faults_drive_a_bounded_onscreen_indicator(self):
        runtime = RUNTIME_SOURCE.read_text(encoding="utf-8")
        device = DEVICE_SOURCE.read_text(encoding="utf-8")
        header = (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf-8")
        self.assertIn("renderFaultFirstMs = now;", runtime)
        self.assertIn("now - renderFaultFirstMs > 5000U", runtime)
        self.assertIn("device.touchError().length() > 0", runtime)
        self.assertIn("renderer.render(*snapshot, confirmationCardId, error, faultFlags)", runtime)
        self.assertIn("renderedFaultFlags = faultFlags;", runtime)
        self.assertIn("if (faultFlags != renderedFaultFlags) forceRender = true;", runtime)
        self.assertIn('_touchError = "SCREEN_TOUCH_COMMUNICATION_FAILED";', device)
        self.assertIn("bool ScreenDevice::serviceTouch(uint32_t nowMs)", device)
        self.assertIn("drawFaultIndicator", header)
        self.assertIn("SCREEN_FAULT_RENDER_RETRY", header)
        self.assertIn("SCREEN_FAULT_TOUCH", header)
        self.assertIn('labels[count++] = "渲染异常";', header)
        self.assertIn('labels[count++] = "触摸异常";', header)


if __name__ == "__main__":
    unittest.main()
