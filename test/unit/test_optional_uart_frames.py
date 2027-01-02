"""Offline custom frame and T1 replay. No serial, network or device access."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class OptionalUartFrames(unittest.TestCase):
    def run_codec(self, lora):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "C++17 compiler required")
        work = ROOT / "tmp"
        work.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, prefix="fastbee-frame-") as path:
            out = Path(path) / ("codec.exe" if os.name == "nt" else "codec")
            # Compile the actual guard in both images. A stale request must
            # fail before reaching ordinary bus or serial dispatch.
            web = (ROOT / "src/network/handlers/PeripheralReadRoutes.cpp").read_text("utf-8")
            end = web.index("    const bool localI2cSensor")
            start = web.rindex("#if FASTBEE_ENABLE_UART_FRAMES", 0, end)
            self.assertLess(end, web.index("pm.readData("))
            (Path(path) / "frame_read_guard.inc").write_text(web[start:end], encoding="utf-8")
            manager = (ROOT / "src/core/PeripheralManagerUART.cpp").read_text("utf-8")
            task = manager[manager.index("struct UartTaskView"):manager.index("bool frameHeadroom(")]
            (Path(path) / "frame_task.inc").write_text(task, encoding="utf-8")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DFASTBEE_ENABLE_UART_FRAMES=1", f"-DFASTBEE_ENABLE_LORA_UART={lora}",
                            f"-I{path}", "-Iinclude", "test/unit/cpp/optional_uart_frames.cpp", "-o", str(out)],
                           cwd=ROOT, timeout=60, check=True)
            subprocess.run([str(out)], cwd=ROOT, timeout=10, check=True)

    def test_binary_only(self):
        self.run_codec(0)

    def test_binary_and_lora(self):
        self.run_codec(1)

    def test_web_form_and_read_only(self):
        # Execute actual Web fragments using a local field model. No requests.
        script = r"""
const assert = require('node:assert/strict'), fs = require('node:fs');
const read = name => fs.readFileSync('web-src/modules/runtime/' + name + '.js', 'utf8');
const save = read('peripheral-save');
const part = save.split('/* ext:uartFrames:start */')[1].split('/* ext:uartFrames:end */')[0];
const collect = new Function('document', 'data', 'errEl', part + '\nreturn data;');
const fields = Object.entries({framePeriod:'4',frameHead:'165',frameLength:'4',frameLittle:'1',frameOffset:'2'})
    .map(([frameKey,value])=>({dataset:{frameKey},value,checkValidity:()=>true}));
let mode = '1';
const doc = {getElementById:()=>({value:mode}), querySelectorAll:()=>fields};
const app = {showInlineError:()=>{}};
const run = () => collect.call(app, doc, {baudRate:'9600',dataBits:'8'}, null);
assert.equal(run().frameHead, '165');
fields[4].value = '3';
assert.equal(run(), undefined);
mode = '0';
assert.equal(run().frameMode, undefined);
mode = '2';
fields.splice(1);
fields.push({dataset:{frameKey:'frameNode'},value:'7',checkValidity:()=>true},
            {dataset:{frameKey:'frameBatch'},value:'42',checkValidity:()=>true});
assert.equal(run().frameBatch,'42');
assert.equal(run().frameHead, undefined);
const io = read('peripheral-io');
const body = io.split('async sendPeripheralUart() {')[1].split('const session =')[0];
const guarded = new Function(body + '\nreturn "wouldSend";');
const state = {_periphIoConfig:{params:{frameMode:2}},_periphIoType:1,_periphIoId:'sample',
               isDeveloperModeEnabled:()=>true};
assert.equal(guarded.call(state),undefined);
const start = io.indexOf('const expected = this._periphIoConfig.params;');
const end = io.indexOf('const valid = f.quality', start);
assert(start >= 0 && end > start);
const bind = new Function('f', io.slice(start,end) + '\nreturn true;');
state._periphIoConfig.params = {frameMode:2,framePeriod:3,frameNode:7,frameBatch:43};
const current = {...state._periphIoConfig.params,id:'sample',cacheOnly:true,quality:'good'};
assert.equal(bind.call(state,current),true);
for (const stale of [{frameNode:9},{frameBatch:42},{framePeriod:1},{frameMode:1},{id:'old'},{cacheOnly:false}])
    assert.throws(() => bind.call(state,{...current,...stale}));
state._periphIoConfig.params = {frameMode:1,framePeriod:3,frameLength:2,frameOffset:0};
assert.throws(() => bind.call(state,{...current,...state._periphIoConfig.params,frameOffset:1}));
state._periphIoConfig.params = {};
assert.equal(guarded.call(state),'wouldSend');
"""
        subprocess.run(["node", "-e", script], cwd=ROOT, check=True, timeout=20)

    def test_ownership_guards(self):
        def read(path):
            return (ROOT / "src" / path).read_text("utf-8")
        io = read("core/PeripheralManagerIo.cpp")
        self.assertEqual(io.count("if (config->params.uart.frame.mode)"), 2)
        poll = read("core/PeriphExecScheduler.cpp")
        text = poll[poll.index("void PeriphExecScheduler::checkSerialEvents()"):]
        self.assertLess(text.index("config.params.uart.frame.mode"), text.index("hasDataSourceRule"))
        web = read("network/handlers/PeripheralReadRoutes.cpp")
        cache = web[web.index("FastBee::UartFrames::Sample"):web.index("uint8_t buffer[UART_API_MAX_BYTES]")]
        self.assertIn("pm.readUartFrame(", cache)
        self.assertNotIn("pm.readData(", cache)
        self.assertIn("UART_FRAME_RAW_TX_DENIED", read("network/handlers/PeripheralRouteHandler.cpp"))
        self.assertIn("UART_FRAME_TX_DENIED", read("core/PeriphExecUart.cpp"))
        manager = read("core/PeripheralManagerUART.cpp")
        self.assertLess(manager.index("frameHeadroom(required)"), manager.index("serial->begin("))
        self.assertLess(manager.index("UartTaskView::allocated(*serial)"), manager.index("uartFrameReceiver.begin("))
        self.assertIn("uartFrameBatches.consume(", manager)
        self.assertIn("if (!frameBinding || lastEnableError.isEmpty())", read("core/PeripheralManager.cpp"))
        for method in ["pollUartFrameReceiver", "readUartFrame", "sendUartFrame"]:
            block = manager.split("PeripheralManager::" + method + "(", 1)[1].split("\n}", 1)[0]
            self.assertIn("!frameHeadroom()", block)
        storage = read("core/PeripheralManagerPersistence.cpp")
        self.assertIn("uartFrameBatches.remember(", storage)
        self.assertIn("UartFrames::importAllowed(peripherals, candidates", storage)
        for src in ["systems/ConfigMigrationValidation.cpp", "core/ManagedConfigApplyService.cpp"]:
            self.assertIn('"uartFrames"', read(src))
            self.assertIn('"loraUart"', read(src))


if __name__ == "__main__":
    unittest.main()
