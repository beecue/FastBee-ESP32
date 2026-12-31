"""Exercise production revision-wake and idle-sleep paths without hardware."""
from pathlib import Path
import unittest

from test.unit import test_panel_runtime_regressions as helpers

ROOT = Path(__file__).resolve().parents[2]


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
        marker = 'if (controlSessionRevision != snapshot->revision)'
        production = runtime[runtime.index('if (controlSessionPage !='):runtime.index(marker)] + marker + helpers.block(runtime, marker)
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
        start = runtime.index('const bool canWakeLocally = device.touch()')
        # Isolate the sleep decision from the V3 telemetry block above it.
        condition = runtime.index('canWakeLocally && !sleeping', start)
        fragment = runtime[start:runtime.index(';', start) + 1] + '\n' + runtime[runtime.rindex('if (', start, condition):]
        prefix = fragment[:fragment.index('{')]
        production = prefix + helpers.block(fragment, 'if (')
        self.compile_run(r'''
#include <cassert>
#include <cstdint>
#include "screen/ScreenInteraction.h"
using FastBee::Screen::ScreenControlSession;
struct Touch { bool ok=true; bool ready() { return ok; } };
struct Display { int calls=0; bool ok=true; bool setSleep(bool asleep) { assert(asleep); ++calls; return ok; } };
struct Device { Touch t; Display d; bool attached=true; Touch* touch() { return attached?&t:nullptr; } Display* display() { return &d; } };
struct Renderer { int bufferBytes() { return 16; } };
struct Harness {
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
    jc.pollJc(); assert(!jc.sleeping);
    jc.firstTouch=false; jc.pollJc(); assert(jc.sleeping);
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
