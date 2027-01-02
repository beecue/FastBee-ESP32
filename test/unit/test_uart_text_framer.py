"""Prepared UART text framing regressions; no serial access or rule execution."""
from pathlib import Path
import binascii
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HARNESS = r'''
#include "core/UartTextFramer.h"
#include <cassert>
#include <string>
#include <vector>
using F = FastBee::UartTextFramer<160>;
int main(int argc, char** argv) {
    assert(argc == 2); const std::string mode = argv[1];
    F frame; std::vector<std::string> emitted;
    unsigned tooLong = 0, invalid = 0;
    auto consume = [&](F::Result result) {
        if (result == F::Result::Ready) {
            emitted.emplace_back(frame.data(), frame.size()); frame.clear();
        }
        if (result == F::Result::TooLong) ++tooLong;
        if (result == F::Result::InvalidByte) ++invalid;
    };
    auto feed = [&](const std::string& text, uint32_t now) {
        for (unsigned char byte : text) consume(frame.push(byte, now));
    };
    if (mode == "crlf") {
        feed("a\r\nb\n\rc\r", 10);
        assert((emitted == std::vector<std::string>{"a", "b", "c"}));
    } else if (mode == "exact_capacity") {
        feed(std::string(160, 'x'), 10); assert(emitted.empty()); feed("\n", 20);
        assert(emitted.size() == 1 && emitted[0].size() == 160 && !tooLong);
    } else if (mode == "oversized_line") {
        feed(std::string(161, 'x') + "suffix\nOK\n", 10);
        assert(tooLong == 1 && (emitted == std::vector<std::string>{"OK"}));
    } else if (mode == "long_chunks") {
        for (unsigned i = 0; i < 100; ++i) feed(std::string(64, 'x'), i * 100);
        assert(tooLong == 1 && emitted.empty() && frame.discarding());
        feed("\nnew\n", 10001); assert(emitted.size() == 1 && emitted[0] == "new");
    } else if (mode == "nul") {
        feed(std::string("head\0tail\nOK\n", 13), 10);
        assert(invalid == 1 && emitted.size() == 1 && emitted[0] == "OK");
    } else if (mode == "idle_exact") {
        feed("hello", 100); consume(frame.idle(599)); assert(emitted.empty());
        consume(frame.idle(600)); consume(frame.idle(900));
        assert(emitted.size() == 1 && emitted[0] == "hello");
    } else if (mode == "idle_at_zero") {
        feed("hello", 0); consume(frame.idle(500)); assert(emitted.size() == 1);
    } else if (mode == "idle_wrap") {
        feed("hello", UINT32_MAX - 100); consume(frame.idle(398)); assert(emitted.empty());
        consume(frame.idle(399)); assert(emitted.size() == 1);
    } else if (mode == "overflow_idle") {
        feed(std::string(161, 'x'), 100); consume(frame.idle(600));
        assert(emitted.empty() && !frame.discarding());
        feed("OK\n", 601); assert(emitted.size() == 1 && emitted[0] == "OK");
    } else if (mode == "read_failure") {
        feed("old", 1); frame.discard(2); feed("tail\nOK\n", 3);
        assert(emitted.size() == 1 && emitted[0] == "OK");
    } else if (mode == "source_changed") {
        feed("old", 1); frame.discard(2); feed("new-partial", 3);
        consume(frame.idle(503)); assert(emitted.empty());
        feed("fresh\n", 504); assert(emitted.size() == 1 && emitted[0] == "fresh");
    } else if (mode == "utf8_bytes") {
        feed(std::string(157, 'x') + "\xe4\xb8\xad\n", 1);
        assert(emitted.size() == 1 && emitted[0].size() == 160);
        feed(std::string(158, 'x') + "\xe4\xb8\xad\n", 2);
        assert(emitted.size() == 1 && tooLong == 1);
    } else if (mode == "preserve_spaces") {
        feed("  text  \n", 1); assert(emitted.size() == 1 && emitted[0] == "  text  ");
    } else if (mode == "lora_line_limits") {
        // Synthetic L1 byte fixtures only. The generic framer has no 96-byte
        // telemetry limit, even when a 64-byte read crosses a line boundary.
        const std::string prefix = "v1,node1,batch1,7,";
        const std::string line = prefix + std::string(96 - prefix.size(), '1');
        const std::string over = line + " ";
        const std::string wire = line + "\r\n" + over + "\n";
        for (size_t i = 0; i < wire.size(); i += 64) feed(wire.substr(i, 64), i);
        assert(!tooLong && (emitted == std::vector<std::string>{line, over}));
        assert(emitted[1].size() == 97);  // trimming would conceal the excess
    } else if (mode == "lora_idle_fragment") {
        // A pause can split a single decimal reading into two Ready events.
        // Neither the result code nor the text proves a line terminator.
        const std::string partial = "v1,node1,batch1,8,23";
        feed(partial, 10);
        const auto timedOut = frame.idle(510);
        consume(timedOut);
        feed(".5\n" + partial, 520);
        const auto terminated = frame.push('\n', 530);
        consume(terminated);
        assert(timedOut == F::Result::Ready && timedOut == terminated);
        assert((emitted == std::vector<std::string>{partial, ".5", partial}));
    } else {
        assert(mode == "fragmented"); feed("hel", 1); feed("lo", 100); feed("\n", 200);
        assert(emitted.size() == 1 && emitted[0] == "hello");
    }
}
'''


class UartTextFramerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            raise RuntimeError('C++17 compiler required')
        cls.temp = tempfile.TemporaryDirectory(prefix='fastbee-uart-text-')
        cls.addClassCleanup(cls.temp.cleanup)
        source = Path(cls.temp.name) / 'main.cpp'
        source.write_text(HARNESS, encoding='utf-8')
        cls.binary = Path(cls.temp.name) / 'framer.exe'
        result = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
            '-I', str(ROOT/'include'), str(source), '-o', str(cls.binary)],
            capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    def check(self, mode):
        result = subprocess.run([str(self.binary), mode], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_scheduler_preserves_framing_and_publication_boundaries(self):
        text = (ROOT/'src/core/PeriphExecScheduler.cpp').read_text(encoding='utf-8')
        start = text.index('void PeriphExecScheduler::checkSerialEvents()')
        body = text[start:text.index('// ========== 数据上报', start)]
        self.assertNotIn('frame.substring', body)
        failed_read = body[body.index('if (!readOk) {'):body.index('if (len > 0) {')]
        self.assertIn('if (generation) Diag::record(Diag::ReadFailure);', failed_read)
        self.assertIn('rx.discard(now); continue;', failed_read)
        self.assertIn('source.configEpoch != epoch', body)
        self.assertIn('if (!len && FastBee::SensorConfigEpoch::current() == epoch', body)
        self.assertLess(body.index('RecursiveMutexGuard sourceGuard'), body.index('readOk = generation && pm.readData('))
        self.assertIn('source.receiveGeneration != generation', body)
        self.assertGreaterEqual(body.count('pm.getUartReceiveGeneration(id) != generation'), 2)
        self.assertIn('frame.length() != inputSize', body)
        self.assertLess(body.index('doc.overflowed()'), body.index('_manager->handlePollData('))
        self.assertIn('_serializeBuffer.length() != expected', body)
        self.assertNotIn('frame.c_str()', body)
        iterator = body[body.index('pm.forEachPeripheral('):body.index('\n    });')]
        self.assertNotIn('dispatchFrame(', iterator)
        self.assertNotIn('readData(', iterator)
        self.assertLess(body.index('Diag::record(Diag::DispatchAttempt)'),
                        body.index('_manager->handlePollData('))
        for event in ('StaleFrame', 'SourceChange', 'SerializationFailure',
                      'OversizedFrame', 'InvalidByteFrame'):
            self.assertIn('Diag::record(Diag::' + event + ')', body)


for _case in ('crlf', 'exact_capacity', 'oversized_line', 'long_chunks', 'nul', 'idle_exact',
              'idle_at_zero', 'idle_wrap', 'overflow_idle', 'read_failure', 'source_changed',
              'utf8_bytes', 'preserve_spaces', 'fragmented', 'lora_line_limits',
              'lora_idle_fragment'):
    setattr(UartTextFramerTests, 'test_'+_case, lambda self, case=_case: self.check(case))

class LoRaUartReplayTests(unittest.TestCase):
    """Run the actual isolated replay command. Python supplies an independent CRC."""

    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            raise RuntimeError('C++17 compiler required')
        cls.temp = tempfile.TemporaryDirectory(prefix='fastbee-lora-replay-')
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / 'replay.exe'
        result = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
            '-I', str(ROOT/'include'), str(ROOT/'scripts/lora/replay.cpp'), '-o', str(cls.binary)],
            capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    @staticmethod
    def line(payload='T1,7,42,0,2350'):
        data = payload.encode('ascii')
        return data + b'*%04X\n' % binascii.crc_hqx(data, 0xffff)

    def replay(self, *chunks, exit_code=None, **expected):
        args = [str(self.binary), '--bind', '7', '42']
        for index, chunk in enumerate(chunks):
            if isinstance(chunk, bytes):
                path = Path(self.temp.name) / f'chunk{index}.bin'
                path.write_bytes(chunk)
                args.append(str(path))
            else:
                args.append(str(chunk))
        run = subprocess.run(args, capture_output=True, text=True, timeout=10)
        if exit_code is None:
            exit_code = 0 if set(expected) == {'valid'} else 1
        self.assertEqual(run.returncode, exit_code, run)
        self.assertEqual(run.stderr, '')
        self.assertEqual(len(run.stdout.splitlines()), len(expected))
        actual = {k: int(n) for k, n in (row.split('=') for row in run.stdout.splitlines())}
        self.assertEqual(actual, expected)

    def test_public_capture_and_wrap(self):
        sample = ROOT / 'test/fixtures/lora/temperature-v1.txt'
        self.assertEqual(sample.read_bytes(), b''.join(self.line('T1,7,42,' + suffix)
                         for suffix in ('65535,2350', '0,-125', '1,0')))
        self.replay(sample, valid=3)

    def generate(self, *options, success=True):
        path = Path(self.temp.name) / (self._testMethodName + '.bin')
        run = subprocess.run([sys.executable, str(ROOT/'scripts/lora/generate.py'), str(path),
                              '--node', '7', '--batch', '42', *options],
                             capture_output=True, text=True, timeout=10)
        self.assertEqual(run.returncode, 0 if success else 2, run)
        if success:
            self.assertEqual(run.stdout, f'generated={len(path.read_bytes().splitlines())}\n')
        else:
            self.assertFalse(run.stdout)
        return path

    def test_generated_roundtrip_and_gaps(self):
        ref = self.generate('--first', '65535', '--temperature', '1', '--step', '-1')
        data = ref.read_bytes()
        frames = [self.line(f'T1,7,42,{(i - 1) % 65536},{1 - i}') for i in range(100)]
        self.assertEqual(data, b''.join(frames))
        self.replay('--expect', ref, data[:5], data[5:], valid=100, expected=100,
                    matched=100, missing=0, exit_code=0)
        self.replay('--expect', ref, b''.join(frames[1:51] + frames[52:-1]),
                    valid=97, expected=100, matched=97, missing=3)
        self.replay('--expect', ref, b'', expected=100, matched=0, missing=100)

    def test_exact_match_independent_of_order(self):
        ref = self.generate('--count', '3')
        a, b, c = ref.read_bytes().splitlines(keepends=True)
        self.replay('--expect', ref, a + c + c + b + a, valid=2, duplicate=1, outOfOrder=2,
                    expected=3, matched=3, missing=0, repeated=2)

    def test_mismatch_does_not_advance_sequence(self):
        ref = self.generate('--count', '3')
        self.replay('--expect', ref, self.line('T1,7,42,2,2350'), self.line('T1,7,42,3,2353'),
                    self.line('T1,7,43,2,2352'), self.line('T1,8,42,2,2352'), ref,
                    valid=3, mismatch=1, unexpected=1, unknownNode=1, wrongBatch=1,
                    expected=3, matched=3, missing=0)

    def test_interrupted_capture_and_recovery(self):
        ref = self.generate('--count', '6')
        a, b, c, d, e, f = ref.read_bytes().splitlines(keepends=True)
        self.replay('--expect', ref, a[:5], '--idle', 500, a[5:] + b[:4], '--loss', b[5:],
                    c.replace(b'2352', b'2353'), b'x' * 97 + d, e + f[:-1], timeout=1,
                    lostBytes=1, checksum=1, oversize=1, valid=1, truncated=1,
                    expected=6, matched=1, missing=5)

    def test_bad_reference_and_rebind_fail_closed(self):
        a = self.line()
        path = Path(self.temp.name) / 'invalid.bin'
        oversized = b''.join(self.line(f'T1,7,42,{i},2350') for i in range(4097))
        for ref in (b'', a[:-1], a.replace(b'2350', b'2250'), a + a, oversized,
                    a + self.line('T1,7,42,2,2352'), self.line('T1,7,43,0,2350'), a):
            path.write_bytes(ref)
            args = [str(self.binary), '--bind', '7', '42', '--expect', str(path), str(path)]
            if ref == a:
                args += ['--bind', '7', '43']
            run = subprocess.run(args, capture_output=True, timeout=10)
            self.assertEqual(run.returncode, 2)
            self.assertFalse(run.stdout)

    def test_sender_bounds_and_no_overwrite(self):
        for options in (('--node', '0'), ('--batch', '65536'), ('--first', '-1'),
                        ('--count', '0'), ('--count', '4097'), ('--temperature', '12500'),
                        ('--temperature', '-4500', '--step', '-1')):
            self.assertFalse(self.generate(*options, success=False).exists())
        ref = self.generate('--count', '4096', '--temperature', '-4500')
        before = ref.read_bytes()
        self.generate(success=False)
        self.assertEqual(ref.read_bytes(), before)
        self.replay('--expect', ref, ref, valid=4096, expected=4096, matched=4096, missing=0, exit_code=0)

    def test_fragmented_and_adjacent(self):
        line = self.line()
        self.replay(line[:1], '--idle', 499, line[1:8], line[8:] + self.line('T1,7,42,1,12500'),
                    self.line('T1,7,42,2,-4500'), valid=3)

    def test_idle_wrap_and_late_suffix(self):
        line = self.line()
        self.replay('--idle', 4294967290, line[:-1], '--idle', 499, '--idle', 1, '--idle', 500,
                    line, line, valid=1, timeout=1)
        self.replay(line[:-1], truncated=1)

    def test_invalid_byte_and_oversize(self):
        line = self.line()
        self.replay(b'x' * 96 + b'\n', b'x' * 97 + line, b'x' * 161 + line,
                    b'\x00' + line, b'\xff' + line, line[:-1] + b'\r\n', line,
                    format=1, oversize=2, invalidByte=3, valid=1)

    def test_damage_recovery(self):
        line = self.line()
        self.replay(line[:5], '--loss', '--idle', 500, line, line[1:],
                    line.replace(b'2350', b'2450'), line, valid=1, lostBytes=1, checksum=2)

    def test_canonical_fields_only(self):
        bad = ['T2,7,42,1,100', 'T1,07,42,1,100', 'T1,7,0,1,100', 'T1,7,42,65536,100',
               'T1,7,42,1,+5', 'T1,7,42,1,-0', 'T1,7,42,1,12501', 'T1,7,42,1,-4501',
               'T1,7,42,,23', 'T1,7,42,1,5*2', 'T1,7,42,1,23 ', ' T1,7,42,1,23']
        self.replay(b''.join(map(self.line, bad)) + self.line(), format=len(bad), valid=1)

    def test_wrong_source_and_rebinding(self):
        new = self.line('T1,7,43,0,2150')
        self.replay(self.line(), self.line('T1,8,42,1,2350'), new, self.line()[:4],
                    '--bind', 7, 43, new, self.line(), new,
                    valid=2, unknownNode=1, wrongBatch=2, truncated=1)
        self.replay(new, wrongBatch=1)
        self.replay(self.line(), '--bind', 7, 42, self.line(), valid=1, duplicate=1)

    def test_replay_and_ambiguous_delta(self):
        seqs = (10, 10, 9, 32778, 11)
        self.replay(b''.join(self.line(f'T1,7,42,{n},10') for n in seqs),
                    valid=2, duplicate=1, outOfOrder=2)

    def test_regular_file_and_binding_required(self):
        for node in ('0', '65536', '1'):
            path = self.temp.name if node == '1' else str(ROOT/'test/fixtures/lora/temperature-v1.txt')
            run = subprocess.run([str(self.binary), '--bind', node, '1', path],
                                 capture_output=True, timeout=10)
            self.assertEqual(run.returncode, 2)
            self.assertFalse(run.stdout)


if __name__ == '__main__':
    unittest.main()
