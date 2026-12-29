"""C0 metadata-only quality windows. No hardware, Wi-Fi traffic or CSI recording."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
HARNESS = r'''
#include "WifiCsiSession.h"
#include <cassert>
#include <cstring>
#include <initializer_list>
#include <type_traits>

using Probe = FastBee::Lab::WifiCsiQualityProbe;
static_assert(sizeof(Probe) <= 48 && sizeof(Probe::Summary) <= 24);
static_assert(std::is_trivially_copyable<Probe>::value);

struct Source {
    bool failAttach = false, failDisable = false, failDetach = false, busy = false;
    unsigned attaches = 0, disables = 0, detaches = 0, releases = 0;
    uint32_t generation = 0;
    bool attach(uint32_t id) {
        assert(attaches == releases && id && id != generation);
        generation = id;
        ++attaches;
        return !failAttach;
    }
    bool disable() { ++disables; return !failDisable; }
    bool detach() { assert(disables && !failDisable); ++detaches; return !failDetach; }
    bool drained() { assert(detaches && !failDetach); return !busy; }
    void release() { assert(!busy && releases < attaches); ++releases; }
};

int main(int argc, char** argv) {
    assert(argc == 2);
    Probe probe;
    Probe::Summary result{};
    // 128 字节和所有门槛仅为离线夹具参数。
    constexpr uint32_t start = UINT32_MAX - 3000;
    if (!std::strncmp(argv[1], "session_", 8)) {
        using Session = FastBee::Lab::WifiCsiSession<Source>;
        Source source;
        Session session(source);
        Session::Admission ok{true, true, true, true};
        bool confirm = false;
        auto startSession = [&] {
            confirm = true;
            const bool began = session.start(start, 128, ok, confirm);
            assert(!confirm);
            return began;
        };
        if (!std::strcmp(argv[1], "session_admission")) {
            assert(!session.start(start, 128, ok, confirm));
            for (bool* field : {&ok.authenticatedLocal, &ok.foreground,
                                &ok.sameOwnedStation, &ok.resourcesAvailable}) {
                *field = false;
                assert(!startSession());
                *field = true;
                assert(!session.start(start, 128, ok, confirm));
            }
            assert(!source.attaches);
            source.failAttach = true;
            assert(!startSession() && source.releases == 1);
        } else if (!std::strcmp(argv[1], "session_deadline")) {
            assert(startSession() && !startSession());
            assert(!session.poll(start + 9999, ok, result));
            assert(session.poll(start + 10000, ok, result));
            assert(!result.valid && result.maxGapMs == 10000 && source.releases == 1);
            assert(!session.poll(start + 10001, ok, result) && !result.maxGapMs);
        } else if (!std::strcmp(argv[1], "session_revoke")) {
            for (bool* field : {&ok.authenticatedLocal, &ok.foreground,
                                &ok.sameOwnedStation, &ok.resourcesAvailable}) {
                assert(startSession());
                session.observe(source.generation, start + 1, start, 128, true, false);
                *field = false;
                assert(!session.poll(start + 10000, ok, result));
                assert(!result.valid && session.idle());
                *field = true;
            }
            assert(source.releases == 4);
        } else if (!std::strcmp(argv[1], "session_cleanup")) {
            assert(startSession());
            uint32_t old = source.generation;
            session.observe(old, start, start, 128, true, true);
            source.failDisable = true;
            assert(!session.poll(start + 10000, ok, result) && !result.valid);
            assert(!source.detaches && !session.idle() && !startSession());
            source.failDisable = false;
            source.failDetach = true;
            assert(!session.stop() && !source.releases && !startSession());
            source.failDetach = false;
            source.busy = true;
            assert(!session.stop() && !session.idle());
            assert(!session.stop() && !source.releases && !startSession());
            source.busy = false;
            assert(session.stop() && session.stop() && session.idle());
            assert(source.disables == 2 && source.detaches == 2 && source.releases == 1);
            assert(startSession());
            session.observe(old, start, start, 128, true, true);
            session.drop(old, start, 2);
            session.observe(source.generation, start, start, 128, true, false);
            assert(session.poll(start + 10000, ok, result));
            assert(result.valid == 1 && !result.invalidPrefix && !result.dropped);
        } else return 1;
        assert(session.idle() && source.attaches == source.releases);
        return 0;
    }
    assert(!probe.begin(start, 128, false));
    assert(!probe.begin(start, 4, true));
    assert(!probe.begin(start, 127, true));
    const uint32_t id = probe.begin(start, 128, true);
    assert(id && !probe.begin(start + 50, 128, true));
    if (!std::strcmp(argv[1], "steady")) {
        for (uint32_t i = 0; i < 10; ++i) {
            const uint32_t t = start + i * 1000 + 500;
            probe.observe(id, t + 20, t, 128, true, i == 2);
        }
        assert(!probe.finish(start + 9999, result));
        probe.observe(id, start + 10000, start + 9900, 128, true, false);
        probe.drop(id, start + 10000, 10);
        assert(probe.finish(start + 10000, result));
        assert(result.valid == 10 && result.invalidPrefix == 1);
        assert(result.maxGapMs == 1000 && result.maxDelayMs == 20);
        assert(result.meets(10, 1000, 20) && !result.meets(10, 1000, 19));
        assert(!result.meets(11, 1000, 20) && !result.meets(0, 1000, 20));
        assert(!probe.finish(start + 10001, result) && !result.valid);
    } else if (!std::strcmp(argv[1], "quiet")) {
        assert(probe.finish(start + 12000, result));
        assert(!result.valid && result.maxGapMs == Probe::WindowMs);
        assert(!result.meets(1, 10000, 100));
    } else if (!std::strcmp(argv[1], "burst")) {
        for (uint32_t t = start + 50; t < start + 60; ++t)
            probe.observe(id, t, t, 128, true, false);
        assert(probe.finish(start + 10000, result));
        assert(result.valid == 10 && result.maxGapMs == 9941);
        assert(!result.meets(10, 1000, 20));
    } else if (!std::strcmp(argv[1], "invalid")) {
        probe.observe(id, start, start - 1, 128, true, false);
        probe.observe(id, start, start + 1, 128, true, false);
        probe.observe(id, start, start, 128, false, false);
        probe.observe(id, start, start, 126, true, false);
        probe.observe(id, start + 8000, start + 7900, 128, true, false);
        probe.observe(id, start + 8010, start + 4000, 128, true, false);
        assert(probe.finish(start + 10000, result));
        assert(result.invalid == 5 && result.valid == 1 && result.maxGapMs == 7900);
        assert(!result.meets(1, 10000, 100));
    } else if (!std::strcmp(argv[1], "loss")) {
        probe.drop(id, start, UINT32_MAX);
        probe.drop(id, start + 1, 1);
        probe.observe(id, start + 50, start + 50, 128, true, false);
        assert(probe.finish(start + 10000, result));
        assert(result.dropped == UINT32_MAX && !result.meets(1, 10000, 100));
    } else if (!std::strcmp(argv[1], "stop")) {
        probe.observe(id, start + 1, start, 128, true, true);
        probe.drop(id, start + 2, 3);
        probe.stop();
        probe.stop();
        assert(!probe.finish(start + 10000, result));
        const uint32_t next = probe.begin(10000, 128, true);
        assert(next && next != id);
        probe.observe(id, 10001, 10001, 128, true, false);
        probe.drop(id, 10001, 7);
        probe.observe(next, 15000, 15000, 128, true, false);
        assert(probe.finish(20000, result));
        assert(result.valid == 1 && !result.invalidPrefix && !result.dropped);
        assert(result.maxGapMs == 5000 && !result.maxDelayMs);
    } else return 1;
}
'''


class CsiQualityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            raise RuntimeError('C++17 compiler required')
        (ROOT / 'tmp').mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(dir=ROOT / 'tmp', prefix='wifi-csi-')
        cls.addClassCleanup(folder.cleanup)
        source = Path(folder.name) / 'main.cpp'
        cls.binary = source.with_suffix('.exe')
        source.write_text(HARNESS, encoding='utf-8')
        subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-I', str(ROOT / 'test/helpers'), str(source), '-o', str(cls.binary)],
                       check=True, timeout=60)

    def check(self, scenario):
        subprocess.run([str(self.binary), scenario], check=True, timeout=10)


for case in ('steady', 'quiet', 'burst', 'invalid', 'loss', 'stop',
             'session_admission', 'session_deadline', 'session_revoke', 'session_cleanup'):
    setattr(CsiQualityTests, 'test_' + case, lambda self, name=case: self.check(name))
