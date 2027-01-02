"""Physical consent, voice admission and touch isolation on the audio buttons."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class LocalButtonTest(unittest.TestCase):
    def test_release_and_cancel(self):
        cxx = shutil.which("g++") or shutil.which("clang++")
        if not cxx:
            self.skipTest("Requires C++17")
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
        begin = runtime.index("struct TouchGesture {")
        gesture = runtime[begin:runtime.index("};", begin) + 2]
        begin = runtime.index("// Consume this contact here")
        route = runtime[begin:runtime.index("if (point.cancelled) {", begin)]
        begin = runtime.index("if (gesture.suppressUntilRelease)", begin)
        release = runtime[begin:runtime.index("} else if (point.pressed)", begin) + 1]
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-local-mic-") as folder:
            binary = Path(folder) / ("mic.exe" if os.name == "nt" else "mic")
            cpp = Path(folder) / "mic.cpp"
            cpp.write_text(r"""
#include <cassert>
#include <atomic>
#include <cstdlib>
#include <string>
#define FASTBEE_ENABLE_AUDIO 1
#define FASTBEE_ENABLE_VOICE_CHAT 1
#include "screen/LocalAudioButton.h"
struct Fake {
    bool permit=false, recording=false, replaying=false, ready=true;
    unsigned starts=0, finishes=0, voiceCancels=0, attempts=0, polls=0;
    unsigned ticket=0, accepted=0, rejected=0;
    unsigned stops=0;
    void stopPlayback() { ++stops; }
    unsigned pendingVoiceChoice() const { return ticket; }
    void finishVoiceChoice(unsigned id, bool confirm) {
        if (ticket && id == ticket) {
            ticket=0;
            if (confirm) ++accepted; else ++rejected;
        }
    }
    unsigned beginVoiceCapture() { ++attempts; if (!ready) return 0; permit=false; recording=true; return ++starts; }
    void cancelHandsFree() {}
    struct Wake { bool enabled=false, handsFree=false; };
    Wake wake{true,false};
    unsigned enables=0;
    Wake wakeStatus() const { return wake; }
    bool setWakeHandsFree(bool on, unsigned held) {
        if(on) { assert(held>=2000 && held<=5000); ++enables; }
        wake.handsFree=on; return true;
    }
    void poll() { ++polls; }
    void cancelVoiceCapture(unsigned id) { assert(id && id==starts); ++voiceCancels; recording=false; }
    bool acceptsTones() const { return ready; }
    const char* toneState() const { return replaying ? "replaying" : "idle"; }
    bool capturing() const { return recording; }
    unsigned micPermitRemainingMs() const { return permit; }
    void grantLocalMic() { permit=true; }
    void revokeLocalMic() { permit=recording=replaying=false; }
    unsigned beginLocalCapture() { assert(permit); recording=true; return ++starts; }
    bool holdLocalCapture(unsigned id) const { return recording && starts==id; }
    bool finishLocalCapture(unsigned id) {
        if(!holdLocalCapture(id)) return false;
        recording=false; replaying=true; ++finishes; return true;
    }
};
@GESTURE@
struct Route {
    enum class ScreenCardKind { SYSTEM, CONTROL };
    struct Card { ScreenCardKind kind; const char *systemActionId, *id; };
    struct Snapshot {
        Card cards[2]{{ScreenCardKind::SYSTEM,"voice-chat","v"},{ScreenCardKind::CONTROL,"","motor"}};
        unsigned revision=5, activePageIndex=1;
    } layout, *snapshot=&layout;
    struct Renderer {
        unsigned ticket=0;
        bool listening=false;
        bool stoppable=false;
        bool voiceCanStop() const { return stoppable; }
        bool voiceAnswerTap(int,int,int) const { return false; }
        bool handsFreeActive() const { return listening; }
        bool navigationOpen() const { return false; }
        int hitTest(const Snapshot&, int x, int) const { return x; }
        bool actionHitTest(const Snapshot&, const Card&, int, int) const { return true; }
        int cardBounds(const Snapshot&,const Card&) const { return 1; }
        int choice=0; int handsFreeChoice(int,int,int) const { return choice; }
        unsigned voiceChoiceTicket() const { return ticket; }
        int voiceChoice(int,int,int) const { return 2; }
        void setPressed(const char*,int=0,int=0) {}
    } renderer;
    struct Device {
        Device* touch() { return this; }
        bool ready() { return true; }
        std::string touchError() { return {}; }
    } device;
    struct State { std::atomic<bool> refreshRequested{false}; } state;
    Fake localAudio;
    FastBee::Screen::LocalAudioButton micButton;
    TouchGesture gesture;
    static constexpr unsigned TAP_MOVE_PX=16, TAP_MAX_MS=500;
    unsigned voiceTurnRevision=0, voiceTurnPage=0, displayedTicket=0, wakeRevision=0;
    unsigned handsRevision=0, handsPage=0, handsAt=0, forwarded=0, executed=0;
    bool handsDisplayed=false, voiceTouchDown=false, renderRetryPending=false, sleeping=false, forceRender=false;
    const char* handsNotice=nullptr;
    char confirmationCardId[1]{};
    void executeVoice(unsigned id) { assert(id==displayedTicket); ++executed; }
    struct Point { int x,y; bool pressed, cancelled; };
    void touch(int card, bool pressed, uint32_t now) {
        Point point{card,0,pressed,false};
#if FASTBEE_ENABLE_AUDIO
        @ROUTE@
        @RELEASE@
        else ++forwarded;
    }
};
int main(){
    Route stopping;
    stopping.renderer.stoppable=true;
    stopping.touch(0,true,40);
    stopping.renderer.stoppable=false;
    stopping.touch(0,true,85);
    stopping.touch(1,false,130);
    assert(stopping.localAudio.stops==1 && !stopping.localAudio.attempts && !stopping.forwarded);
    Route r;
    r.localAudio.ready=false;
    r.touch(0,true,100);
    assert(r.handsNotice && r.forceRender && !r.voiceTurnRevision && !r.micButton.down());
    assert(r.voiceTouchDown && r.gesture.suppressUntilRelease && !r.localAudio.starts && !r.localAudio.polls);
    // Becoming ready or receiving a motor ticket cannot reuse this contact.
    r.localAudio.ready=true;
    r.touch(0,true,120);
    r.renderer.ticket=r.displayedTicket=r.localAudio.ticket=42;
    r.touch(0,true,150);
    r.touch(1,false,220);
    assert(!r.voiceTouchDown && !r.gesture.suppressUntilRelease && !r.forwarded && !r.executed && r.localAudio.attempts==1);
    assert(r.localAudio.ticket==42 && !r.localAudio.accepted && !r.localAudio.rejected);
    r.renderer.ticket=r.displayedTicket=r.localAudio.ticket=0;
    r.touch(0,true,240);
    assert(!r.handsNotice && r.micButton.down() && r.localAudio.starts==1 && r.localAudio.polls==1);
    assert(r.voiceTurnRevision==5 && r.voiceTurnPage==1);
    r.touch(0,false,420);
    assert(r.localAudio.finishes==1);
    // Tapping to cancel a follow-up cannot also start a manual capture or operate a motor.
    r.renderer.listening=true;
    r.touch(0,true,440);
    assert(r.gesture.suppressUntilRelease && r.handsNotice);
    r.renderer.listening=false;
    r.touch(0,true,470);
    r.touch(1,false,540);
    assert(!r.forwarded && !r.executed && r.localAudio.attempts==2);
    r.renderer.ticket=r.localAudio.ticket=50;
    r.touch(0,true,570); // Prompt has not reached the display yet.
    r.displayedTicket=50;
    r.touch(0,false,650);
    assert(!r.executed && r.localAudio.ticket==50 && !r.forwarded);
    r.touch(0,true,670);
    r.touch(0,false,750);
    assert(r.executed==1 && r.localAudio.accepted==1 && r.localAudio.attempts==2);
    for(unsigned scenario=0;scenario<8;++scenario) {
        Route x;
        x.renderer.choice=3;
        x.touch(0,true,10); x.touch(0,false,70);
        assert(x.handsRevision && !x.localAudio.enables);
        x.handsDisplayed=scenario!=1;
        x.renderer.choice=2;
        const unsigned start=scenario==2 ? 110 : scenario==3 ? 16000 : 600;
        x.touch(0,true,start);
        x.handsDisplayed=true;
        if(scenario==6) x.layout.revision++;
        if(scenario==7) x.state.refreshRequested.store(true);
        const unsigned duration=scenario==0 ? 200 : scenario==4 ? 5500 : 2100;
        if(scenario!=5) for(unsigned dt=100; dt<duration; dt+=100) x.touch(0,true,start+dt);
        x.touch(0,false,start+duration);
        assert(!x.localAudio.enables && !x.localAudio.starts);
    }
    Route confirmed;
    confirmed.renderer.choice=3;
    confirmed.touch(0,true,10); confirmed.touch(0,false,70);
    confirmed.handsDisplayed=true;
    confirmed.renderer.choice=2;
    for(unsigned t=500;t<2500;t+=100) confirmed.touch(0,true,t);
    assert(!confirmed.localAudio.enables);
    confirmed.touch(0,false,2500);
    assert(confirmed.localAudio.enables==1 && confirmed.localAudio.wake.handsFree);
    confirmed.renderer.choice=4;
    confirmed.touch(0,true,2600); confirmed.touch(0,false,2710);
    assert(!confirmed.localAudio.wake.handsFree && !confirmed.localAudio.starts);
    Fake a;
    FastBee::Screen::LocalAudioButton b;
    auto arm=[&](){
        b.press(a,0,10);
        assert(!a.recording && b.update(a,0,true,20));
        assert(b.update(a,0,false,70) && a.permit);
    };
    b.press(a,0,10);
    assert(!b.update(a,-1,false,40) && !a.permit);
    arm();
    b.press(a,0,UINT32_MAX-100);
    assert(a.recording && b.update(a,0,true,12));
    assert(b.update(a,0,false,100) && a.finishes==1);
    b.press(a,0,150);
    assert(!a.replaying && !a.recording);
    b.update(a,0,false,200);
    assert(!a.permit);
    arm();
    b.press(a,0,250);
    assert(!b.update(a,1,true,300) && !a.permit && !a.recording);
    arm();
    b.press(a,0,300);
    assert(!b.update(a,0,false,900) && !a.permit);
    arm();
    b.press(a,0,300); b.reset(a);
    assert(!a.permit && !a.recording && !b.down() && a.finishes==1);
    assert(a.voiceCancels==0);
    arm();
    assert(b.pressVoice(a,1,500));
    assert(!b.pressVoice(a,1,510) && a.attempts==1);
    assert(!a.permit && a.recording && b.update(a,1,true,550));
    assert(!b.update(a,0,false,600) && a.voiceCancels==1 && !a.recording && a.finishes==1);
    b.pressVoice(a,1,700);
    assert(b.update(a,1,false,800) && a.finishes==2 && !a.permit);
    a.ready=false;
    assert(!b.pressVoice(a,1,805) && !b.down());
    assert(!b.update(a,-1,true,850) && a.voiceCancels==1 && a.replaying);
    b.pressVoice(a,1,855);
    b.reset(a);
    assert(a.voiceCancels==1 && a.replaying);
    b.press(a,0,1000); b.update(a,0,false,1100);
    assert(!a.permit);
    const auto captures=a.starts;
    b.pressChoice(a,1,1200,2);
    assert(!b.down() && !a.accepted);
    a.ticket=7;
    b.pressChoice(a,1,1200,2,6);
    assert(!b.down() && a.ticket==7);
    b.pressChoice(a,1,1200,2,7);
    assert(b.down() && b.update(a,1,true,1240,2) && !a.accepted);
    assert(b.update(a,1,false,1270,2) && !b.down() && a.accepted==1 && !a.ticket);
    assert(!b.update(a,1,false,1280,2) && a.accepted==1);
    a.ticket=8;
    b.pressChoice(a,1,1300,1);
    assert(b.update(a,1,false,1360,1) && a.rejected==1);
    // A side change, gutter crossing, page change or long contact always rejects.
    for(unsigned i=0;i<6;i++) {
        a.ticket=9+i;
        b.pressChoice(a,1,1400,2);
        if(i==0) assert(!b.update(a,1,false,1500,1));
        if(i==1) assert(!b.update(a,1,true,1440,0));
        if(i==2) assert(!b.update(a,2,false,1500,2));
        if(i==3) assert(!b.update(a,1,false,2000,2));
        if(i==4) assert(!b.update(a,1,false,1410,2));
        if(i==5) {
            assert(b.update(a,1,true,1900,2));
            assert(b.update(a,1,true,2400,2));
            assert(!b.update(a,1,false,2410,2));
        }
        assert(!a.ticket && !b.down() && a.rejected==i+2 && a.accepted==1);
    }
    a.ticket=22;
    b.pressChoice(a,1,2600,2);
    a.ticket=23;
    assert(!b.update(a,1,false,2700,2) && a.ticket==23);
    b.pressChoice(a,1,2700,2);
    b.reset(a);
    assert(!a.ticket && a.rejected==8);
    a.ticket=24;
    b.pressChoice(a,1,UINT32_MAX-40,2);
    assert(b.update(a,1,false,40,2) && a.accepted==2);
    assert(a.starts==captures && a.voiceCancels==1 && !a.permit);
}
""".replace("@GESTURE@", gesture).replace("@ROUTE@", route).replace("@RELEASE@", release), encoding="utf8")
            subprocess.run([cxx, "-std=c++17", "-Isrc", str(cpp), "-o", str(binary)],
                           check=True, cwd=ROOT, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)
