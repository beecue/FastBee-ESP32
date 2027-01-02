"""Exercise production revision-wake and idle-sleep paths without hardware."""
from pathlib import Path
import unittest

from test.unit import test_panel_runtime_regressions as helpers

ROOT = Path(__file__).resolve().parents[2]


def idle_sleep(runtime):
    start = runtime.index('const bool canWakeLocally = device.touch()')
    # Isolate the sleep decision from the V3 telemetry block above it.
    condition = runtime.index('canWakeLocally && !sleeping', start)
    fragment = runtime[runtime.rindex('if (', start, condition):]
    return (runtime[start:runtime.index(';', start) + 1] + '\n' +
            fragment[:fragment.index('{')] + helpers.block(fragment, 'if ('))


def page_or_revision_change(runtime):
    marker = 'if (controlSessionRevision != snapshot->revision)'
    return runtime[runtime.index('if (controlSessionPage !='):runtime.index(marker)] + marker + helpers.block(runtime, marker)


class ScreenSleepRecoveryTests(unittest.TestCase):
    compile_run = helpers.PanelRuntimeRegressionTests.compile_run

    def test_jc_v3_default_sleep_only_from_current_local_card(self):
        runtime = (ROOT / 'src/screen/ScreenRuntime.cpp').read_text(encoding='utf-8')
        panel = (ROOT / 'src/core/ScreenPanelManager.cpp').read_text(encoding='utf-8')
        guard = helpers.block(panel, 'bool ScreenPanelManager::isDefaultSleepTarget(')
        tap = helpers.block(runtime, 'void handleTap(')
        start = tap.index('if (card.kind == ScreenCardKind::SYSTEM && card.visualType == ScreenVisualType::ACTION')
        self.assertLess(tap.index('if (card.pending)'), start)
        self.assertLess(tap.index('if (card.requiresConfirmation)'), start)
        self.assertIn('if (!copyConfig(config, revision, persisted) || !persisted)', panel)
        production = tap[start:tap.index('#endif', start)]
        self.compile_run(r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
using String=std::string;
struct PanelLock { bool ok; PanelLock(bool mutex,int ticks):ok(mutex){assert(!ticks);} bool locked(){return ok;} };
struct ScreenPanelManager {
    bool _mutex=true,_initialized=true,_persisted=false,_recoveredFromBackup=false,_restartRequired=false;
    unsigned _revision=1; char _activePageId[41]="desk";
    static ScreenPanelManager& instance(){static ScreenPanelManager m;return m;}
    bool isDefaultSleepTarget(uint32_t revision,const char* pageId,const char* cardId) const GUARD
};
enum class ScreenCardKind { SYSTEM,CONTROL };
enum class ScreenVisualType { ACTION,SWITCH };
enum class ScreenSystemAction { SLEEP };
struct Card {
    ScreenCardKind kind=ScreenCardKind::SYSTEM;
    ScreenVisualType visualType=ScreenVisualType::ACTION;
    const char *systemActionId="sleep", *id="desk-sleep";
    bool interactive=true; char error[24]={};
} card;
struct Snapshot {
    unsigned activePageIndex=0,pageCount=2,revision=1;
    struct Page { const char* id; } pages[2]={{"desk"},{"display"}};
} snapshot;
struct ScreenRuntime {
    bool touch=true; int calls=0;
    std::atomic<bool> refreshRequested{false};
    static ScreenRuntime& instance(){static ScreenRuntime rt;return rt;}
    bool requestSystemAction(ScreenSystemAction action,int value,String& error){
        assert(action==ScreenSystemAction::SLEEP && !value);
        ++calls; if(!touch)error="no wake"; return touch;
    }
};
ScreenRuntime& runtimeState(){return ScreenRuntime::instance();}
int normal=0;
bool dispatchCardAction(Card&,bool,unsigned){++normal;return false;}
void strlcpy(char* dst,const char* s,size_t len){std::snprintf(dst,len,"%s",s);}
struct Log {void printf(const char*,const char*,unsigned){}} Serial;
void tap(){ PRODUCTION }
int main(){
    auto& m=ScreenPanelManager::instance(); auto& r=runtimeState();
    tap(); assert(r.calls==1 && !normal);
    r.touch=false; tap(); assert(r.calls==2 && !strcmp(card.error,"no wake") && !normal);
    r.touch=true; r.refreshRequested=true; tap(); r.refreshRequested=false;
    card.interactive=false; tap(); card.interactive=true;
    card.systemActionId="restart"; tap(); card.systemActionId="sleep";
    card.kind=ScreenCardKind::CONTROL; tap(); card.kind=ScreenCardKind::SYSTEM;
    snapshot.activePageIndex=2; tap(); snapshot.activePageIndex=0;
    assert(r.calls==2 && !normal);
    m._persisted=true; tap(); m._persisted=false;
    m._recoveredFromBackup=true; tap(); m._recoveredFromBackup=false;
    m._mutex=false; tap(); m._mutex=true;
    m._restartRequired=true; tap(); m._restartRequired=false;
    m._revision=2; tap(); snapshot.revision=2; tap(); snapshot.revision=m._revision=1;
    card.id="display-sleep"; tap(); snapshot.activePageIndex=1; tap();
    assert(r.calls==2 && normal==8);
    strcpy(m._activePageId,"display"); tap(); assert(r.calls==3 && !card.error[0] && normal==8);
}
'''.replace('GUARD', guard).replace('PRODUCTION', production))

    def test_sleep_suppresses_flush_and_preserves_awake_retry(self):
        runtime = (ROOT / 'src/screen/ScreenRuntime.cpp').read_text(encoding='utf-8')
        gate = runtime.index('const bool canSubmitFrame =')
        decision = runtime[gate:runtime.index(';', gate) + 1]
        self.assertLess(runtime.index('if (sleeping) forceRender = false;'),
                        runtime.index('if (isolation.allowSnapshot('))
        self.assertLess(runtime.index('if (controlSessionRevision != snapshot->revision)'), gate)
        self.assertIn('renderer.invalidate();', helpers.block(runtime,
            'if (brightnessSet && device.display()->setSleep(false))'))
        normal = runtime.index('if (canSubmitFrame && (forceRender', gate)
        isolated = runtime.index('if (canSubmitFrame && isolation.', gate)
        self.assertLess(normal, runtime.index('if (!renderer.render(', gate))
        self.compile_run(r'''
#include <cstdint>
#include <cassert>
struct Isolation { bool allowRender(bool allowed) {return allowed;} } isolation;
bool render(bool sleeping, bool renderRetryPending, uint32_t now, uint32_t lastRenderAttemptMs,
            bool forceRender, unsigned hash, bool isolated=false,
            bool isolationPhase=true, bool isolationPhaseFrame=false) {
    constexpr unsigned previousHash=1;
    GATE
    if (isolated) { ISOLATED return true; }
    else { NORMAL return true; }
    return false;
}
int main() {
    for(int mode=0;mode<2;++mode) {
        for(unsigned ms=0;ms<300000;ms+=20) {
            assert(!render(true,false,ms,0,true,ms,mode,true,true));
            assert(!render(true,true,ms,0,false,ms,mode,true,true));
        }
        assert(render(false,false,0,0,true,1,mode));
        assert(!render(false,false,0,0,false,1,mode));
        assert(render(false,false,0,0,false,2,mode));
        assert(!render(false,true,249,0,true,2,mode));
        assert(render(false,true,250,0,true,2,mode));
        assert(!render(false,true,148,UINT32_MAX-100,true,2,mode));
        assert(render(false,true,149,UINT32_MAX-100,true,2,mode));
    }
    assert(!render(false,false,0,0,true,2,true,false,true));
}
'''.replace('GATE', decision).replace('NORMAL', runtime[normal:runtime.index('{', normal)])
           .replace('ISOLATED', runtime[isolated:runtime.index('{', isolated)]), [ROOT / 'include'])

    def test_saved_revision_wakes_and_clears_control_permission(self):
        runtime = (ROOT / 'src/screen/ScreenRuntime.cpp').read_text(encoding='utf-8')
        production = page_or_revision_change(runtime)
        self.compile_run(r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include "screen/ScreenInteraction.h"
using FastBee::Screen::ScreenControlSession;
struct Snapshot { uint32_t revision=38; uint8_t brightnessPercent=52, activePageIndex=0; };
struct TouchGesture { bool down=false, suppressUntilRelease=false; };
struct Display {
    bool brightnessOk=true, wakeOk=true; int brightnessCalls=0, wakeCalls=0;
    bool setBrightness(uint8_t v) { assert(v==52); ++brightnessCalls; return brightnessOk; }
    bool setSleep(bool value) { assert(!value); ++wakeCalls; return wakeOk; }
};
struct Device { Display d; Display* display() { return &d; } };
struct Renderer {
    int invalidations=0; void closeNavigation() {} void setPressed(const char*) {}
    void invalidate() { ++invalidations; } int bufferBytes() { return 16; }
};
struct Harness {
    Snapshot s; Snapshot* snapshot=&s; Device device; Renderer renderer;
    ScreenControlSession controlSession; TouchGesture gesture;
    uint32_t controlSessionRevision=37, lastInteractionMs=1, now=500;
    uint8_t appliedBrightness=52, controlSessionPage=0; bool sleeping=true, forceRender=false, confirmationDisplayed=true;
    char confirmationCardId[32]="motor-approval";
    int snapshotBytes=10, framebufferBytes=100, updates=0;
    Harness() { gesture.down=true; }
    void updateRuntimeState(bool running,bool asleep,int bytes) {
        assert(running&&!asleep&&bytes==126); ++updates;
    }
    void refresh() { PRODUCTION }
};
int main() {
    Harness h; h.controlSession.approve("motor.example",0); h.refresh();
    assert(!h.sleeping&&h.updates==1&&h.device.d.wakeCalls==1);
    assert(h.gesture.suppressUntilRelease&&!h.gesture.down);
    assert(!h.controlSession.allows("motor.example")&&!h.confirmationCardId[0]);
    assert(h.lastInteractionMs==500&&h.forceRender&&h.controlSessionRevision==38);
    h.refresh(); assert(h.device.d.wakeCalls==1&&h.updates==1);
    h.controlSession.approve("motor.example",0);
    h.confirmationDisplayed=true; strcpy(h.confirmationCardId,"motor-approval"); h.forceRender=false;
    h.s.activePageIndex=1; h.refresh();
    assert(h.forceRender && !h.confirmationDisplayed && !h.confirmationCardId[0]);
    assert(!h.controlSession.allows("motor.example") && h.controlSessionPage==1 && h.device.d.wakeCalls==1);
    for (int cycle=2;cycle<=100;++cycle) {
        ++h.s.revision;
        h.now+=31000;
        h.sleeping=true;
        h.gesture={true,false};
        h.controlSession.approve("motor.example",0);
        h.refresh();
        assert(!h.sleeping&&h.updates==cycle&&h.gesture.suppressUntilRelease&&!h.gesture.down);
        assert(h.lastInteractionMs==h.now&&!h.controlSession.allows("motor.example"));
        h.refresh();
        assert(h.device.d.wakeCalls==cycle&&h.device.d.brightnessCalls==cycle);
    }
    Harness brightnessFailure; brightnessFailure.device.d.brightnessOk=false;
    brightnessFailure.refresh();
    assert(brightnessFailure.sleeping&&brightnessFailure.updates==0&&brightnessFailure.device.d.wakeCalls==0);
    Harness wakeFailure; wakeFailure.device.d.wakeOk=false; wakeFailure.refresh();
    assert(wakeFailure.sleeping&&wakeFailure.updates==0&&!wakeFailure.gesture.suppressUntilRelease);
}
'''.replace('PRODUCTION', production), [ROOT / 'include'])

    def test_disabled_timeout_stays_awake_and_sleep_requires_ready_touch(self):
        runtime = (ROOT / 'src/screen/ScreenRuntime.cpp').read_text(encoding='utf-8')
        production = idle_sleep(runtime)
        self.compile_run(r'''
#include <cassert>
#include <cstdint>
#include "screen/ScreenInteraction.h"
using FastBee::Screen::ScreenControlSession;
struct Touch { bool ok=true; bool ready() { return ok; } };
struct Display { int calls=0; bool ok=true; bool setSleep(bool asleep) { assert(asleep); ++calls; return ok; } };
struct Device { Touch t; Display d; bool attached=true; Touch* touch() { return attached?&t:nullptr; } Display* display() { return &d; } };
struct Renderer { int bufferBytes() { return 16; } };
namespace Camera::JcStill {
    int hidden=0;
    void presented(uint32_t r, int p, bool show){assert(!show && r==3 && p==1); ++hidden;}
}
struct Harness {
    struct View { uint32_t revision=3; int activePageIndex=1; } view, *snapshot=&view;
    Device device; Renderer renderer; ScreenControlSession controlSession;
    uint32_t now=200000, lastInteractionMs=0, idleSleepSeconds=0;
    bool sleeping=false, firstTouch=false; char confirmationCardId[32]="approved";
    int updates=0,snapshotBytes=10,framebufferBytes=100;
    void updateRuntimeState(bool running,bool asleep,int bytes) { assert(running&&asleep&&bytes==126); ++updates; }
    void poll() { PRODUCTION }
#define FASTBEE_JC_V3_APP 1
    void pollJc() { PRODUCTION }
};
int main() {
    Harness jc; jc.idleSleepSeconds=30; jc.firstTouch=true;
    jc.pollJc(); assert(!jc.sleeping && Camera::JcStill::hidden==0);
    jc.firstTouch=false; jc.pollJc(); assert(jc.sleeping && Camera::JcStill::hidden==1);
    Harness h; h.poll(); assert(!h.sleeping&&h.device.d.calls==0);
    h.now=0xffffffffU; h.poll(); assert(!h.sleeping&&h.device.d.calls==0);
    h.idleSleepSeconds=30; h.now=29999; h.poll(); assert(!h.sleeping);
    h.now=30000; h.controlSession.approve("motor.example",0); h.poll();
    assert(h.sleeping&&h.updates==1&&!h.confirmationCardId[0]&&!h.controlSession.allows("motor.example"));
    h.poll(); assert(h.device.d.calls==1);
    for (int cycle=2;cycle<=100;++cycle) {
        h.sleeping=false;
        h.lastInteractionMs=h.now;
        h.now+=29999;
        h.poll(); assert(!h.sleeping);
        ++h.now;
        h.poll(); h.poll();
        assert(h.sleeping&&h.updates==cycle&&h.device.d.calls==cycle);
    }
    Harness missing; missing.idleSleepSeconds=30; missing.device.attached=false;
    missing.poll(); assert(!missing.sleeping&&missing.device.d.calls==0);
    missing.device.attached=true; missing.device.t.ok=false; missing.poll(); assert(!missing.sleeping);
    missing.device.t.ok=true; missing.device.d.ok=false; missing.poll(); assert(!missing.sleeping&&missing.updates==0);
}
'''.replace('PRODUCTION', production), [ROOT / 'include'])

    def test_500_idle_sleep_touch_wakes_preserve_contact_and_permission_boundaries(self):
        runtime = (ROOT / 'src/screen/ScreenRuntime.cpp').read_text(encoding='utf-8')
        touch = runtime[runtime.rindex('ITouchBackend* touch = device.touch();'):]
        retry = touch.index('if (touchWakePending && sleeping &&')
        mark = touch.index('lastInteractionMs = now;', touch.index('touch->poll(point)'))
        first = touch.rindex('if (point.cancelled)', 0, touch.index('touchWakeContactDown = false;'))
        # Count any contact reaching the ordinary interaction branches, even
        # if a later hit test would reject it. No physical action is dispatched.
        ordinary = touch.index('else if (point.pressed)', touch.index('else if (gesture.suppressUntilRelease)', first))
        self.compile_run(r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include "screen/ScreenInteraction.h"
using FastBee::Screen::ScreenControlSession;
#define FASTBEE_JC_V3_APP 1
#define FASTBEE_SCREEN_LVGL 1
#define LOG_WARNINGF(...) ((void)0)
struct Logger { void infof(const char*, ...) {} } LOGGER;
struct TouchGesture GESTURE_BODY;
namespace Camera::JcStill {
    int hidden=0;
    void presented(uint32_t, int, bool show){assert(!show); ++hidden;}
}
struct Snapshot { uint32_t revision=1; uint8_t activePageIndex=0, brightnessPercent=52; };
struct Device {
    int sleeps=0, wakes=0, brightnessCalls=0;
    bool failBrightness=false, failWake=false;
    uint8_t brightness=0;
    Device* touch() { return this; }
    Device* display() { return this; }
    bool ready() { return true; }
    bool setBrightness(uint8_t value) {
        ++brightnessCalls; brightness=value; return !failBrightness;
    }
    bool setSleep(bool off) {
        if (off) { ++sleeps; return true; }
        ++wakes; return !failWake;
    }
};
struct Renderer {
    int invalidations=0, pauses=0;
    void invalidate() { ++invalidations; }
    void pollDesktop(uint32_t, bool paused) { assert(paused); ++pauses; }
    void setPressed(const char*) {}
    void closeNavigation() {}
    int bufferBytes() { return 16; }
};
struct Worker {
    Snapshot s; Snapshot* snapshot=&s; Device device; Renderer renderer;
    ScreenControlSession controlSession; TouchGesture gesture;
    bool sleeping=false, firstTouch=false, forceRender=false, confirmationDisplayed=false;
    bool brightnessOverridden=false, touchWakePending=false, touchWakeContactDown=false;
    uint8_t touchWakeAttempts=0, appliedBrightness=35, controlSessionPage=0;
    uint32_t touchWakeNextAttemptMs=0, controlSessionRevision=1, idleSleepSeconds=30;
    uint32_t now=0, lastInteractionMs=0;
    int snapshotBytes=10, framebufferBytes=100, updates=0, ordinary=0;
    char confirmationCardId[32]={};
    void updateRuntimeState(bool running, bool asleep, int bytes) {
        assert(running && asleep==sleeping && asleep==(updates%2==0) && bytes==126);
        ++updates;
    }
    void approve() {
        controlSession.approve("motor.test",now);
        std::strcpy(confirmationCardId,"confirm");
        assert(controlSession.allows("motor.test"));
    }
    void checkCleared() {
        assert(!controlSession.allows("motor.test") && !confirmationCardId[0]);
    }
    void idle() { IDLE_BODY }
    void refresh() { PAGE_BODY }
    void tick() { RETRY_BODY }
    void contact(bool down, bool cancelled=false) {
        struct { bool pressed, cancelled; unsigned x,y; } point{down,cancelled,10,20};
        MARK_CONTACT
        CONTACT_BODY else { ++ordinary; }
        tick();
    }
};
void run(uint32_t start) {
    Worker h;
    Camera::JcStill::hidden=0;
    h.lastInteractionMs=start;
    for (int cycle=0; cycle<500; ++cycle) {
        assert(!h.sleeping && !h.touchWakePending && !h.touchWakeContactDown);
        h.now=h.lastInteractionMs+29999U;
        h.approve(); h.idle(); assert(!h.sleeping && h.device.sleeps==cycle);
        ++h.now; h.idle(); h.idle();
        assert(h.sleeping && h.device.sleeps==cycle+1 && h.renderer.pauses==cycle+1);
        assert(Camera::JcStill::hidden==cycle+1);
        h.checkCleared();
        h.forceRender=false;
        h.brightnessOverridden=cycle%2;
        const bool retry=cycle%4<2, released=cycle%4==0;
        h.device.failBrightness=retry;
        const int calls=h.device.brightnessCalls, wakes=h.device.wakes;
        h.contact(true);
        if (retry) {
            assert(h.sleeping && h.touchWakePending && h.device.wakes==wakes);
            h.device.failBrightness=false;
            h.device.failWake=true;
            h.now+=99U; h.contact(!released);
            assert(h.device.brightnessCalls==calls+1);
            ++h.now; h.tick();
            assert(h.sleeping && h.touchWakeAttempts==2 && h.device.wakes==wakes+1);
            h.device.failWake=false;
            h.now+=99U; h.tick(); assert(h.sleeping);
            ++h.now; h.tick();
        }
        assert(!h.sleeping && h.forceRender && h.lastInteractionMs==h.now);
        assert(h.device.brightnessCalls==calls+(retry?3:1) && h.device.wakes==wakes+(retry?2:1));
        assert(h.device.brightness==(h.brightnessOverridden?35:52));
        assert(h.updates==2*(cycle+1) && h.renderer.invalidations==cycle+1);
        assert(!h.touchWakePending && !h.touchWakeContactDown && !h.gesture.down);
        assert(h.gesture.suppressUntilRelease==!released);
        if (!released) {
            ++h.now; h.contact(true); ++h.now; h.contact(false);
        }
        assert(!h.gesture.suppressUntilRelease && h.ordinary==cycle*2);
        h.checkCleared();
        // A separate tap is accepted again after the wake contact ends.
        ++h.now; h.contact(true); ++h.now; h.contact(false);
        assert(h.ordinary==(cycle+1)*2);
        if (cycle%25==0) {
            for (uint8_t page : {1,0}) {
                h.approve(); h.confirmationDisplayed=true; h.s.activePageIndex=page;
                h.refresh(); h.checkCleared();
                assert(!h.confirmationDisplayed && h.controlSessionPage==page);
            }
        }
    }
}
int main() {
    run(UINT32_MAX-30050U); // First retry crosses rollover.
    run(UINT32_MAX-15000U); // First idle timeout crosses rollover.
    // A layout save may win the race with a queued touch retry. Re-enter
    // the previous page while the finger is down; the lift must stay inert.
    Worker h;
    h.now=30000; h.idle(); h.device.failWake=true; h.contact(true);
    assert(h.sleeping && h.touchWakePending);
    h.device.failWake=false; h.now+=50; ++h.s.revision;
    h.s.activePageIndex=1; h.refresh();
    assert(!h.sleeping && h.gesture.suppressUntilRelease);
    h.now+=50; h.contact(true); h.s.activePageIndex=0; h.refresh(); h.contact(false);
    assert(!h.touchWakePending && !h.touchWakeContactDown && !h.ordinary);
    assert(h.device.wakes==2 && h.updates==2 && !h.gesture.suppressUntilRelease);
    // Cancel a failed wake. The old deadline must not wake the panel.
    h.now+=30000; h.idle(); h.device.failBrightness=true; h.contact(true);
    h.contact(false,true); h.device.failBrightness=false; h.now+=100; h.tick();
    assert(h.sleeping && !h.touchWakePending && h.device.wakes==2);
    h.contact(true); h.contact(false);
    assert(!h.sleeping && h.updates==4 && h.device.wakes==3 && !h.ordinary);
}
'''.replace('GESTURE_BODY', helpers.block(runtime, 'struct TouchGesture'))
           .replace('IDLE_BODY', idle_sleep(runtime))
           .replace('PAGE_BODY', page_or_revision_change(runtime))
           .replace('MARK_CONTACT', touch[mark:touch.index(';', mark) + 1])
           .replace('RETRY_BODY', touch[retry:touch.index('const bool requestedRefresh', retry)])
           .replace('CONTACT_BODY', touch[first:ordinary]), [ROOT / 'include'])
