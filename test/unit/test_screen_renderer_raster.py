"""Compare the real renderer/U8g2 pixels across stripes and unculled code.

Only hardware allocation/display and wall time are substituted. Snapshot,
geometry, cache, palette, glyph, primitive and widget code come from production.
"""
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import sys
import unittest
from test.unit.screen_panel_fixture import scene_types


ROOT = Path(__file__).resolve().parents[2]
U8G2_FILES = ("u8g2_font.c", "u8g2_fonts.c", "u8g2_setup.c", "u8g2_hvline.c", "u8g2_intersection.c",
              "u8g2_ll_hvline.c", "u8g2_kerning.c", "u8x8_8x8.c")


def build_lvgl(directory, archive, env):
    # Same archive verification and source selection as the firmware builds.
    # A private build prevents stale object files from satisfying the check.
    sys.path.insert(0, str(ROOT / "scripts/idf"))
    try:
        import lvgl_desktop
    finally:
        sys.path.pop(0)
    lvgl_desktop.stage(Path(archive), directory / "lvgl")
    build = directory / "desktop"
    for args in (["-S", ROOT / "scripts/screen-probe", "-B", build, "-G", "Ninja",
                  "-DFASTBEE_DESKTOP=ON", f"-DDEPS={directory.as_posix()}"],
                 ["--build", build, "--target", "desktop", "--parallel", "4"]):
        result = subprocess.run(["cmake", *args], env=env, cwd=directory, timeout=360,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, encoding="utf8", errors="replace")
        if result.returncode:
            raise AssertionError(result.stdout[-4000:])
    return directory


def renderer_toolchain():
    candidates = [Path(os.environ.get("FASTBEE_U8G2_CLIB", "missing")),
                  ROOT / ".pio/libdeps/esp32s3-F16R8/U8g2/src/clib",
                  ROOT / ".pio/libdeps/native/U8g2/src/clib",
                  ROOT / "fastbee-u8g2-fallback/.pio/libdeps/esp32s3-F16R8/U8g2/src/clib"]
    library = next((p.resolve() for p in candidates if (p / "u8g2.h").exists()), None)
    compiler = shutil.which("g++")
    fallback = Path("D:/msys64/ucrt64/bin/g++.exe")
    if not compiler and fallback.exists():
        compiler = str(fallback)
    return compiler, library


def save_rgb_png(path, width, height, rgb):
    import struct
    import zlib

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data)))

    stride = width * 3
    rows = b"".join(b"\0" + rgb[i:i + stride] for i in range(0, len(rgb), stride))
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class JcScreenLayoutTests(unittest.TestCase):
    def exercise_layout(self, raster, v3=False, voice=False):
        compiler, library = renderer_toolchain()
        if raster and not library:
            self.skipTest("JC raster requires U8g2 or FASTBEE_U8G2_CLIB")
        self.assertIsNotNone(compiler, "g++ required for native screen tests")
        (ROOT / "tmp").mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="fastbee-jc-layout-", dir=ROOT / "tmp")
        self.addCleanup(temporary.cleanup)
        work = Path(temporary.name)
        sample = ROOT / "docs/examples/pending/jc1060p470c/screen-layout.json"
        shutil.copyfile(sample, work / "layout.json")
        json_header = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        env = dict(os.environ)
        env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH", "")
        binary = work / ("panel.exe" if os.name == "nt" else "panel")
        args = [compiler, "-std=c++17", "-DUNIT_TEST", "-DCONFIG_IDF_TARGET_ESP32P4=1",
                "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                *[f"-I{p}" for p in (work, ROOT / "test/mocks", ROOT / "test/helpers", ROOT / "include",
                                     ROOT / "src", json_header.parent)],
                str(ROOT / "test/unit/cpp/screen_jc_layout_harness.cpp"), "-o", str(binary)]
        if v3:
            args.extend(["-DFASTBEE_JC_V3_APP=1", "-DFASTBEE_ENABLE_AUDIO=1"])
            (work / "core").mkdir()
            if voice:
                args.append("-DFASTBEE_ENABLE_VOICE_CHAT=1")
                source = (ROOT / "include/core/AudioService.h").read_text(encoding="utf8")
                start = source.index("enum class VoicePhase")
                (work / "core/voice_phase.inc").write_text(source[start:source.index("};", start) + 2],
                                                            encoding="utf8")
                (work / "core/RuntimeFeatureManager.h").write_text("""#pragma once
namespace FastBee {
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager manager; return manager; }
    bool shouldEnable(const char*) const { return false; }
};
}
""", encoding="utf8")
            (work / "core/AudioService.h").write_text("""#pragma once
#include "camera/boards/JcStill.h"
#include <cstdio>
#include <cstring>
namespace FastBee {
struct AudioService {
    static AudioService& instance() { static AudioService service; return service; }
    bool enabled() const { return true; }
    bool acceptsTones() const { return true; }
    unsigned volume() const { return 50; }
#if FASTBEE_ENABLE_VOICE_CHAT
#include "voice_phase.inc"
    VoicePhase phase = VoicePhase::Disabled;
    VoicePhase voicePresentation(char* out, size_t size, uint32_t* remaining, bool* only,
                                 uint32_t* ticket, size_t, size_t* total) const {
        const bool answer = phase == VoicePhase::Speaking || phase == VoicePhase::Ready;
        std::snprintf(out, size, "%s", answer ? "当前音量百分之五十" : "");
        *remaining = phase == VoicePhase::Recording ? 3500 : 0;
        *only = false;
        *ticket = 0;
        *total = std::strlen(out);
        return phase;
    }
#endif
};
namespace Camera::JcStill {
static Button mainButton = Button::Capture, altButton = Button::Monitor;
static uint16_t monitorFrame[previewWidth * previewHeight];
Button primary() { return mainButton; }
Button secondary() { return altButton; }
const char* caption() {
    if (mainButton == Button::Unshare) return "局域网共享 51 秒";
    if (mainButton == Button::Share) return "本机监控 51 秒";
    return "拍照与监控";
}
const uint16_t* pixels() {
    static const uint16_t sample[width * height] = {0xFFFF};
    if (altButton == Button::Stop) return monitorFrame;
    return mainButton == Button::Retake ? sample : nullptr;
}
}
}
""", encoding="utf8")
        if raster:
            # StripeRenderer only uses U8g2's C glyph functions.
            (work / "U8g2lib.h").write_text("#pragma once\n#include <u8g2.h>\n", encoding="utf-8")
            args.extend(["-O2", "-DFASTBEE_TEST_JC_RASTER", "-DU8G2_USE_LARGE_FONTS", f"-I{library}",
                         *[str(library / name) for name in U8G2_FILES]])
        for command in (args, [str(binary), "save"], [str(binary), "boot"]):
            result = subprocess.run(command, cwd=work, env=env, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=180 if command is args else 20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("JC revision=2 pages=5 cards=20", result.stdout)
        draft = json.loads((work / "starter.json").read_text(encoding="utf-8"))
        pages = ["desk", "health", "display"] + (["media"] if v3 else [])
        self.assertEqual(draft["settings"]["bottomNavPageIds"], ["apps", *pages] if v3 else pages)
        self.assertEqual(draft["pages"][2]["cards"][3]["visualType"], "switch")
        self.assertEqual(draft["pages"][2]["cards"][3]["systemActionId"], "sleep-time")
        if voice:
            self.assertEqual([p["id"] for p in draft["pages"]], [*pages, "apps", "voice"])
            self.assertEqual(draft["pages"][4]["cards"][4]["pageId"], "voice")
            self.assertEqual(draft["pages"][5]["cards"][0]["systemActionId"], "voice-chat")
            if raster:
                self.check_starter_frames(work, [*pages, "apps", "voice"], v3=True)
            return work
        if v3:
            # Recreate the original four-page starter, then use the real Web
            # editor to add its new home. Both layouts remain supported.
            script = r"""
const fs = require('node:fs'), vm = require('node:vm');
const box = {AppState:{}, structuredClone, atob, btoa};
vm.runInNewContext(fs.readFileSync(process.argv[1], 'utf8'), box);
const h = box.AppState._screenPanelModelHelpers;
const geometry = fs.readFileSync(process.argv[1].replace('-model.js','-geometry.js'), 'utf8');
vm.runInNewContext(geometry.replace('var methods = {', 'h.decode = decodePhoto; var methods = {'), box);
const style = fs.readFileSync(process.argv[1].replace('-model.js','-style.js'), 'utf8');
vm.runInNewContext(style.replace('const methods = {', 'h.encode = encodePhoto; const methods = {'), box);
const check = require('node:assert/strict');
// Check the size and enabled state the page actually offers. Stub only the DOM
// and layout length, leaving the picker and its reference overhead in production code.
const draft = h.defaultConfig(), home = draft.pages[0];
let picker;
box.Option = class { constructor(text, value) { this.text = text; this.value = value; } };
let options;
const element = () => ({
    lastChild: {}, querySelector: () => ({}), querySelectorAll: () => [],
    setAttribute() {}, add(option) { options.push(option); },
    insertAdjacentHTML() {}, appendChild() {}, prepend(label) { picker = label; }
});
box.document = { createElement: element };
for (const [cap,left,size] of [
    [180,12480,'180×104'], [180,12479,'144×88'], [144,8448,'144×88'], [144,8447,'120×72'],
    [120,5760,'120×72'], [120,5759,null], [undefined,6144,'48×32'], [undefined,6143,null],
    [120,20000,'120×72']
]) {
    picker = null;
    options = [];
    h.layoutBytes = () => 20480 - 30 - left;
    box.AppState._spEnsureModel = () => ({
        config: draft, capabilities: { photo: true, pixelArt: true, photoWidth: cap }
    });
    box.AppState._spStyle(element(), 'page', home, home, element);
    check.deepEqual(options.map(o => o.value), ['', ...Object.keys(h.designCatalog.swatches)]);
    check.ok(options.every(o => o.text));
    check.ok(picker.innerHTML.includes('id="sp-photo"'));
    check.ok(picker.innerHTML.includes(size ? 'PNG 转 ' + size : '空间不足'), picker.innerHTML);
    check.equal(picker.lastChild.disabled, !size);
}
for (const [width, height, length] of h.photoSizes.slice(0,3)) {
    const data = new Uint8ClampedArray(width * height * 4);
    const image = {width, height, data};
    for(let y=0; y<height; y++) for(let x=0; x<width; x++) {
        const u=x/width, v=y/height, i=(y*width+x)*4;
        const glow = Math.max(0,1-2*Math.hypot(u-.75,v-.27));
        const ridge = .68 + .10*Math.sin(9*u) + .035*Math.cos(31*u);
        data.set(v > ridge ? [12, 38+v*32, 84+u*50, 255] :
            [36+108*glow,42+125*v+86*glow,130+90*u,255], i);
    }
    const encoded = h.encode(image);
    if (encoded.length !== length || !h.validPhoto(encoded,width) || h.validPhoto(encoded,width-1))
        throw Error('wrong profile');
    fs.writeFileSync('hd'+width, encoded);
    data.fill(0);
    h.decode(image,encoded);
    fs.writeFileSync('hd'+width+'.raw',data);
    // A brightness-only compressor collapses these neighboring red and blue samples.
    data.fill(0);
    data.set([255,0,0,255,0,0,255,255]);
    h.decode(image,h.encode(image));
    check.deepEqual(Array.from(data.slice(0,8)),[144,0,0,255,0,0,144,255]);
}
const config = h.normalizeConfig(JSON.parse(fs.readFileSync('starter.json', 'utf8')));
const launcher = config.pages.pop();
check.equal(launcher.id, 'apps');
check.equal(config.settings.bottomNavPageIds.shift(), 'apps');
config.settings.homePageId = 'desk';
const page = h.buildPageTemplate('desktop', config, [], config.pages[0].canvas, 0, 'apps');
h.layoutTemplatePage(page, config, {_spReferenceSize:p => p.canvas});
const links = p => Array.from(p.cards, c => [c.title, c.targetPageId, c.iconId, c.rect.x, c.rect.y, c.rect.w, c.rect.h]);
check.deepEqual(links(launcher), links(page));
config.pages.push(page);
config.settings.homePageId = page.id;
config.settings.bottomNavPageIds.unshift(page.id);
fs.writeFileSync('desktop.json', JSON.stringify(h.sanitizeConfig(config)));
// A later edit after reloading must not bind by label, page position or icon.
const edited = h.normalizeConfig(JSON.parse(fs.readFileSync('desktop.json', 'utf8')));
const desk = edited.pages[4];
desk.background.presetId = 'lake';
edited.settings.background.presetId = 'geometry';
[edited.pages[1], edited.pages[3]] = [edited.pages[3], edited.pages[1]];
Object.assign(desk.cards[0], { title:'查看详情', targetPageId:'media', iconId:'app-clock',
                              rect:{ x:16, y:32, w:176, h:144 } });
Object.assign(desk.cards[1], { title:'查看详情', targetPageId:'display' });
fs.writeFileSync('edited.json', JSON.stringify(h.sanitizeConfig(edited)));
"""
            model = ROOT / "web-src/modules/runtime/screen-panel-model.js"
            for command in (["node", "-e", script, str(model)], [str(binary), "desktop-save"],
                            [str(binary), "desktop-boot"]):
                result = subprocess.run(command, cwd=work, env=env, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=20)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("JC desktop revision=2 cards=21", result.stdout)
            for mode in ("photo-save", "photo-boot", "photo-corrupt",
                         "photo-hd-save", "photo-hd-boot", "photo-hd-corrupt"):
                check = subprocess.run([str(binary), mode], cwd=work, env=env, capture_output=True,
                                       text=True, encoding="utf8", errors="replace", timeout=20)
                self.assertEqual(check.returncode, 0, mode + ": " + check.stdout + check.stderr)
            for mode in ("edited-save", "edited-boot"):
                result = subprocess.run([str(binary), mode], cwd=work, env=env, capture_output=True,
                                        text=True, encoding="utf8", errors="replace", timeout=20)
                self.assertEqual(result.returncode, 0, mode + ": " + result.stdout + result.stderr)
            self.assertIn("edited revision=3", result.stdout)
            saved = json.loads((work / "edited-envelope.json").read_text(encoding="utf8"))
            self.assertEqual(saved["revision"], 3)
            # Compare the saved business pages, including control bindings and confirmations,
            # by logical id. Reordering is allowed, incidental edits are not.
            original = json.loads((work / "desktop-envelope.json").read_text(encoding="utf8"))
            business = lambda data: {p["id"]: p for p in data["config"]["pages"] if p["id"] != "apps"}
            self.assertEqual(business(saved), business(original))
            self.assertEqual(saved["config"]["settings"]["bottomNavPageIds"], ["apps", *pages])
            self.assertEqual(saved["config"]["settings"]["background"]["presetId"], "grid")
            self.assertEqual(saved["config"]["pages"][4]["background"]["presetId"], "lake")
            if raster:
                self.assertNotEqual((work / "edited.rgb").read_bytes(), (work / "apps.rgb").read_bytes())
            # Both mutations are legal layouts. Even if the reader agrees with
            # the writer, the original user intent must still be checked.
            original_edit = (work / "edited.json").read_text(encoding="utf8")
            for fault, code in (("target", 3), ("background", 4)):
                broken = json.loads(original_edit)
                desk = broken["pages"][4]
                if fault == "target":
                    desk["cards"][0]["pageId"] = "health"
                else:
                    desk["background"]["presetId"] = "dusk"
                (work / "edited.json").write_text(json.dumps(broken, ensure_ascii=False), encoding="utf8")
                for mode in ("edited-save", "edited-boot"):
                    check = subprocess.run([str(binary), mode], cwd=work, env=env, capture_output=True,
                                           text=True, encoding="utf8", errors="replace", timeout=20)
                    self.assertEqual(check.returncode, code if mode == "edited-boot" else 0,
                                     (fault, mode, check.stdout, check.stderr))
                self.assertIn(f"desktop {fault} mismatch", check.stderr)
            (work / "edited.json").write_text(original_edit, encoding="utf8")
            (work / "edited-envelope.json").write_text(json.dumps(saved, ensure_ascii=False), encoding="utf8")
        if raster:
            self.check_starter_frames(work, pages, v3)
        print(result.stdout.strip())
        return work

    def check_starter_frames(self, work, pages, v3):
        destination = os.environ.get("FASTBEE_JC_EVIDENCE")
        evidence = Path(destination) / ("v3" if v3 else ".") if destination else None
        if evidence:
            evidence.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(work / "starter.json", evidence / "starter.json")

        def frame(name):
            rgb = (work / (name + ".rgb")).read_bytes()
            self.assertEqual(len(rgb), 1024 * 600 * 3)
            if evidence:
                save_rgb_png(evidence / (name + "-host.png"), 1024, 600, rgb)
            return hashlib.sha256(rgb).digest()

        # The Web desktop and the built-in starter now have the same navigation.
        # Different pages and drag states must differ. Reloading the same
        # logical page through either path must preserve its entire frame.
        distinct = {name: frame(name) for name in pages}
        if v3 and "apps" not in pages:
            for name in ("apps", "photo", "photo-edit", "photo-hd", "photo-drag"):
                distinct[name] = frame(name)
            for name in pages:
                self.assertEqual(frame("apps-" + name), distinct[name], name)
            if evidence:
                shutil.copyfile(work / "desktop.json", evidence / "desktop.json")
        self.assertEqual(len(set(distinct.values())), len(distinct), distinct)

    def test_v3_four_page_layout(self):
        # Exercise persistence even on a minimal Native install without U8g2.
        have_font = renderer_toolchain()[1] is not None
        if os.environ.get("FASTBEE_LVGL_ARCHIVE"):
            self.assertTrue(have_font, "LVGL regression requires the actual U8g2 library")
        self.exercise_layout(raster=have_font, v3=True)

    def test_v3_voice_launcher_with_runtime_disabled(self):
        self.exercise_layout(raster=renderer_toolchain()[1] is not None, v3=True, voice=True)

    def test_validate_save_and_cold_boot(self):
        self.exercise_layout(raster=False)

    def test_five_pages_render_offline_after_cold_boot(self):
        work = self.exercise_layout(raster=True)
        evidence = os.environ.get("FASTBEE_JC_EVIDENCE")
        if evidence:
            Path(evidence).mkdir(parents=True, exist_ok=True)
        frames = set()
        for name in ("jc-home", "jc-monitor", "jc-camera", "jc-voice", "jc-settings"):
            rgb = (work / (name + ".rgb")).read_bytes()
            self.assertEqual(len(rgb), 1024 * 600 * 3)
            frames.add(rgb)
            if evidence:
                save_rgb_png(Path(evidence) / (name + "-host.png"), 1024, 600, rgb)
        self.assertEqual(len(frames), 5)


class ScreenRendererRasterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler, library = renderer_toolchain()
        if library is None or compiler is None:
            if os.environ.get("FASTBEE_LVGL_ARCHIVE"):
                raise AssertionError("LVGL regression requires g++ and the U8g2 library")
            raise unittest.SkipTest("Requires g++ and installed U8g2 (or FASTBEE_U8G2_CLIB)")

        renderer_header = (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf-8")
        renderer_impl = (ROOT / "src/screen/StripeRenderer.cpp").read_text(encoding="utf-8")
        header_span = renderer_header[renderer_header.index("constexpr uint16_t rgb565"):renderer_header.index("} // namespace Screen")].rstrip()
        # The harness provides its own global allocatePreferred; drop the moved
        # declaration so renderer calls still bind to the harness definition.
        header_span = re.sub(r"^void\* allocatePreferred\(size_t bytes\);\n", "", header_span, flags=re.M)
        production = (header_span + "\n"
                      + renderer_impl[renderer_impl.index("Palette paletteFor(const char* theme) {"):renderer_impl.index("void* allocatePreferred")])
        # Test visibility only: uint8_t config.bufferLines cannot represent a
        # 480-row reference. Its scratch storage is enlarged after real begin().
        production = production.replace("private:", "public:")
        guards = [
            r"if \(!intersectsRows\(std::min<int32_t>\(y0, y1\),\s*"
            r"std::max<int32_t>\(y0, y1\) \+ 1\)\) return;",
            r"if \(!intersectsRows\(static_cast<int32_t>\(centerY\) - radius,\s*"
            r"static_cast<int32_t>\(centerY\) \+ radius \+ 1\)\) return;",
            r"if \(rect.h >= 96 && !canvas.intersectsRows\(rect.y,\s*"
            r"static_cast<int32_t>\(rect.y\) \+ rect.h\)\) return;",
        ]
        reference = production
        for guard in guards:
            reference, count = re.subn(guard, "", reference)
            if count != 1:
                raise AssertionError("Expected exactly one production culling guard: " + guard)
        # Sensitivity check: dropping overflow from small legacy cards must be
        # caught, even when the same text remains visible in the full frame.
        mutant = production.replace("rect.h >= 96 && !canvas.intersectsRows",
                                    "rect.h >= 8 && !canvas.intersectsRows")
        if mutant == production:
            raise AssertionError("Card culling sensitivity mutation was not applied")
        manager = (ROOT / "include/core/ScreenPanelManager.h").read_text(encoding="utf-8")
        snapshots = scene_types(manager)
        audio = (ROOT / "include/core/AudioService.h").read_text(encoding="utf-8")
        phase = audio[audio.index("enum class VoicePhase"):audio.index("};", audio.index("enum class VoicePhase")) + 2]
        config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
        config = config[config.index("struct DisplayConfigParams"):config.index("// 外设配置结构体")]
        backend = (ROOT / "include/screen/ScreenBackend.h").read_text(encoding="utf-8")
        backend = backend[backend.index("struct DisplayCapabilities"):backend.index("class ITouchBackend")]
        sources = "\n".join(
            "#undef FASTBEE_SCREEN_WORKER_ISOLATION\n"
            "#define FASTBEE_SCREEN_WORKER_ISOLATION " + ("1" if name == "diagnostic" else "0") + "\n"
            "#undef FASTBEE_SCREEN_LARGE_FONT\n"
            "#define FASTBEE_SCREEN_LARGE_FONT " + ("1" if name == "largefont" else "0") + "\n"
            "#undef FASTBEE_BOARD_OSPTEK_4PRO\n"
            "#define FASTBEE_BOARD_OSPTEK_4PRO " + ("1" if name == "largefont" else "0") + "\n"
            "namespace " + name + " {\n"
            "uint32_t millis() { return screenTime; }\n"
            "time_t time(time_t* p) { return fixedTime(p); }\n"
            "tm* localtime_r(const time_t* p, tm* out) { return fixedLocaltime(p, out); }\n"
            + code + "\n}\n"
            for name, code in (("optimized", production), ("unculled", reference),
                               ("overculled", mutant), ("diagnostic", production), ("largefont", production)))
        harness = (HARNESS.replace("@CONFIG@", config).replace("@SNAPSHOTS@", snapshots)
                   .replace("@BACKEND@", backend).replace("@VOICE_PHASE@", phase).replace("@PRODUCTION@", sources))
        # Optional non-secret preview only. Pass a four-field sample, never a device backup.
        weather = json.loads(os.getenv("FASTBEE_SCREEN_WEATHER_JSON") or
                             '{"city":"北京","condition":"cloudy","description":"多云","temperature":18.5}')
        temp = weather["temperature"]
        if not isinstance(temp, (float, int)) or not math.isfinite(temp) or not -100 <= temp <= 100:
            raise ValueError("Invalid weather preview temperature")
        harness = harness.replace("@WEATHER_TEMP@", str(float(temp)))
        for key, limit in (("city", 48), ("condition", 24), ("description", 31)):
            value = weather[key]
            if not isinstance(value, str) or not value.isprintable() or not 0 < len(value.encode("utf-8")) <= limit:
                raise ValueError("Invalid weather preview " + key)
            harness = harness.replace("@WEATHER_" + key.upper() + "@", json.dumps(value, ensure_ascii=False))
        cls.temporary = tempfile.TemporaryDirectory(prefix="fastbee-renderer-raster-", dir=ROOT / "tmp")
        cls.addClassCleanup(cls.temporary.cleanup)
        directory = Path(cls.temporary.name)
        cpp = directory / "raster.cpp"
        cls.executable = directory / ("raster.exe" if os.name == "nt" else "raster")
        cpp.write_text(harness, encoding="utf-8")
        cls.environment = dict(os.environ)
        cls.environment["PATH"] = str(Path(compiler).parent) + os.pathsep + cls.environment.get("PATH", "")
        extra = []
        archive = os.environ.get("FASTBEE_LVGL_ARCHIVE")
        cached = os.environ.get("FASTBEE_LVGL_CACHE")
        if archive or cached:
            cache = build_lvgl(directory, archive, cls.environment) if archive else Path(cached).resolve()
            json_header = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
            (directory / "esp_heap_caps.h").write_text("""
#pragma once
#include <cstddef>
constexpr unsigned MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_INTERNAL = 2, MALLOC_CAP_8BIT = 4;
size_t heap_caps_get_free_size(unsigned);
size_t heap_caps_get_largest_free_block(unsigned);
void* heap_caps_malloc(size_t, unsigned);
void heap_caps_free(void*);
""", encoding="utf8")
            extra = ["-DFASTBEE_SCREEN_LVGL=1", "-DLV_KCONFIG_IGNORE", "-DCONFIG_IDF_TARGET_ESP32S3=1",
                     f"-I{directory}", f"-I{cache / 'lvgl'}", f"-I{ROOT / 'include/screen/lvgl'}",
                     f"-I{json_header.parent}", str(ROOT / "src/screen/LvglDesktop.cpp"),
                     str(cache / "desktop/libdesktop.a")]
        build = subprocess.run([
            compiler, "-std=c++17", "-O2", "-DU8G2_USE_LARGE_FONTS",
            "-DFASTBEE_SCREEN_WORKER_ISOLATION=0", "-ffunction-sections",
            "-fdata-sections", "-Wl,--gc-sections", f"-I{library}",
            f"-I{ROOT / 'include'}", *extra[:-2], f"-I{ROOT / 'test/mocks'}", str(cpp), *extra[-2:],
            *[str(library / name) for name in U8G2_FILES], "-o", str(cls.executable)
        ], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300,
            env=cls.environment)
        if build.returncode:
            raise AssertionError(build.stdout + build.stderr)

    def run_group(self, group):
        run = subprocess.run([str(self.executable), group], capture_output=True, text=True,
                             encoding="utf-8", errors="replace", timeout=60, env=self.environment)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn(group + " raster comparisons passed", run.stdout)
        if group == "lvgl-reentry":
            for size in ("480x480", "1024x600"):
                self.assertIn(size + " reentries=1000", run.stdout)
            print(run.stdout.strip())
        if group == "wallpaper-switch":
            for profile in ("S3-F8R8 480x480 120x72", "S3-F16R8 480x480 144x88", "P4 1024x600 180x104"):
                self.assertIn(profile + " switches=500", run.stdout)
            print(run.stdout.strip())

    def test_every_visual_small_cards_and_final_row(self):
        self.run_group("visuals")

    def test_weather_icons_and_confirmation_overlay(self):
        self.run_group("weather")

    def test_rotation_logical_sizes_and_partial_offscreen_cards(self):
        self.run_group("geometry")

    def test_primitive_clipping_preserves_bresenham_and_circle_pixels(self):
        self.run_group("primitives")

    def test_detects_culling_visible_small_card_overflow(self):
        self.run_group("sensitivity")

    def test_diagnostic_phase_labels_are_painted_and_reversible(self):
        self.run_group("labels")

    def test_canonical_high_contrast_and_grid_change_real_pixels(self):
        self.run_group("themes")

    def test_multi_source_bars_render_values_quality_and_update_times(self):
        self.run_group("bars")

    def test_refined_home_and_motor_composition(self):
        self.run_group("preview")

    def test_osptek_layout(self):
        self.run_group("osptek")
        directory = os.environ.get("FASTBEE_SCREEN_PREVIEW_DIR")
        if not directory:
            return
        names = [page + "-" + theme for page in ("overview", "voice", "motor", "home")
                 for theme in ("dark", "light", "high-contrast")]
        names.extend(("handsfree-dark", "listening-dark", "consent-dark", "confirmation-dark", "legacy-voice-dark",
                      "legacy-home-dark", "legacy-motor-dark", "waveshare-dark", "status-dark", "settings-dark",
                      "weather-loading-dark", "weather-offline-dark", "weather-stale-dark", "unbound-dark",
                      "brightness-min-dark", "brightness-70-dark", "palette-dark", "industrial-1024"))
        for name in names:
            path = Path(directory) / ("r24-" + name + ".ppm")
            width, height = (1024, 600) if name == "industrial-1024" else (480, 480)
            header = f"P6\n{width} {height}\n255\n".encode()
            frame = path.read_bytes()
            self.assertTrue(frame.startswith(header))
            rgb = frame[len(header):]
            self.assertEqual(len(rgb), width * height * 3)
            save_rgb_png(path.with_suffix(".png"), width, height, rgb)

    def test_navigation_menu_and_history_discontinuities(self):
        self.run_group("navigation-history")

    @unittest.skipUnless(os.environ.get("FASTBEE_LVGL_ARCHIVE") or os.environ.get("FASTBEE_LVGL_CACHE"),
                         "Run npm run test:screen-lvgl with the pinned archive")
    def test_lvgl_reentry_and_pool_recovery(self):
        self.run_group("lvgl-reentry")

    def test_landscape_gradients_and_stripe_edges(self):
        self.run_group("landscape")

    def test_wallpaper_switches_during_desktop_exit_and_reentry(self):
        self.run_group("wallpaper-switch")

    def test_desktop_icons_and_hit_areas(self):
        self.run_group("desktop")
        directory = os.environ.get("FASTBEE_SCREEN_PREVIEW_DIR")
        if directory:
            for name, width, height in [("320", 320, 240), ("480", 480, 480), ("800", 800, 480),
                                        ("1024", 1024, 600), ("480-four", 480, 480)]:
                for style in ("desktop", "lake"):
                    path = Path(directory) / f"{style}-{name}.rgb"
                    pixels = path.read_bytes()
                    self.assertEqual(len(pixels), width * height * 3)
                    save_rgb_png(path.with_suffix(".png"), width, height, pixels)
                    path.unlink()

    def test_real_control_targets_and_local_pressed_pixels(self):
        self.run_group("control-targets")

    def test_fault_indicator_renders_only_while_fault_active(self):
        self.run_group("faults")

    def test_truncated_text_marks_the_cut_with_an_ellipsis(self):
        self.run_group("ellipsis")

    def test_history_tap_selects_each_sample_and_y_axis_shows_unit_and_precision(self):
        self.run_group("history-select")

    def test_large_font_tiers_thresholds_and_stripe_compatibility(self):
        self.run_group("large-font")

    def test_voice_phases_wrapping_and_hold_area(self):
        self.run_group("voice")


HARNESS = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <type_traits>
#include <vector>
#include "screen/ScreenBacklight.h"
#include "screen/ScreenPixelFormat.h"
#include "core/RuntimeResourceSnapshot.h"
#include <Arduino.h>
#undef malloc
#undef free
#include <u8g2.h>
#define FASTBEE_SCREEN_DESKTOP_EDIT 1
#include "screen/ScreenPhoto.h"
#include "screen/DesktopEditor.h"
#include "screen/ScreenGeometry.h"
#include "screen/ScreenInteraction.h"
#include "screen/StripeChangeCache.h"
#include "screen/ScreenWorkerIsolation.h"
#include "screen/WeatherStatusText.h"
#include "screen/PanelStatusText.h"
#include "screen/ScreenThemeVocabulary.h"
#include "screen/LvglDesktop.h"
static uint32_t screenTime = 0;
using namespace FastBee::Screen;
using FastBee::BacklightResourceSnapshot;
using std::isfinite;

// The actual U8g2 glyph engine never needs these hardware callbacks.
extern "C" void u8x8_cad_vsendf(u8x8_t*, const char*, va_list) { std::abort(); }
extern "C" void u8x8_Setup(u8x8_t*, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb) { std::abort(); }
extern "C" uint8_t u8x8_d_null_cb(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_cad_empty(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_DrawTile(u8x8_t*, uint8_t, uint8_t, uint8_t, uint8_t*) { std::abort(); }

@CONFIG@
@SNAPSHOTS@
@BACKEND@

static bool clockSynchronized = true;
time_t fixedTime(time_t* result) {
    const time_t value = clockSynchronized ? 1790000000 : 0;
    if (result) *result = value;
    return value;
}
tm* fixedLocaltime(const time_t*, tm* result) {
    *result = {};
    result->tm_year = 126;
    result->tm_mon = 8;
    result->tm_mday = 20;
    result->tm_hour = 12;
    result->tm_min = 34;
    result->tm_sec = 56;
    return result;
}

struct Allocation { unsigned char* bytes; size_t count; };
static std::map<void*, Allocation> allocations;
void checkAllocations() {
    for (const auto& item : allocations) {
        for (size_t i = 0; i < 32; ++i) {
            assert(item.second.bytes[i] == 0xCD);
            assert(item.second.bytes[32 + item.second.count + i] == 0xCD);
        }
    }
}
void* allocatePreferred(size_t size) {
    auto* bytes = static_cast<unsigned char*>(std::malloc(size + 64));
    assert(bytes);
    std::memset(bytes, 0xCD, size + 64);
    void* result = bytes + 32;
    allocations[result] = {bytes, size};
    return result;
}
void heap_caps_free(void* pointer) {
    if (!pointer) return;
    checkAllocations();
    const auto item = allocations.find(pointer);
    assert(item != allocations.end());
    std::free(item->second.bytes);
    allocations.erase(item);
}

#if FASTBEE_SCREEN_LVGL
#include <esp_heap_caps.h>
#include <lvgl.h>
int deny = 0;
unsigned attempts = 0, probes = 0;
size_t heap_caps_get_free_size(unsigned caps) {
    ++probes;
    if (caps & MALLOC_CAP_SPIRAM) {
        if (deny == 4 && fastbee_lv_pool) return 4096; // competing allocation
        if (deny == 5) return (96 + 270) * 1024; // above cold, below recovery
        if (deny == 9 || (deny == 10 && lv_is_initialized())) return 4096;
    } else if (deny == 6) return 22 * 1024;
    return deny == 1 && (caps & MALLOC_CAP_INTERNAL) ? 8192 : 1024 * 1024;
}
size_t heap_caps_get_largest_free_block(unsigned caps) {
    ++probes;
    if (caps & MALLOC_CAP_INTERNAL) {
        if (deny == 7) return 9 * 1024;
        if (deny == 8) return 4096;
    }
    return deny == 2 && (caps & MALLOC_CAP_SPIRAM) ? 4096 : 512 * 1024;
}
void* heap_caps_malloc(size_t bytes, unsigned caps) {
    assert(bytes == 96*1024 && caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++attempts;
    return deny == 3 ? nullptr : allocatePreferred(bytes);
}
#endif
#undef FASTBEE_ENABLE_VOICE_CHAT
#define FASTBEE_ENABLE_VOICE_CHAT 1
struct AudioService {
    @VOICE_PHASE@
    VoicePhase state;
    const char* answer;
    uint32_t remaining = 4800;
    const char* address = "192.168.1.128";
    bool textOnly = false;
    uint32_t ticket = 0;
    const char* wakeWord = nullptr;
    bool handsFree = false;
    bool consent = false;
    const char* notice = nullptr;
    VoicePhase voicePresentation(char* out, size_t capacity, uint32_t* ms, bool* only, uint32_t* id, size_t offset, size_t* total) const {
        *total = strlen(answer);
        *only = textOnly;
        *id = ticket;
        *ms = state == VoicePhase::Recording || state == VoicePhase::Confirm ||
              state == VoicePhase::Listening || state == VoicePhase::HandsFreeRecording ? remaining : 0;
        std::snprintf(out, capacity, "%s", answer + (offset < *total ? offset : 0));
        return state;
    }
};

struct WeatherTrace {
    unsigned messages = 0;
    int temperature10 = 0;
    void printf(const char* format, int value) {
        assert(!std::strcmp(format, "[WEATHER] rendered=1 temp10=%d\n"));
        ++messages;
        temperature10 = value;
    }
} trace;
#define Serial trace
#define FASTBEE_RGB_SCAN_TELEMETRY 1
#define FASTBEE_RGB_REQUIRE_BOUNCE 1
@PRODUCTION@
#undef Serial

template<int Width = 480, int Height = 480>
class MemoryDisplay final : public IDisplayBackend {
public:
    std::vector<uint16_t> pixels = std::vector<uint16_t>(Width * Height + 2, 0xBEEF);
    std::vector<uint8_t> rows = std::vector<uint8_t>(Height, 0);
    size_t pushes = 0;
    int failRow = -1;
    bool begin(const DisplayConfigParams&, String&) override { return true; }
    void end() override {}
    bool ready() const override { return true; }
    DisplayCapabilities capabilities() const override { return {Width, Height}; }
    bool pushPixels(uint16_t x, uint16_t y, uint16_t width, uint16_t height,
                    const uint16_t* source, size_t count) override {
        assert(x == 0 && width == Width && y + height <= Height && height > 0);
        assert(count == size_t(width) * height);
        if (y == failRow) return false;
        for (size_t row = y; row < y + height; ++row) ++rows[row];
        std::copy(source, source + count, pixels.begin() + 1 + y * Width);
        ++pushes;
        assert(pixels.front() == 0xBEEF && pixels.back() == 0xBEEF);
        checkAllocations();
        return true;
    }
    bool fill(uint16_t) override { std::abort(); }
    bool setBrightness(uint8_t) override { std::abort(); }
    bool setSleep(bool) override { std::abort(); }
    bool setBuzzer(bool) override { std::abort(); }
};

template<class Renderer, int Width = 480, int Height = 480>
std::vector<uint16_t> raster(const ScreenPanelSnapshot& snapshot, int lines,
                             const char* confirmation = "", bool menu = false, AudioService* audio = nullptr,
                             uint8_t brightness = 100) {
    const size_t allocationsBefore = allocations.size();
    MemoryDisplay<Width, Height> display;
    {
        DisplayConfigParams config{};
        std::strcpy(config.backend, "rgb");
        config.bufferLines = static_cast<uint8_t>(std::min(lines, 255));
        Renderer renderer;
        String error;
        assert(renderer.begin(&display, config, error));
        if constexpr (std::is_same_v<Renderer,largefont::StripeRenderer>) {
            renderer.setPictureBrightness(brightness);
        }
        if (audio) {
            renderer.updateVoice(*audio);
            assert(!renderer.updateVoice(*audio));
            renderer.updateHandsFree(audio->wakeWord != nullptr, audio->handsFree, audio->consent,
                                     audio->wakeWord, audio->notice);
            if (renderer.needsVoiceAddress()) renderer.updateVoiceAddress(audio->address);
        }
        if (menu) renderer.toggleNavigation();
        if (lines > 255) {
            // Visibility-only test seam: full-frame oracle, same render loop.
            heap_caps_free(renderer._buffer);
            renderer._buffer = static_cast<uint16_t*>(allocatePreferred(Width * lines * sizeof(uint16_t)));
            renderer._lines = static_cast<uint16_t>(lines);
        }
        assert(renderer.render(snapshot, confirmation, error));
        assert(display.pushes == static_cast<size_t>((Height + lines - 1) / lines));
        for (auto count : display.rows) assert(count == 1);
        const auto first = display.pixels;
        const size_t firstPushes = display.pushes;
        assert(renderer.render(snapshot, confirmation, error));
        assert(display.pixels == first && display.pushes == firstPushes);
    }
    assert(allocations.size() == allocationsBefore);
    return {display.pixels.begin() + 1, display.pixels.end() - 1};
}

size_t comparisons = 0;
void equalPixels(const std::vector<uint16_t>& wanted, const std::vector<uint16_t>& actual,
                 const std::string& scenario, int lines, int width = 480) {
    assert(wanted.size() == actual.size());
    for (size_t i = 0; i < wanted.size(); ++i) {
        if (wanted[i] != actual[i]) {
            std::fprintf(stderr, "%s, stripe=%d, x=%zu y=%zu: expected=%04x actual=%04x\n",
                         scenario.c_str(), lines, i % width, i / width, wanted[i], actual[i]);
            std::exit(2);
        }
    }
    ++comparisons;
}
void compare(const ScreenPanelSnapshot& snapshot, const std::string& scenario,
             const char* confirmation = "", bool stripedReference = false) {
    const auto wanted = raster<unculled::StripeRenderer>(snapshot, 480, confirmation);
    assert(std::count(wanted.begin(), wanted.end(), wanted.front()) < int(wanted.size()));
    for (int lines : {480, 1, 7, 16, 31}) {
        equalPixels(wanted, raster<optimized::StripeRenderer>(snapshot, lines, confirmation), scenario, lines);
        if (stripedReference)
            equalPixels(wanted, raster<unculled::StripeRenderer>(snapshot, lines, confirmation), scenario + " reference", lines);
    }
}

ScreenPanelSnapshot scene(ScreenVisualType visual, int height = 132, int y = 37) {
    ScreenPanelSnapshot snapshot{};
    snapshot.pageCount = 3;
    snapshot.activePageIndex = 1;
    snapshot.cardCount = 1;
    std::strcpy(snapshot.themeId, "dark");
    std::strcpy(snapshot.backgroundPresetId, "soft-gradient");
    auto& page = snapshot.pages[1];
    std::strcpy(page.id, "main");
    page.cardCount = 1;
    auto& card = snapshot.cards[0];
    std::strcpy(card.id, "target");
    std::strcpy(card.pageId, "main");
    std::strcpy(card.title, u8"温度 / 设备状态");
    std::strcpy(card.sourceRef, "temperature");
    std::strcpy(card.controlRef, "execute-rule");
    std::strcpy(card.targetPageId, "next");
    std::strcpy(card.iconId, "temperature");
    std::strcpy(card.value, "27.5");
    std::strcpy(card.unit, "C");
    card.visualType = visual;
    card.quality = ScreenValueQuality::GOOD;
    card.rect = {37, static_cast<uint16_t>(y), 280, static_cast<uint16_t>(height)};
    card.hasRange = true;
    card.rangeMin = -10;
    card.rangeMax = 60;
    card.pending = true;
    card.interactive = true;
    card.historyCount = 10;
    const double samples[] = {-2, 1, 7, 4, 35, 19, 16, 30, 29, 12};
    for (int i = 0; i < 10; ++i) card.history[i].value = samples[i];
    card.hasWeatherTemperature = true;
    card.weatherTemperature = 24.5f;
    std::strcpy(card.weatherCondition, "thunderstorm");
    std::strcpy(card.weatherCity, u8"天气城市");
    if (visual == ScreenVisualType::SWITCH || visual == ScreenVisualType::ACTION)
        card.kind = ScreenCardKind::CONTROL;
    else if (visual == ScreenVisualType::NAVIGATION) card.kind = ScreenCardKind::PAGE_LINK;
    else if (visual == ScreenVisualType::WEATHER) card.kind = ScreenCardKind::WEATHER;
    else if (visual == ScreenVisualType::CLOCK) card.kind = ScreenCardKind::CLOCK;
    return snapshot;
}

void visuals() {
    for (int visual = 0; visual <= static_cast<int>(ScreenVisualType::SELECT); ++visual) {
        for (int height : {8, 62, 95, 96, 132, 300}) {
            auto snapshot = scene(static_cast<ScreenVisualType>(visual), height);
            const auto name = "visual=" + std::to_string(visual) + ", height=" + std::to_string(height);
            compare(snapshot, name);
            snapshot.cards[0].rect.y = static_cast<uint16_t>(480 - height);
            compare(snapshot, name + " final-row");
        }
    }
    for (auto quality : {ScreenValueQuality::UNKNOWN, ScreenValueQuality::STALE,
                         ScreenValueQuality::ERROR, ScreenValueQuality::OFFLINE}) {
        auto snapshot = scene(ScreenVisualType::STATUS, 96, 95);
        snapshot.cards[0].quality = quality;
        snapshot.cards[0].value[0] = 0;
        compare(snapshot, "status-quality=" + std::to_string(static_cast<int>(quality)));
    }
    // Degraded values take the quality color so they cannot be mistaken for
    // live readings; a pending ("waiting for data") value stays neutral.
    {
        auto snapshot = scene(ScreenVisualType::VALUE, 96, 95);
        MemoryDisplay display; optimized::StripeRenderer renderer;
        DisplayConfigParams config{}; config.bufferLines = 16; String error;
        assert(renderer.begin(&display, config, error));
        const auto bounds = renderer.cardBounds(snapshot, snapshot.cards[0]);
        const int16_t top = bounds.y + std::max<int16_t>(27, bounds.h / 2 - 8);
        const int16_t bottom = std::min<int16_t>(bounds.y + bounds.h, top + 26);
        const auto band = [&](const std::vector<uint16_t>& pixels) {
            return std::vector<uint16_t>(pixels.begin() + 1 + top * 480,
                                         pixels.begin() + 1 + bottom * 480);
        };
        assert(renderer.render(snapshot, "", error));
        const auto live = band(display.pixels);
        for (auto quality : {ScreenValueQuality::STALE, ScreenValueQuality::ERROR,
                             ScreenValueQuality::OFFLINE}) {
            snapshot.cards[0].quality = quality;
            assert(renderer.render(snapshot, "", error));
            assert(live != band(display.pixels));
        }
        snapshot.cards[0].quality = ScreenValueQuality::UNKNOWN;
        assert(renderer.render(snapshot, "", error));
        equalPixels(live, band(display.pixels), "pending-value-stays-neutral", 16);
    }
    clockSynchronized = false;
    compare(scene(ScreenVisualType::CLOCK, 96), "clock-unsynchronized");
    clockSynchronized = true;
    for (int count : {0, 1, 10}) {
        auto snapshot = scene(ScreenVisualType::LINE, 132, 300);
        snapshot.cards[0].historyCount = count;
        for (auto& point : snapshot.cards[0].history) point.value = 7.0;
        compare(snapshot, "line-constant-count=" + std::to_string(count));
    }
}

void weather() {
    assert(std::strcmp(weatherStatusText("memory_unavailable", true, false), u8"内存不足，显示缓存") == 0);
    assert(std::strcmp(weatherStatusText("memory_unavailable", false, false), u8"内存不足，等待恢复") == 0);
    assert(std::strcmp(weatherStatusText("authentication", false, false), u8"请检查天气密钥") == 0);
    assert(std::strcmp(weatherStatusText("none", true, true), u8"天气已过期，重试中") == 0);
    assert(std::strcmp(weatherStatusText("none", false, false), u8"正在获取天气") == 0);
    assert(std::strcmp(weatherStatusText("disabled", false, false), u8"天气未启用") == 0);
    assert(std::strcmp(weatherStatusText("network_offline", false, false), u8"网络未连接") == 0);
    assert(std::strcmp(weatherStatusText("transport_failed", true, false), u8"更新失败，显示缓存") == 0);
    for (bool cached : {false, true}) {
        auto snapshot = scene(ScreenVisualType::WEATHER, 132, 127);
        std::strcpy(snapshot.cards[0].weatherReason, "memory_unavailable");
        snapshot.cards[0].hasWeatherTemperature = cached;
        compare(snapshot, cached ? "weather-memory-cached" : "weather-memory-no-cache");
    }
    for (const char* condition : {"sunny", "clear-night", "cloudy", "overcast", "rain",
                                 "snow", "thunderstorm", "fog", "wind", "cold", "hot", "unknown"}) {
        auto snapshot = scene(ScreenVisualType::WEATHER, 132, 127);
        std::strcpy(snapshot.cards[0].weatherCondition, condition);
        compare(snapshot, condition);
    }
    auto missing = scene(ScreenVisualType::WEATHER, 95, 7);
    missing.cards[0].sourceRef[0] = 0;
    compare(missing, "weather-unconfigured", "", true);
    auto error = scene(ScreenVisualType::WEATHER, 132, 31);
    std::strcpy(error.cards[0].error, u8"天气读取失败");
    error.cards[0].hasWeatherTemperature = false;
    compare(error, "weather-error");
    for (int kind : {0, 1, 2}) {
        auto snapshot = scene(ScreenVisualType::ACTION, 132, 169);
        snapshot.cards[0].kind = kind ? ScreenCardKind::SYSTEM : ScreenCardKind::CONTROL;
        if (kind) std::strcpy(snapshot.cards[0].systemActionId, "restart");
        if (kind == 2) std::strcpy(snapshot.cards[0].error, "history_save_failed");
        compare(snapshot, "confirmation=" + std::to_string(kind), "target", true);
        const auto base = raster<optimized::StripeRenderer>(snapshot, 16, "target");
        const auto ordinary = raster<optimized::StripeRenderer>(snapshot, 16);
        snapshot.pages[1].palette = {0, 0, 0, 0, 15};
        snapshot.cards[0].palette = {0, 0, 0, 0, 15};
        const auto styled = raster<optimized::StripeRenderer>(snapshot, 7, "target", true);
        const auto controls = raster<optimized::StripeRenderer>(snapshot, 7);
        // Dialog bounds are (50,134,380,212). Ignore partially rounded corners.
        for (int y = 141; y < 339; ++y)
            for (int x = 57; x < 423; ++x)
                assert(styled[y * 480 + x] == base[y * 480 + x]);
        // Check the same physical control with the dialog closed.
        optimized::StripeRenderer layout;
        layout._width = layout._height = 480;
        const auto rect = layout.mapRect(snapshot.cards[0].rect, snapshot.pages[1]);
        assert(rect.w > 32 && rect.h > 32);
        for (int y = rect.y + 16; y < rect.y + rect.h - 16; ++y)
            for (int x = rect.x + 16; x < rect.x + rect.w - 16; ++x)
                assert(controls[y * 480 + x] == ordinary[y * 480 + x]);
    }
}

void geometry() {
    for (uint16_t rotation : {0, 90, 180, 270}) {
        for (bool smaller : {false, true}) {
            auto snapshot = scene(ScreenVisualType::WEATHER, 132, 31);
            auto& page = snapshot.pages[1];
            page.rotation = rotation;
            page.logicalWidth = smaller ? 320 : 480;
            page.logicalHeight = smaller ? 240 : 480;
            std::strcpy(page.backgroundPresetId, rotation == 90 ? "grid" : "solid");
            std::strcpy(page.themeId, rotation == 180 ? "light" : "high-contrast");
            page.cardCount = snapshot.cardCount = 4;
            snapshot.cards[1] = scene(ScreenVisualType::NAVIGATION, 62).cards[0];
            snapshot.cards[1].rect = {8, 170, 130, 62};
            snapshot.cards[2] = scene(ScreenVisualType::GAUGE, 95).cards[0];
            snapshot.cards[2].rect = {150, 140, 160, 95};
            snapshot.cards[3] = scene(ScreenVisualType::LINE, 8).cards[0];
            snapshot.cards[3].rect = {16, 0, 120, 8};
            compare(snapshot, "rotation=" + std::to_string(rotation) + ", small=" + std::to_string(smaller));
        }
    }
    for (const ScreenPanelRect rect : {ScreenPanelRect{455, 40, 100, 132}, {20, 455, 280, 132},
                                       {465, 472, 100, 96}, {0, 480, 280, 96}, {480, 0, 280, 96}}) {
        auto snapshot = scene(ScreenVisualType::WEATHER);
        snapshot.cards[0].rect = rect;
        compare(snapshot, "partial=" + std::to_string(rect.x) + "," + std::to_string(rect.y));
    }
    auto empty = scene(ScreenVisualType::CLOCK);
    empty.pageCount = empty.cardCount = 0;
    compare(empty, "empty-page", "", true);
}

template<class Canvas>
std::vector<uint16_t> primitiveRaster(int lines) {
    std::vector<uint16_t> result(480 * 480);
    for (int row = 0; row < 480; row += lines) {
        const int height = std::min(lines, 480 - row);
        std::vector<uint16_t> stripe(480 * height + 2, 0xBEEF);
        {
            Canvas canvas(stripe.data() + 1, 480, 480, row, height);
            canvas.clear(0);
            for (int y : {-30, -1, 0, 1, 6, 7, 15, 16, 30, 31, 32, 479, 480, 510}) {
                canvas.line(-20, y, 500, 479 - y, 0x1234);
                canvas.line(500, y, -20, 479 - y, 0x4321);
                canvas.line(11, y, 11, y, 0x1357);
                canvas.line(-7, y, 488, y, 0x2468);
                for (int radius : {1, 2, 7, 18, 39}) {
                    canvas.circle(1, y, radius, 0x07E0, false);
                    canvas.circle(478, y, radius, 0xF800, true);
                    canvas.circle(240, y, radius, 0x001F, radius % 2 == 0);
                }
            }
            canvas.roundedRect(-8, -5, 67, 45, 9, 0x1234, 0xFFFF);
            canvas.roundedRect(440, 469, 89, 60, 6, 0x4321, 0xFFFF);
            canvas.line(0, 479, 479, 479, 0xABCD);
        }
        assert(stripe.front() == 0xBEEF && stripe.back() == 0xBEEF);
        std::copy(stripe.begin() + 1, stripe.end() - 1, result.begin() + row * 480);
    }
    return result;
}

void primitives() {
    const auto wanted = primitiveRaster<unculled::StripeCanvas>(480);
    for (int x = 0; x < 480; ++x) assert(wanted[479 * 480 + x] == 0xABCD);
    for (int lines : {480, 1, 7, 16, 31}) {
        equalPixels(wanted, primitiveRaster<optimized::StripeCanvas>(lines), "primitives", lines);
        equalPixels(wanted, primitiveRaster<unculled::StripeCanvas>(lines), "primitives-reference", lines);
    }
}

void sensitivity() {
    size_t detected = 0;
    for (auto visual : {ScreenVisualType::VALUE, ScreenVisualType::CLOCK, ScreenVisualType::WEATHER}) {
        // The fixed footer scales the 480-unit canvas into 428 physical rows.
        // Ten logical rows remain >=8 pixels and still exercise legacy overflow.
        auto snapshot = scene(visual, 10, 31);
        const auto wanted = raster<unculled::StripeRenderer>(snapshot, 480);
        equalPixels(wanted, raster<overculled::StripeRenderer>(snapshot, 480), "mutant-full-frame", 480);
        if (wanted != raster<overculled::StripeRenderer>(snapshot, 1)) ++detected;
    }
    assert(detected == 3); // The oracle catches overflow discarded by an unsafe guard.
}

void labels() {
    auto snapshot = scene(ScreenVisualType::VALUE, 132, 80);
    std::strcpy(snapshot.pages[1].title, "Original title");
    const auto normal = raster<optimized::StripeRenderer>(snapshot, 7);
    MemoryDisplay display;
    {
        diagnostic::StripeRenderer renderer;
        DisplayConfigParams config{};
        std::strcpy(config.backend, "rgb");
        config.bufferLines = 7;
        String error;
        assert(renderer.begin(&display, config, error));
        assert(renderer.render(snapshot, "", error));
        const auto baseline = display.pixels;
        equalPixels(normal, {baseline.begin() + 1, baseline.end() - 1}, "diagnostic-normal", 7);
        std::vector<std::vector<uint16_t>> labels;
        for (const char* label : {"A: HOLD", "B: SNAPSHOT", "C: RENDER"}) {
            {
                ScreenIsolationTitle<sizeof(snapshot.pages[1].title)> override(snapshot.pages[1].title, label);
                assert(renderer.render(snapshot, "", error));
                assert(display.pixels != baseline);
                // The title appears in the fixed footer as well as the
                // diagnostic band; the page content must remain unchanged.
                for (size_t i = 18 * 480 + 1; i < 428 * 480 + 1; ++i)
                    assert(display.pixels[i] == baseline[i]);
                const auto band = display.pixels;
                for (const auto& previous : labels) assert(previous != band);
                labels.push_back(band);
                // Normal rendering may show the current title in the footer,
                // but must never add the diagnostic band over the content.
                const auto withTitle = raster<optimized::StripeRenderer>(snapshot, 7);
                for (size_t i = 0; i < 428 * 480; ++i) assert(normal[i] == withTitle[i]);
            }
            assert(std::strcmp(snapshot.pages[1].title, "Original title") == 0);
            assert(renderer.render(snapshot, "", error));
            assert(display.pixels == baseline);
        }
    }
    assert(allocations.empty());
}

void themes() {
    const auto contrast = optimized::paletteFor("high-contrast");
    assert(contrast.background == 0 && contrast.text == 0xffff);
    assert(contrast.background != optimized::paletteFor("dark").background);
    // Motor button fills derive from the palette (F8); labels must keep
    // readable contrast on every theme, not a fixed white.
    assert(optimized::textOn565(optimized::paletteFor("dark").success) == optimized::rgb565(12, 14, 16));
    assert(optimized::textOn565(optimized::paletteFor("dark").accent) == optimized::rgb565(12, 14, 16));
    assert(optimized::textOn565(optimized::paletteFor("dark").danger) == optimized::rgb565(12, 14, 16));
    assert(optimized::textOn565(optimized::paletteFor("high-contrast").success) == optimized::rgb565(12, 14, 16));
    assert(optimized::textOn565(optimized::paletteFor("high-contrast").accent) == optimized::rgb565(255, 255, 255));
    assert(optimized::textOn565(optimized::paletteFor("light").success) == optimized::rgb565(255, 255, 255));
    auto snapshot = scene(ScreenVisualType::VALUE, 132, 180);
    std::strcpy(snapshot.themeId, "high-contrast");
    std::strcpy(snapshot.backgroundPresetId, "solid");
    const auto solid = raster<optimized::StripeRenderer>(snapshot, 7);
    {
        auto styled = snapshot;
        auto& page = styled.pages[1];
        page.palette.mask = ScreenPanelPalette::BACKGROUND | ScreenPanelPalette::CARD;
        page.palette.background = 0x1234;
        page.palette.card = 0x4321;
        auto& card = styled.cards[0];
        card.palette.mask = ScreenPanelPalette::CARD;
        card.palette.card = 0x3366;
        card.hasHighColor = true;
        card.highAt = 27.5f;
        card.highColor = 0xfa50;
        const auto high = raster<optimized::StripeRenderer>(styled, 7);
        assert(std::count(high.begin(), high.end(), 0x1234) > 1000);
        assert(std::count(high.begin(), high.end(), 0x3366) > 1000);
        assert(std::count(high.begin(), high.end(), 0xfa50) > 10);
        compare(styled, "custom-palette-high-boundary");
        card.highAt = 28;
        assert(high != raster<optimized::StripeRenderer>(styled, 7));
        card.highAt = 27.5f;
        page.pixelArt.visible = true;
        page.pixelArt.rows[0] = 0x8001;
        page.palette.mask |= ScreenPanelPalette::ACCENT;
        page.palette.accent = 0x4a41;
        const auto art = raster<optimized::StripeRenderer>(styled, 16);
        assert(art[0] == 0x4a41 && art[29] == 0x4a41 && art[30] == 0x1234 && art[479] == 0x4a41);
        card.interactive = false;
        card.pixelArt.visible = true;
        card.pixelArt.rows[7] = 0xffff;
        assert(art != raster<optimized::StripeRenderer>(styled, 16));
        compare(styled, "pixel-art-transparent");
        card.highAt = 28;
        card.quality = ScreenValueQuality::STALE;
        const auto stale = raster<optimized::StripeRenderer>(styled, 7);
        card.highAt = 20;
        equalPixels(stale, raster<optimized::StripeRenderer>(styled, 7), "stale-ignores-high", 7);
    }
    std::strcpy(snapshot.backgroundPresetId, "grid");
    const auto grid = raster<optimized::StripeRenderer>(snapshot, 7);
    assert(solid != grid);
    assert(grid[56 * 480 + 28] != grid[57 * 480 + 29]);
    compare(snapshot, "canonical-high-contrast-grid");
    // Unknown backgrounds render as solid; removed themes (accent/vivid)
    // fall back to the dark palette instead of drifting.
    std::strcpy(snapshot.backgroundPresetId, "geometry");
    equalPixels(solid, raster<optimized::StripeRenderer>(snapshot, 31), "unknown-preset-renders-solid", 31);
    std::strcpy(snapshot.themeId, "accent");
    const auto removedTheme = raster<optimized::StripeRenderer>(snapshot, 31);
    std::strcpy(snapshot.themeId, "dark");
    equalPixels(removedTheme, raster<optimized::StripeRenderer>(snapshot, 31), "removed-theme-falls-back-to-dark", 31);
    assert(optimized::paletteFor("accent").background == optimized::paletteFor("dark").background);
    assert(optimized::paletteFor("vivid").background == optimized::paletteFor("dark").background);
}

void bars() {
    for (uint8_t count = 1; count <= 4; ++count) {
        // Leave >=40 physical pixels per bar after footer viewport scaling.
        auto snapshot = scene(ScreenVisualType::BAR, 50 + 46 * count, 80);
        auto& card = snapshot.cards[0];
        card.seriesCount = count;
        card.precision = 1;
        for (uint8_t i = 0; i < count; ++i) {
            auto& series = card.series[i];
            std::snprintf(series.sourceRef, sizeof(series.sourceRef), "sensor.%u", i);
            std::snprintf(series.label, sizeof(series.label), "Sensor %u", i);
            std::snprintf(series.value, sizeof(series.value), "%u", i * 10);
            std::strcpy(series.unit, "C");
            series.quality = i % 2 ? ScreenValueQuality::STALE : ScreenValueQuality::GOOD;
            series.updatedMs = (i + 1) * 12000;
        }
        compare(snapshot, "multi-bars-" + std::to_string(count));
        const auto original = raster<optimized::StripeRenderer>(snapshot, 7);
        std::strcpy(card.series[count - 1].value, "41.2");
        assert(original != raster<optimized::StripeRenderer>(snapshot, 7));
        const auto changed = raster<optimized::StripeRenderer>(snapshot, 7);
        card.series[count - 1].updatedMs += 15000;
        assert(changed != raster<optimized::StripeRenderer>(snapshot, 7));
        card.series[count - 1].quality = ScreenValueQuality::UNKNOWN;
        const auto unknown = raster<optimized::StripeRenderer>(snapshot, 7);
        card.series[count - 1].value[0] = 0;
        equalPixels(unknown, raster<optimized::StripeRenderer>(snapshot, 7), "unknown-is-not-zero", 7);
        if (count > 1) {
            card.series[count - 1].quality = ScreenValueQuality::GOOD;
            std::strcpy(card.series[count - 1].unit, "V");
            std::strcpy(card.series[count - 1].value, "50");
            const auto mismatch = raster<optimized::StripeRenderer>(snapshot, 7);
            std::strcpy(card.series[count - 1].value, "25");
            equalPixels(mismatch, raster<optimized::StripeRenderer>(snapshot, 7), "unit-mismatch-is-inert", 7);
        }
        card.rect.h = 8;
        compare(snapshot, "small-multi-bars-" + std::to_string(count));
    }
}

#if FASTBEE_SCREEN_LVGL
void desktopPressure(int width) {
    std::vector<uint16_t> stripe(width*16);
    LvglDesktop owner;
    uint32_t now = 0xfffffe00U;
    const unsigned initial = attempts;
    const auto prepare = [&](uint8_t page) { owner.prepare(stripe.data(),width,16,page,now,true); };
    const auto released = [&]() {
        assert(!owner.bytes() && !owner.inset() && !owner.due(now + 45));
        assert(!fastbee_lv_pool && !lv_is_initialized() && allocations.empty());
        assert(!owner.tile(0,0,32,0));
    };
    prepare(0);
    auto* pool = fastbee_lv_pool;
    assert(pool && owner.inset()==3);
    // The stripe and its canvas are shared across eligible pages, never per page.
    for (unsigned i=0; i<32; ++i) {
        prepare(i%2);
        assert(fastbee_lv_pool==pool && attempts==initial+1 && allocations.size()==1);
    }
    // No render call, state change, or animation timer is needed to free the pool.
    deny=8;
    const unsigned quiet=probes;
    for (unsigned i=0; i<1000; ++i) assert(!owner.poll(now+i,false));
    assert(quiet==probes);
    now+=1000; // wraps
    assert(owner.poll(now,false));
    released();
    assert(!owner.release(now));
    for (int limit : {1,2,5,6,7,8,9}) {
        deny=limit;
        assert(!owner.poll(now+4999,false));
        now+=5000;
        assert(!owner.poll(now,false));
        prepare(1);
        assert(attempts==initial+1);
        released();
    }
    now+=5000;
    for (int fault : {3,4,10}) {
        // Admission is checked again at render time. Check allocation failure,
        // post-allocation pressure and pressure during display creation.
        deny=0;
        assert(owner.poll(now,false) && !owner.poll(now,false));
        released();
        const unsigned before=attempts;
        deny=fault;
        prepare(1);
        assert(attempts==before+1);
        released();
        owner.leave();
        assert(!owner.poll(now+1,false));
        deny=0;
        now+=4999;
        prepare(0);
        assert(attempts==before+1); // a page change cannot bypass backoff
        released();
        ++now;
    }
    deny=0;
    assert(owner.poll(now,false));
    prepare(0);
    assert(owner.bytes()==96*1024 && !owner.inset()); // no replay on a stable page
    assert(!owner.poll(now,true));
    released();
    assert(!owner.poll(now+5000,false)); // sleep alone cannot allocate
    now+=5000;
    prepare(0);
    assert(owner.bytes()==96*1024 && owner.inset()==3);
    owner.end();
    released();
}

void desktopReentry(int width, int height) {
    std::vector<uint16_t> stripe(width*16+4,0xbeef);
    LvglDesktop owner;
    size_t expectedFree=0, peak=0;
    for (unsigned n=0;n<1000;++n) {
        const uint32_t now=0xffffff80u+n*260;
        for (unsigned step=0;step<4;++step) {
            owner.prepare(stripe.data()+2,width,16,0,now+step*45,true);
            assert(owner.bytes()==98304 && owner.inset()==3-step);
            assert(allocations.size()==1 && lv_is_initialized());
            const int side=(width==480?68:96)-2*owner.inset();
            const int y=height/3+owner.inset();
            for (int col=0;col<4;++col) {
                const int x=width*(2*col+1)/8-side/2;
                for (int i=y/16;i<=(y+side-1)/16;++i)
                    assert(owner.tile(x,y-i*16,side,0x149a+n%3));
            }
        }
        // An accidental second renderer must never tear down the first one.
        LvglDesktop other;
        other.prepare(stripe.data()+2,width,16,0,now,true);
        assert(!other.bytes() && !other.tile(0,0,40,0xff00));
        other.end();
        assert(lv_is_initialized() && owner.bytes()==98304);
        assert(stripe[0]==0xbeef && stripe[1]==0xbeef &&
               stripe[stripe.size()-2]==0xbeef && stripe.back()==0xbeef);
        assert(std::any_of(stripe.begin(),stripe.end(),[](uint16_t c){return c!=0xbeef;}));
        lv_mem_monitor_t m{};
        lv_mem_monitor(&m);
        assert(lv_mem_test()==LV_RESULT_OK);
        if (!n) expectedFree=m.free_size;
        assert(m.free_size==expectedFree && m.free_biggest_size>=32768);
        peak=std::max(peak,m.max_used);
        owner.end();
        owner.end();
        assert(!lv_is_initialized() && !fastbee_lv_pool && !owner.bytes() && allocations.empty());
    }
    std::printf("%dx%d reentries=1000 hostPeak=%zu stableFree=%zu\n",width,height,peak,expectedFree);
}
#endif

void landscape(int width, int height) {
    const uint16_t base = optimized::paletteFor("dark").background;
    const auto render = [&](bool lake, int lines, uint16_t color) {
        std::vector<uint16_t> image;
        for (int y = 0; y < height; y += lines) {
            const int count = std::min(lines, height - y);
            std::vector<uint16_t> stripe(width * count + 2, 0xBEEF);
            optimized::StripeCanvas canvas(stripe.data() + 1, width, height, y, count);
            canvas.landscape(color, lake);
            assert(stripe.front() == 0xBEEF && stripe.back() == 0xBEEF);
            image.insert(image.end(), stripe.begin() + 1, stripe.end() - 1);
        }
        return image;
    };
    const auto dusk = render(false, height, base);
    const auto lake = render(true, height, base);
    assert(dusk != lake);
    for (bool water : {false, true}) {
        const auto& frame = water ? lake : dusk;
        const char* name = water ? "lake" : "dusk";
        for (int lines : {1, 7, 16}) {
            screenTime += 54321;
            equalPixels(frame, render(water, lines, base), name, lines, width);
        }
        const auto custom = optimized::rgb565(40, 23, 56);
        const auto changed = render(water, 13, custom);
        for (int x = 0; x < width; ++x) {
            assert(frame[x] == base && changed[x] == custom);
        }
        if (height < 480) continue; // Odd sizes exercise clipping and stripe boundaries.
        // Clear sky below all stars. Screen edges must have the same tone as
        // the center, within one RGB565 step, with many gradual transitions.
        int steps = 0, previous = -1;
        for (int y = height / 4; y < 3 * height / 8; ++y) {
            const auto* row = frame.data() + y * width;
            int total = 0;
            for (int x = 0; x < width; ++x) {
                const auto a = row[x], b = row[width / 2];
                assert(std::abs((a >> 11) - (b >> 11)) <= 1);
                assert(std::abs(((a >> 5) & 63) - ((b >> 5) & 63)) <= 1);
                assert(std::abs((a & 31) - (b & 31)) <= 1);
                total += a;
            }
            steps += total != previous;
            previous = total;
        }
        assert(steps > 24);
        // Silhouettes should contain intermediate coverage, even when the
        // display uses one stripe per row. Binary polygon edges fail this.
        int partial = 0;
        for (int y = height * 2 / 5; y < height * 7 / 10; ++y) {
            const auto* row = frame.data() + y * width;
            const auto tone = [water](uint16_t c) { return water ? ((c >> 5) & 63) : (c >> 11); };
            for (int x = 0; x < width; ++x) {
                const int value = tone(row[x]);
                partial += tone(row[x - width]) >= value + 2 && tone(row[x + width]) <= value - 2;
            }
        }
        assert(partial > width / 4);
    }
}

template<int W, int H>
void wallpaperSwitches(const char* profile, unsigned width, size_t length) {
    assert(ScreenPhoto::widthForLength(length)==width);
    const unsigned height=ScreenPhoto::heightForWidth(width);
    auto s=scene(ScreenVisualType::NAVIGATION);
    auto& page=s.pages[s.activePageIndex];
    page.logicalWidth=W;
    page.logicalHeight=H;
    auto& card=s.cards[0];
    card.rect={120,152,128,144};
    card.pending=false;
    std::strcpy(card.iconId,"app-home");
    std::strcpy(card.title,u8"日常首页");
    std::strcpy(s.pages[2].id,card.targetPageId);
    // Reuse the very same decoded address, including when the image shrinks.
    // A pointer-only cache or a stale source pitch must not pass the comparison.
    std::vector<uint16_t> photo(width*height+2,0xbeef);
    const auto select=[&](int state) {
        const char* presets[]={"lake","lake","grid","dusk","soft-gradient"};
        std::strcpy(page.backgroundPresetId,presets[state]);
        const bool legacy=state==3;
        const size_t encodedLength=legacy ? ScreenPhoto::LENGTH : length;
        s.photoWidth=ScreenPhoto::widthForLength(encodedLength);
        s.photoPage=state==2 ? 0 : s.activePageIndex;
        s.photo=state==4 ? nullptr : photo.data()+1;
        if (s.photo) {
            const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string encoded(encodedLength,'A');
            for (size_t i=0; i<encodedLength; ++i) encoded[i]=alphabet[(i*13+i/7+state*19)%64];
            const size_t guard=1+(legacy ? ScreenPhoto::COUNT : width*height);
            photo[guard]=0xbeef;
            assert(ScreenPhoto::decode(encoded.data(),encoded.size(),photo.data()+1));
            assert(photo.front()==0xbeef && photo[guard]==0xbeef && photo.back()==0xbeef);
        }
#if FASTBEE_SCREEN_LVGL
        deny=state==1 ? 1 : 0;  // lose internal RAM while replacing a live image
#endif
    };
    // Clean, full-height renders. In the wrong-page case the oracle has no
    // photo at all, so suppressing the grid or drawing another page fails.
    std::array<std::vector<uint16_t>,5> frames;
    for (int i=0;i<5;++i) {
        select(i);
        if (i==2) s.photo=nullptr;
        frames[i]=raster<largefont::StripeRenderer,W,H>(s,H);
        if (s.photo) {
            // The first unoccluded column has an exact vertical mapping.
            const auto h=ScreenPhoto::heightForWidth(s.photoWidth);
            for (int y : {0,15,16,H/2,H-80}) {
                const unsigned v=y*(h-1)*32/(H-1);
                const uint16_t* row=s.photo+(v>>5)*s.photoWidth;
                assert(frames[i][y*W]==ScreenPhoto::mix(row[0],row[s.photoWidth],v&31));
            }
        }
    }
    assert(frames[0][0]!=frames[1][0]);
    for (int i=0;i<5;++i) assert(frames[i]!=frames[(i+1)%5]);
    assert(allocations.empty());
    MemoryDisplay<W,H> display;
    largefont::StripeRenderer renderer;
    DisplayConfigParams cfg{};
    std::strcpy(cfg.backend,"rgb");
    cfg.bufferLines=16;
    String error;
    assert(renderer.begin(&display,cfg,error));
    const size_t baseline=renderer.bufferBytes(), live=allocations.size();
    // Warm the persistent display before counting the first actual switch.
    assert(renderer.render(s,"",error));
    assert(std::equal(frames[4].begin(),frames[4].end(),display.pixels.begin()+1));
    screenTime=0xfffff000U;
    unsigned switches=0;
    for (; switches<500; ++switches) {
        const int i=switches%5;
        select(i);
        screenTime+=6000;  // recovery backoff, including millis() wrap
        const auto before=display.pushes;
        std::fill(display.rows.begin(),display.rows.end(),0);
        if (switches==250) {
            display.failRow=0;
            assert(!renderer.render(s,"",error));
            display.failRow=-1;
        }
        assert(renderer.render(s,"",error) && display.pushes>before);
        if (!std::equal(frames[i].begin(),frames[i].end(),display.pixels.begin()+1)) {
            equalPixels(frames[i],{display.pixels.begin()+1,display.pixels.end()-1},
                        std::string(profile)+" switch="+std::to_string(switches+1),cfg.bufferLines,W);
        }
        ++comparisons;
        size_t pool=0;
#if FASTBEE_SCREEN_LVGL
        if (i==0 || i==3) pool=96*1024;
        assert(bool(fastbee_lv_pool)==bool(pool) && bool(lv_is_initialized())==bool(pool));
#endif
        assert(renderer.bufferBytes()==baseline+pool && allocations.size()==live+(pool!=0));
        checkAllocations();
        if (switches%100==99) {
            const auto stable=display.pushes;
            assert(renderer.render(s,"",error) && display.pushes==stable);
        }
    }
    renderer.end();
    assert(allocations.empty());
    std::printf("%s %dx%d %ux%u switches=%u\n",profile,W,H,width,height,switches);
}

template<int W, int H>
void desktop(int count = 7) {
    auto s = scene(ScreenVisualType::NAVIGATION);
    s.activePageIndex = 0;
    auto& page = s.pages[0];
    page.logicalWidth = W; page.logicalHeight = H;
    std::strcpy(page.id, "desktop");
    std::strcpy(page.title, u8"应用桌面");
    s.pageCount = count+1; s.cardCount = page.cardCount = count;
    const char* icons[] = {"app-home", "app-line", "app-control", "app-settings",
                           "app-brightness", "app-clock", "app-local-audio"};
    const char* names[] = {u8"智能家居", u8"环境趋势", u8"设备控制", u8"系统设置",
                           u8"灯光", u8"定时任务", u8"本地录音"};
    std::strcpy(page.backgroundPresetId, "soft-gradient");
    if (count == 4) {
        // Compare the JC launcher at S3 size without loading any JC peripheral configuration.
        icons[2] = "app-settings"; icons[3] = "app-local-audio";
        names[0] = u8"日常首页"; names[1] = u8"运行状态";
        names[2] = u8"屏幕设置"; names[3] = u8"相机与声音";
        std::strcpy(s.homePageId, page.id);
    }
    const int cols = std::min(4,(W-8)/80), rows = (count+cols-1)/cols;
    const int w = std::min(200, (W-8)/cols/8*8), h = std::min(176, (H-8)/rows/8*8);
    MemoryDisplay<W,H> display;
    largefont::StripeRenderer renderer;
    DisplayConfigParams cfg{}; cfg.bufferLines = 16;
    String error;
    std::strcpy(cfg.backend,"rgb"); // exercise actual stripe metadata through transitions
    assert(renderer.begin(&display, cfg, error));
    for (int i=0; i<count; ++i) {
        auto& c=s.cards[i];
        c.kind=ScreenCardKind::PAGE_LINK; c.visualType=ScreenVisualType::NAVIGATION;
        c.interactive=true; c.pending=false;
        std::snprintf(c.id,sizeof(c.id),"icon%d",i);
        std::snprintf(c.targetPageId,sizeof(c.targetPageId),"p%d",i);
        std::strcpy(c.pageId,page.id); std::strcpy(c.iconId,icons[i]); std::strcpy(c.title,names[i]);
        std::strcpy(s.pages[i+1].title,c.title); std::strcpy(s.pages[i+1].id,c.targetPageId);
        c.rect.x=(W-w*std::min(cols,count-i/cols*cols)+8)/16*8 + i%cols*w;
        c.rect.y=(H-rows*h+8)/16*8 + i/cols*h;
        c.rect.w=w-8; c.rect.h=h-8;
        if (count == 4) {
            assert(c.rect.x == 16 + 112*i && c.rect.y == 152 && c.rect.w == 104 && c.rect.h == 168);
        }
        auto r=renderer.cardBounds(s,c);
        assert(r.y+r.h<=renderer.contentHeight() && r.w>=44 && r.h>=44);
        assert(renderer.actionHitTest(s,c,r.x+1,r.y+1));
        assert(renderer.actionHitTest(s,c,r.x+r.w/2,r.y+r.h-1));
        assert(!renderer.actionHitTest(s,c,r.x+r.w,r.y));
        assert(renderer.hitTest(s,r.x+r.w/2,r.y+r.h/2)==i);
    }
    const auto pixels=raster<largefont::StripeRenderer,W,H>(s,16);
    // Only canvas app shortcuts are editable. Normal controls, templates,
    // interrupted gestures and stale revisions must never trigger a commit.
    using Editor = FastBee::Screen::DesktopEditor;
    auto first = renderer.cardBounds(s, s.cards[0]);
    auto second = renderer.cardBounds(s, s.cards[1]);
    assert(renderer.editHit(s,first.x+2,first.y+2)==Editor::NO_ICON);
    page.canvas=true;
    assert(renderer.editHit(s,first.x+2,first.y+2)==0);
    assert(renderer.editHit(s,second.x+2,second.y+2)==1);
    s.cards[1].kind=ScreenCardKind::SYSTEM;
    assert(renderer.editHit(s,second.x+2,second.y+2)==Editor::NO_ICON);
    s.cards[1].kind=ScreenCardKind::PAGE_LINK;
    auto& ed=renderer.editor;
    ed.begin(s.revision,0,0);
    assert(!ed.input(true,1,false) && !ed.input(false,1,false) && ed.target==1);
    assert(renderer.render(s,nullptr,error));
    assert(s.cards[0].rect.x!=s.cards[1].rect.x && renderer.cardBounds(s,s.cards[0]).x==first.x);
    const int save=renderer.editHit(s,W-2,H-2), cancel=renderer.editHit(s,2,H-2);
    assert(save==Editor::SAVE && cancel==Editor::CANCEL);
    assert(!ed.input(true,save,false) && !ed.input(false,save,false)); // not presented
    ed.presented=true;
    assert(!ed.input(true,save,false) && !ed.input(false,-1,true)); // interrupted
    assert(!ed.input(true,save,false) && !ed.input(true,0,false) && !ed.input(false,-1,false));
    assert(!ed.input(true,save,false) && ed.input(false,save,false) && ed.pending());
    assert(!ed.input(true,save,false) && !ed.input(false,save,false));
    ed.result=FastBee::Screen::EditResult::Failed;
    ed.invalidate();
    ed.presented=true;
    assert(!ed.input(true,save,false) && !ed.input(false,save,false) && ed.target==1);
    assert(!ed.input(true,cancel,false) && !ed.input(false,cancel,false) && !ed.active());
    // After a swap, start a second drag at the visible position and move
    // it into free space. No part of the live layout may move until Save.
    if (W == 1024) {
        page.cardCount=2;
        ed.begin(s.revision,0,0,first.x+5,first.y+6);
        assert(renderer.dragEdit(s,second.x+5,second.y+6,1,60));
        assert(!ed.input(true,1,false) && !ed.input(false,1,false) && ed.target==1);
        ed.presented=true;
        assert(!renderer.dragEdit(s,first.x+5,first.y+6,0,80) && !ed.dragging);
        assert(!renderer.dragEdit(s,second.x+5,second.y+6,1,100) && ed.dragging);
        assert(!ed.input(true,1,false));
        assert(renderer.dragEdit(s,W-1,8,-1,160) && ed.positioned && !ed.blocked);
        assert(!ed.input(true,-1,false) && !ed.input(false,-1,false) && ed.canSave());
        assert(ed.x==W-s.cards[0].rect.w && ed.y<8 && ed.target<0);
        assert(renderer.editHit(s,ed.x+5,10)==0);
        assert(renderer.editHit(s,first.x+5,first.y+6)==Editor::NO_ICON);
        assert(renderer.cardBounds(s,s.cards[0]).x==first.x && renderer.cardBounds(s,s.cards[1]).x==second.x);
        page.cardCount=count;
        ed=Editor{};
    }
    // A lone app can move without a peer. Keep its grab point across all
    // rotations and a second drag, with no changes to the live snapshot.
    const auto savedRect = s.cards[0].rect;
    const auto savedCount = page.cardCount;
    page.cardCount = 1;
    s.cards[0].rect = {64,64,88,80};
    for (unsigned angle : {0,90,180,270}) {
        page.rotation = angle;
        auto r = renderer.cardBounds(s,s.cards[0]);
        unsigned px=r.x+5, py=r.y+6;
        assert(renderer.editHit(s,px,py)==0);
        ed.begin(s.revision,0,0,px,py);
        assert(!renderer.dragEdit(s,px+2,py,0,10) && !ed.canSave());
        assert(renderer.dragEdit(s,px+16,py,-1,60));
        assert(ed.positioned && ed.canSave() && !ed.blocked);
        assert((angle==0 && ed.x>64 && ed.y==64) || (angle==90 && ed.x==64 && ed.y<64) ||
               (angle==180 && ed.x<64 && ed.y==64) || (angle==270 && ed.x==64 && ed.y>64));
        assert(!ed.input(true,-1,false) && !ed.input(false,-1,false));
        assert(renderer.render(s,nullptr,error) && s.cards[0].rect.x==64);
        ed.presented=true;
        assert(!renderer.dragEdit(s,px+16,py,0,120));
        assert(!ed.input(true,0,false) && ed.dragging);
        assert(renderer.dragEdit(s,px+16,py+10,-1,140) && ed.positioned);
        assert(!ed.input(true,-1,false));
        assert(renderer.dragEdit(s,W-1,H-1,save,200) && ed.blocked);
        assert(!ed.input(true,save,false) && !ed.input(false,-1,false) && !ed.canSave());
        ed=Editor{};
    }
    page.rotation=0;
    page.cardCount=savedCount;
    s.cards[0].rect=savedRect;
    ed.begin(s.revision,0,0,first.x+2,first.y+2);
    assert(renderer.dragEdit(s,second.x+2,second.y+2,-1,70) && ed.blocked);
    assert(!ed.input(false,-1,true) && !ed.canSave());
    ed=Editor{};
    std::array<uint16_t,FastBee::Screen::ScreenPhoto::COUNT> photo{};
    for (size_t i=0; i<photo.size(); ++i) photo[i]=static_cast<uint16_t>(i*37);
    s.photo=photo.data(); s.photoPage=0;
    const auto colored=raster<largefont::StripeRenderer,W,H>(s,7);
    assert(colored!=pixels);
    equalPixels(colored,raster<largefont::StripeRenderer,W,H>(s,H),"photo",7);
    s.photoPage=1;
    equalPixels(pixels,raster<largefont::StripeRenderer,W,H>(s,7),"photo-other",7);
    s.photo=nullptr;
    equalPixels(pixels,raster<largefont::StripeRenderer,W,H>(s,H),"desktop",H);
    equalPixels(pixels,raster<largefont::StripeRenderer,W,H>(s,7),"desktop",7);
    if (W==320) equalPixels(raster<optimized::StripeRenderer,W,H>(s,H),
                            raster<optimized::StripeRenderer,W,H>(s,7),"small-font",7);
    if (const char* directory=std::getenv("FASTBEE_SCREEN_PREVIEW_DIR")) {
        const std::string path=std::string(directory)+"/desktop-"+std::to_string(W)+(count==4 ? "-four.rgb" : ".rgb");
        FILE* output=std::fopen(path.c_str(),"wb"); assert(output);
        uint8_t line[W*3];
        for (int y=0; y<H; ++y) {
            assert(FastBee::Screen::expandRgb565(pixels.data()+y*W,W,line,sizeof(line)));
            assert(std::fwrite(line,1,sizeof(line),output)==sizeof(line));
        }
        assert(std::fclose(output)==0);
    }
    std::strcpy(page.backgroundPresetId, "lake");
    const auto lake=raster<largefont::StripeRenderer,W,H>(s,16);
    assert(lake!=pixels);
    equalPixels(lake,raster<largefont::StripeRenderer,W,H>(s,7),"lake",7);
    equalPixels(lake,raster<largefont::StripeRenderer,W,H>(s,H),"lake",H);
    const size_t baseline = renderer.bufferBytes();
#if FASTBEE_SCREEN_LVGL
    screenTime=0xffffffe0u-4*5000U;
    for (deny=1; deny<=4; ++deny) {
        const unsigned before = attempts;
        assert(renderer.render(s,"",error) && renderer.bufferBytes()==baseline);
        assert(renderer.render(s,"",error) && !renderer.animationDue(screenTime+45));
        assert(attempts==before+(deny>=3 ? 1 : 0));
        assert(!std::equal(lake.begin(),lake.end(),display.pixels.begin()+1));
        std::strcpy(page.backgroundPresetId, "solid");
        assert(renderer.render(s,"",error));
        std::strcpy(page.backgroundPresetId, "lake");
        screenTime+=5000;
    }
    deny=0;
    assert(screenTime==0xffffffe0u);
    assert(renderer.render(s,"",error) && renderer.bufferBytes()==baseline+96*1024);
    assert(std::equal(lake.begin(),lake.end(),display.pixels.begin()+1));
    assert(!renderer.animationDue(screenTime+44));
    for (int i=0;i<3;++i) {
        const auto first=display.pixels;
        screenTime+=45;
        assert(renderer.animationDue(screenTime) && renderer.render(s,"",error));
        assert(first!=display.pixels);
    }
    assert(!renderer.animationDue(screenTime+500));
    const auto last=display.pixels;
    assert(renderer.render(s,"",error) && display.pixels==last);
    assert(renderer.hitTest(s,s.cards[0].rect.x+2,s.cards[0].rect.y+2)==0);
    deny=1;
    assert(renderer.render(s,"",error) && renderer.bufferBytes()==baseline);
    assert(!renderer.animationDue(screenTime+45));
    const auto fallback=display.pixels;
    assert(fallback!=last);
    deny=0;
    assert(!renderer.pollDesktop(screenTime+4999,false));
    screenTime+=5000;
    assert(renderer.pollDesktop(screenTime,false));
    // The snapshot is unchanged. Fail exactly the first changed stripe and
    // require the retry to restore every pixel, including the failed row.
    const auto changed=std::mismatch(last.begin()+1,last.end()-1,fallback.begin()+1).first;
    assert(changed!=last.end()-1);
    display.failRow=((changed-(last.begin()+1))/W/16)*16;
    assert(!renderer.render(s,"",error));
    display.failRow=-1;
    assert(renderer.render(s,"",error) && display.pixels==last);
    const auto restoredPushes=display.pushes;
    assert(renderer.render(s,"",error) && display.pushes==restoredPushes);
    assert(!renderer.animationDue(screenTime+45));
    // A failed refresh may ask for the pool explicitly, mid-edit. Retain the
    // draft and hit targets, and do not start an animation on recovery.
    ed.begin(s.revision,0,0);
    assert(renderer.render(s,"",error));
    const auto editingFrame=display.pixels;
    assert(renderer.releaseDesktop(screenTime) && !renderer.releaseDesktop(screenTime));
    assert(renderer.bufferBytes()==baseline && renderer.render(s,"",error));
    assert(ed.active() && !ed.pending() && display.pixels!=editingFrame);
    assert(renderer.editHit(s,W-2,H-2)==Editor::SAVE);
    screenTime+=5000;
    assert(renderer.pollDesktop(screenTime,false) && renderer.render(s,"",error));
    assert(ed.active() && display.pixels==editingFrame && !renderer.animationDue(screenTime+45));
    ed=Editor{};
    assert(!renderer.pollDesktop(screenTime,true) && renderer.bufferBytes()==baseline);
    std::strcpy(page.backgroundPresetId,"solid");
    assert(renderer.render(s,"",error));
    std::strcpy(page.backgroundPresetId,"lake");
    assert(renderer.render(s,"",error,largefont::SCREEN_FAULT_TOUCH));
    assert(!renderer.animationDue(screenTime+50));
#endif
    assert(renderer.render(s,"",error));
    if (const char* directory=std::getenv("FASTBEE_SCREEN_PREVIEW_DIR")) {
        const std::string path=std::string(directory)+"/lake-"+std::to_string(W)+(count==4 ? "-four.rgb" : ".rgb");
        FILE* output=std::fopen(path.c_str(),"wb"); assert(output);
        uint8_t line[W*3];
        for (int y=0; y<H; ++y) {
            assert(FastBee::Screen::expandRgb565(display.pixels.data()+1+y*W,W,line,sizeof(line)));
            assert(std::fwrite(line,1,sizeof(line),output)==sizeof(line));
        }
        assert(std::fclose(output)==0);
    }
    std::strcpy(page.backgroundPresetId, "soft-gradient");
    assert(renderer.render(s,"",error) && renderer.bufferBytes()==baseline);
    auto& c=s.cards[0];
    auto r=renderer.cardBounds(s,c);
    renderer.setPressed(c.id,r.x+1,r.y+1);
    assert(renderer.render(s,"",error));
    assert(!std::equal(pixels.begin(),pixels.end(),display.pixels.begin()+1));
    if (W==480) {
        auto custom=s;
        std::strcpy(custom.cards[0].title,u8"长标题不应进入旁边的图标区域");
        custom.cards[0].palette.mask=ScreenPanelPalette::ACCENT;
        custom.cards[0].palette.accent=0xffff;
        for (const char* theme : {"light","high-contrast","dark"}) {
            std::strcpy(custom.pages[0].themeId,theme);
            const auto frame=raster<largefont::StripeRenderer,W,H>(custom,H);
            equalPixels(frame,raster<largefont::StripeRenderer,W,H>(custom,7),theme,7);
            assert(frame!=pixels);
        }
        for (const char* preset : {"solid","grid"}) {
            std::strcpy(custom.pages[0].backgroundPresetId,preset);
            const auto frame=raster<largefont::StripeRenderer,W,H>(custom,16);
            assert(frame[H/2*W]!=pixels[H/2*W]);
        }
    }
    std::strcpy(c.iconId,"app-custom");
    assert(!renderer.actionHitTest(s,c,r.x+1,r.y+1));
    const auto b=renderer.navigationButton(r);
    assert(renderer.actionHitTest(s,c,b.x,b.y));
    std::strcpy(c.iconId,"app-home");
    c.kind=ScreenCardKind::CONTROL; c.visualType=ScreenVisualType::ACTION;
    assert(!renderer.actionHitTest(s,c,r.x+1,r.y+1));
    renderer.end();
}

void navigationHistory() {
    auto snapshot = scene(ScreenVisualType::LINE, 300);
    snapshot.pageCount = 8;
    for (unsigned i=0;i<8;++i) {
        std::snprintf(snapshot.pages[i].id,sizeof(snapshot.pages[i].id),"page%u",i);
        std::snprintf(snapshot.pages[i].title,sizeof(snapshot.pages[i].title),"Page %u",i);
    }
    snapshot.bottomNavCount=5;
    const unsigned order[]={0,3,1,5,7};
    for(unsigned i=0;i<5;++i) std::strcpy(snapshot.bottomNavPageIds[i].data(),snapshot.pages[order[i]].id);
    MemoryDisplay display; optimized::StripeRenderer renderer; DisplayConfigParams config{};config.bufferLines=16;String error;
    assert(renderer.begin(&display,config,error));
    assert(renderer.navigationCount(snapshot)==5 && renderer.navigationPageIndex(snapshot,1)==3);
    assert(renderer.navigationPageIndex(snapshot,4)==-2);
    renderer.toggleNavigation();
    for(unsigned i=0;i<8;++i){auto r=renderer.pageMenuRect(i);
        assert(r.h>=44 && r.y+r.h<=renderer.contentHeight());
        assert(renderer.pageMenuHit(snapshot,r.x+r.w/2,r.y+r.h/2)==int(i));
        assert(renderer.hitTest(snapshot,r.x+r.w/2,r.y+r.h/2)==-1);
    }
    const auto menu=raster<unculled::StripeRenderer>(snapshot,480,"",true);
    for(int lines:{1,7,16,31}) equalPixels(menu,raster<optimized::StripeRenderer>(snapshot,lines,"",true),"more-menu",lines);
    {
        auto compact = snapshot;
        assert(!compact.compactNavigation);
        compact.compactNavigation = true;
        std::strcpy(compact.homePageId, "page3");
        auto checkTabs = [&](std::initializer_list<int> expected) {
            int count = int(expected.size());
            assert(renderer.navigationCount(compact) == count);
            for (int x = 0; x < 480; ++x) {
                const int tab = x * count / 480;
                assert(renderer.pageNavigationHit(compact,x,412) == tab);
                assert(renderer.pageNavigationHit(compact,x,475) == tab);
                assert(renderer.navigationPageIndex(compact,tab) == expected.begin()[tab]);
                assert(renderer.tapTarget(compact,x,440,"") == 0x1000 + tab);
            }
            assert(renderer.navigationPageIndex(compact,count) == -1);
            assert(renderer.pageNavigationHit(compact,479,476) == -1);
            assert(renderer.pageNavigationHit(compact,0,411) == -1);
            assert(renderer.pageNavigationHit(compact,480,440) == -1);
        };
        // Home wins even in the middle of the list. Reserve the fifth
        // slot for More while there are still pages outside the dock.
        checkTabs({3,0,1,5,-2});
        compact.bottomNavCount = 0;
        checkTabs({3,-2});
        compact.bottomNavCount = 5;
        const char* pins[] = {"page5","missing","page5","page3",""};
        for (int i = 0; i < 5; ++i) std::strcpy(compact.bottomNavPageIds[i].data(),pins[i]);
        checkTabs({3,5,-2});
        std::strcpy(compact.bottomNavPageIds[1].data(),"page2");
        checkTabs({3,5,2,-2});
        const auto theme = optimized::paletteFor("dark");
        const auto tint = optimized::blend565(theme.accent,theme.card,32);
        const auto hidden = raster<optimized::StripeRenderer>(compact,16);
        assert(hidden[420*480+420] == tint && hidden[420*480+60] == theme.card);
        compact.activePageIndex = 3;
        const auto home = raster<optimized::StripeRenderer>(compact,7);
        assert(home[420*480+420] == theme.card && home[420*480+60] == tint);
        const auto opened = raster<optimized::StripeRenderer>(compact,16,"",true);
        assert(opened[420*480+420] == tint && opened[420*480+60] == theme.card);
        equalPixels(opened,raster<optimized::StripeRenderer>(compact,1,"",true),"compact-menu",1);
        renderer.closeNavigation();
        const auto last = renderer.pageMenuRect(7);
        assert(renderer.pageMenuHit(compact,last.x+1,last.y+1) == -1);
        renderer.toggleNavigation();
        assert(renderer.tapTarget(compact,last.x+1,last.y+1,"") == 0x1107);
        assert(renderer.homeHitTest(compact,0,440));
        renderer.closeNavigation();
        assert(!renderer.navigationOpen() && renderer.pageMenuHit(compact,last.x+1,last.y+1) == -1);
        compact.pageCount = 4;
        checkTabs({3,2,-2});
        std::strcpy(compact.bottomNavPageIds[0].data(),"page1");
        std::strcpy(compact.bottomNavPageIds[2].data(),"page0");
        checkTabs({3,1,2,0});
        compact.bottomNavCount = 0;
        compact.compactNavigation = false;
        checkTabs({3,0,1,2});
        compact.compactNavigation = true;
        compact.pageCount = 1;
        checkTabs({0});
        compact.pageCount = 0;
        assert(!renderer.navigationCount(compact) && renderer.pageNavigationHit(compact,0,440) == -1);
    }
    auto& card=snapshot.cards[0]; card.historyCount=4;
    for(unsigned i=0;i<4;++i){card.history[i].sequence=i+1;card.history[i].uptimeMs=1000U+i*1000U;card.history[i].value=i*10;}
    const auto continuous=raster<optimized::StripeRenderer>(snapshot,16);
    for(unsigned i=0;i<4;++i) card.history[i].sequence=1+i*7;
    equalPixels(continuous,raster<optimized::StripeRenderer>(snapshot,16),"interleaved-sources-connect",16);
    compare(snapshot,"global-sequence-gaps");
    const auto bounds=renderer.cardBounds(snapshot,card);
    const auto accent=optimized::paletteFor("dark").accent;
    auto chartPixels=[&](const std::vector<uint16_t>& pixels){
        size_t count=0;
        for(int y=bounds.y+35;y<=bounds.y+bounds.h-56;++y)
            for(int x=bounds.x+48;x<=bounds.x+bounds.w-14;++x)
                if(pixels[y*480+x]==accent)++count;
        return count;
    };
    for(unsigned i=0;i<4;++i) card.history[i].restored=true;
    const auto dots=raster<optimized::StripeRenderer>(snapshot,16);
    assert(chartPixels(continuous)>chartPixels(dots)+100);
    for(unsigned i=0;i<4;++i) std::strcpy(card.history[i].bootId,"previous-boot");
    assert(chartPixels(raster<optimized::StripeRenderer>(snapshot,16))==chartPixels(continuous));
    compare(snapshot,"restored-same-boot-lines");
    std::strcpy(card.history[2].bootId,"next-boot");
    std::strcpy(card.history[3].bootId,"next-boot");
    assert(chartPixels(raster<optimized::StripeRenderer>(snapshot,16))<chartPixels(continuous));
    compare(snapshot,"restored-boot-boundary");
    for(unsigned i=0;i<4;++i) card.history[i].bootId[0]=0;
    for(unsigned i=0;i<4;++i) card.history[i].restored=false;
    for(unsigned i=0;i<4;++i) card.history[i].sequence=i+1;
    card.history[2].uptimeMs=100000;card.history[3].uptimeMs=101000;
    assert(chartPixels(raster<optimized::StripeRenderer>(snapshot,16))<chartPixels(continuous));
    compare(snapshot,"time-gap");
    for(unsigned i=0;i<4;++i){card.history[i].epochMs=1609459140000ULL+i*60000ULL;}
    compare(snapshot,"cross-day");
    card.history[2].restored=true;card.history[2].epochMs=0;card.history[3].epochMs=0;
    compare(snapshot,"mixed-clock-domains");
}

void controlTargets() {
    for (const auto& bounds : std::vector<ScreenPixelRect>{{0,0,240,280},{12,8,456,360},{8,16,320,440}}) {
        ScreenMotorLayout layout{bounds}; assert(layout.valid());
        const auto forward=layout.direction(0), stop=layout.stop(), reverse=layout.direction(1);
        assert(forward.y==stop.y && stop.y==reverse.y);
        assert(forward.h==64 && stop.h==64 && reverse.h==64);
        assert(forward.w>=64 && forward.w==stop.w && stop.w==reverse.w);
        assert(forward.x+forward.w+10==stop.x && stop.x+stop.w+10==reverse.x);
        assert(forward.x>=bounds.x+12 && reverse.x+reverse.w<=bounds.x+bounds.w-12);
        assert(stop.y+stop.h==bounds.y+bounds.h-layout.footerHeight());
        if(bounds.w>=360 && bounds.h>=340) assert(layout.footerHeight()>=30);
        const auto parameter=layout.parameter(1);
        assert(parameter.y+parameter.h+10<=stop.y);
        for(unsigned row=0;row<2;++row)for(unsigned col=0;col<3;++col){
            const auto adjust=layout.adjust(row,col);
            assert(adjust.y+adjust.h<stop.y);
        }
    }
    MemoryDisplay display; optimized::StripeRenderer renderer;
    DisplayConfigParams config{}; config.bufferLines=16; String error;
    assert(renderer.begin(&display,config,error));
    for (auto visual : {ScreenVisualType::MOTOR_CONTROL, ScreenVisualType::ACTION,
                        ScreenVisualType::SWITCH, ScreenVisualType::SELECT,
                        ScreenVisualType::NAVIGATION}) {
        auto snapshot=scene(visual,448,16);
        auto& card=snapshot.cards[0];card.rect={16,16,448,448};card.pending=false;
        card.kind=visual==ScreenVisualType::NAVIGATION?ScreenCardKind::PAGE_LINK:
                  visual==ScreenVisualType::MOTOR_CONTROL||visual==ScreenVisualType::ACTION?ScreenCardKind::CONTROL:ScreenCardKind::SYSTEM;
        const auto bounds=renderer.cardBounds(snapshot,card);
        std::vector<ScreenPixelRect> controls;
        if(visual==ScreenVisualType::MOTOR_CONTROL){
            ScreenMotorLayout layout{bounds};assert(layout.valid());
            controls={layout.direction(0),layout.direction(1),layout.stop()};
            const auto stop=layout.stop();
            card.controlRef[0]=0;
            assert(!renderer.actionHitTest(snapshot,card,stop.x+stop.w/2,stop.y+stop.h/2));
            strcpy(card.controlRef,"motor.test");
            assert(renderer.tapTarget(snapshot,stop.x+stop.w/2,stop.y+stop.h/2,"")==4);
            for(unsigned column=0;column<2;++column){
                const auto button=layout.direction(column);
                assert(renderer.tapTarget(snapshot,button.x+button.w/2,button.y+button.h/2,"")==2+int(column));
                const int gapX=column==0?button.x+button.w+5:stop.x+stop.w+5;
                assert(renderer.hitTest(snapshot,gapX,stop.y+stop.h/2)==-1);
                assert(renderer.tapTarget(snapshot,gapX,stop.y+stop.h/2,"")==0);
            }
            card.pending=true;card.motorKnown=false;
            assert(renderer.tapTarget(snapshot,stop.x+stop.w/2,stop.y+stop.h/2,"")==4);
            card.pending=false;card.motorKnown=true;card.motorPulse=100;
            card.motorSpeedDirty=false;card.motorPulseDirty=false;
            for(unsigned column=0;column<3;++column){
                const auto button=layout.command(column);
                const int expected=column==0?2:column==1?4:3;
                assert(renderer.tapTarget(snapshot,button.x+button.w/2,button.y+2,"")==expected);
                assert(renderer.tapTarget(snapshot,button.x+button.w/2,button.y+button.h-2,"")==expected);
            }
            for(unsigned row=0;row<2;++row)for(unsigned col=0;col<3;++col)controls.push_back(layout.adjust(row,col));
        } else if(visual==ScreenVisualType::SELECT) {
            controls={screenSelectButton(bounds,false),screenSelectButton(bounds,true)};
        } else if(visual==ScreenVisualType::SWITCH) {
            // The whole card is the toggle hot zone; the track remains the
            // visual anchor and is still where pressed pixels change.
            for(auto point : {bounds.x+1, bounds.x+bounds.w/2, bounds.x+bounds.w-2})
                assert(renderer.hitTest(snapshot,point,bounds.y+bounds.h/2)==0);
            controls={{static_cast<int16_t>(bounds.x+bounds.w-64),static_cast<int16_t>(bounds.y+bounds.h/2-4),54,26}};
        } else if(visual==ScreenVisualType::NAVIGATION) {
            controls={renderer.navigationButton(bounds)};
        } else {
            controls={{static_cast<int16_t>(bounds.x+10),static_cast<int16_t>(bounds.y+std::max<int>(34,bounds.h/2-1)),static_cast<int16_t>(bounds.w-20),44}};
        }
        renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
        const auto baseline=display.pixels;
        if(visual==ScreenVisualType::MOTOR_CONTROL){
            ScreenMotorLayout layout{bounds};
            const auto darkPalette=optimized::paletteFor("dark");
            const uint16_t colors[]={darkPalette.success,darkPalette.danger,darkPalette.accent};
            for(unsigned column=0;column<3;++column){
                const auto button=layout.command(column);
                assert(baseline[1+(button.y+8)*480+button.x+button.w/2]==optimized::blend565(colors[column],darkPalette.card,22));
            }
            const auto ready=card;
            for(unsigned state=0;state<6;++state){
                card=ready;
                if(state==0)card.pending=true;
                if(state==1)card.motorKnown=false;
                if(state==2)card.motorPulse=0;
                if(state==3)card.motorSpeedDirty=true;
                if(state==4)card.motorPulseDirty=true;
                if(state==5){card.motorCommandKnown=true;card.motorCommandSuccess=false;}
                renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
                const auto idle=display.pixels;
                for(unsigned column=0;column<3;++column){
                    const auto button=layout.command(column);
                    const auto sample=1+(button.y+8)*480+button.x+button.w/2;
                    assert(idle[sample]==optimized::blend565(colors[column],darkPalette.card,22));
                    renderer.setPressed(card.id,button.x+button.w/2,button.y+button.h/2);
                    assert(renderer.render(snapshot,"",error));
                    assert(display.pixels[sample]==colors[column]);
                    renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
                    assert(display.pixels==idle);
                }
            }
            card=ready;renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
            assert(display.pixels==baseline);
        }
        // Parent card border, title and padding never act as controls and
        // even a forced pressed-card ID cannot recolor their pixels. A switch
        // card is the exception: its whole surface toggles by design.
        if(visual!=ScreenVisualType::SWITCH)
        for(auto point:std::vector<std::pair<int,int>>{{bounds.x+1,bounds.y+1},{bounds.x+25,bounds.y+20},{bounds.x+1,bounds.y+bounds.h/2}}){
            assert(renderer.hitTest(snapshot,point.first,point.second)==-1);
            assert(renderer.tapTarget(snapshot,point.first,point.second,"")==0);
            assert(!renderer.feedbackHitTest(snapshot,point.first,point.second));
            renderer.setPressed(card.id,point.first,point.second);assert(renderer.render(snapshot,"",error));
            assert(display.pixels==baseline);
        }
        std::vector<int> targets;
        for(const auto& button:controls){
            const int x=button.x+button.w/2,y=button.y+button.h/2;
            assert(renderer.hitTest(snapshot,x,y)==0);
            int target=renderer.tapTarget(snapshot,x,y,"");assert(target>0);
            assert(std::find(targets.begin(),targets.end(),target)==targets.end());targets.push_back(target);
            renderer.setPressed(card.id,x,y);assert(renderer.render(snapshot,"",error));
            size_t changed=0;
            for(size_t i=1;i+1<display.pixels.size();++i)if(display.pixels[i]!=baseline[i]){
                ++changed;assert(screenRectContains(button,(i-1)%480,(i-1)/480));
            }
            assert(changed>0);
            renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));assert(display.pixels==baseline);
        }
        card.interactive=false;
        const auto button=controls.front();
        assert(renderer.hitTest(snapshot,button.x+button.w/2,button.y+button.h/2)==-1);
        assert(renderer.tapTarget(snapshot,button.x+button.w/2,button.y+button.h/2,"")==0);
        assert(!renderer.feedbackHitTest(snapshot,button.x+button.w/2,button.y+button.h/2));
    }
    // Numeric step buttons paint at 44x44 and the hit region matches exactly.
    {
        auto snapshot=scene(ScreenVisualType::NUMBER_CONTROL,448,16);
        auto& card=snapshot.cards[0];card.rect={16,16,448,448};card.pending=false;
        card.kind=ScreenCardKind::CONTROL;card.interactive=true;
        const auto bounds=renderer.cardBounds(snapshot,card);
        const int16_t stepTop=bounds.y+31;
        const int16_t executeTop=bounds.y+bounds.h-38;
        assert(stepTop+44<=executeTop-4);
        const auto hit= [&](int x,int y){
            return renderer.numericControlHitTest(snapshot,card,
                static_cast<uint16_t>(x),static_cast<uint16_t>(y));
        };
        assert(hit(bounds.x+10,stepTop)==optimized::NumericControlHit::DECREMENT);
        assert(hit(bounds.x+53,stepTop)==optimized::NumericControlHit::DECREMENT);
        assert(hit(bounds.x+54,stepTop)==optimized::NumericControlHit::NONE);
        assert(hit(bounds.x+bounds.w-54,stepTop)==optimized::NumericControlHit::INCREMENT);
        assert(hit(bounds.x+bounds.w-55,stepTop)==optimized::NumericControlHit::NONE);
        assert(hit(bounds.x+10,stepTop+43)==optimized::NumericControlHit::DECREMENT);
        assert(hit(bounds.x+10,stepTop+44)==optimized::NumericControlHit::NONE);
        renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
        const auto baseline=display.pixels;
        for(bool plus : {false,true}){
            const int16_t bx=plus?bounds.x+bounds.w-54:bounds.x+10;
            renderer.setPressed(card.id,bx+22,stepTop+22);
            assert(renderer.render(snapshot,"",error));
            size_t changed=0;
            for(int y=stepTop;y<stepTop+44;++y)
                for(int x=bx;x<bx+44;++x)
                    if(display.pixels[1+y*480+x]!=baseline[1+y*480+x])++changed;
            assert(changed>0);
            renderer.setPressed(nullptr);assert(renderer.render(snapshot,"",error));
            assert(display.pixels==baseline);
        }
    }
    // One or two real pages occupy the whole footer without phantom tabs.
    for(unsigned count:{1,2}){
        auto snapshot=scene(ScreenVisualType::ACTION);snapshot.pages[0]=snapshot.pages[1];
        snapshot.pageCount=count;snapshot.activePageIndex=0;
        std::strcpy(snapshot.pages[0].id,"home");std::strcpy(snapshot.pages[1].id,"second");
        assert(renderer.navigationCount(snapshot)==count);
        for(int x=0;x<480;++x){
            int expected=x*count/480;
            assert(renderer.pageNavigationHit(snapshot,x,440)==expected);
            assert(renderer.navigationPageIndex(snapshot,expected)==expected);
            assert(renderer.tapTarget(snapshot,x,440,"")==0x1000+expected);
        }
        assert(renderer.navigationPageIndex(snapshot,count)==-1);
    }
}

void preview() {
    auto snapshot = scene(ScreenVisualType::CLOCK);
    snapshot.pageCount = 5; snapshot.activePageIndex = 0; snapshot.cardCount = 4;
    snapshot.pages[0] = snapshot.pages[1]; snapshot.pages[0].firstCard = 0; snapshot.pages[0].cardCount = 4;
    std::strcpy(snapshot.pages[0].title, u8"首页");
    const char* pageTitles[]={u8"首页",u8"趋势",u8"控制",u8"天气",u8"系统"};
    for(unsigned i=0;i<5;++i){std::snprintf(snapshot.pages[i].id,sizeof(snapshot.pages[i].id),"page%u",i);std::strcpy(snapshot.pages[i].title,pageTitles[i]);}
    auto& clock = snapshot.cards[0]; clock.kind=ScreenCardKind::CLOCK; clock.visualType=ScreenVisualType::CLOCK;
    std::strcpy(snapshot.backgroundPresetId,"solid");
    clock.rect={12,8,456,112};std::strcpy(clock.title,u8"日期与时间");clock.iconId[0]=0;
    auto& temp = snapshot.cards[1];temp=snapshot.cards[0];temp.kind=ScreenCardKind::DATA;temp.visualType=ScreenVisualType::VALUE;
    temp.rect={12,130,223,146};std::strcpy(temp.id,"temp");std::strcpy(temp.title,u8"室内温度");std::strcpy(temp.value,"24.6");std::strcpy(temp.unit,u8"℃");std::strcpy(temp.iconId,"temperature");temp.quality=ScreenValueQuality::GOOD;
    auto& humidity=snapshot.cards[2];humidity=temp;humidity.rect={245,130,223,146};std::strcpy(humidity.id,"humidity");std::strcpy(humidity.title,u8"空气湿度");std::strcpy(humidity.value,"58.2");std::strcpy(humidity.unit,"%");std::strcpy(humidity.iconId,"humidity");
    auto& brightness=snapshot.cards[3];brightness={};brightness.kind=ScreenCardKind::SYSTEM;brightness.visualType=ScreenVisualType::SLIDER;
    brightness.rect={12,286,456,88};brightness.numericValue=70;std::strcpy(brightness.id,"brightness");std::strcpy(brightness.title,u8"屏幕亮度");std::strcpy(brightness.systemActionId,"brightness");
    compare(snapshot,"refined-home");
    auto save=[&](const char* name){
        const char* directory=std::getenv("FASTBEE_SCREEN_PREVIEW_DIR");if(!directory)return;
        std::string filename=std::string(directory)+"/"+name+".ppm";FILE* output=std::fopen(filename.c_str(),"wb");assert(output);
        std::fprintf(output,"P6\n480 480\n255\n");
        for(uint16_t pixel:raster<optimized::StripeRenderer>(snapshot,16)){unsigned char rgb[3]={static_cast<unsigned char>(((pixel>>11)&31)*255/31),static_cast<unsigned char>(((pixel>>5)&63)*255/63),static_cast<unsigned char>((pixel&31)*255/31)};assert(std::fwrite(rgb,1,3,output)==3);}std::fclose(output);
    };
    save("screen-home");
    snapshot.cardCount=1;snapshot.pages[2]=snapshot.pages[0];snapshot.pages[2].cardCount=1;snapshot.activePageIndex=2;std::strcpy(snapshot.pages[2].title,u8"控制");
    auto& motor=snapshot.cards[0];motor={};motor.rect={12,8,456,464};motor.kind=ScreenCardKind::CONTROL;motor.visualType=ScreenVisualType::MOTOR_CONTROL;
    std::strcpy(motor.id,"motor");std::strcpy(motor.title,u8"传送电机");motor.motorKnown=true;motor.motorSpeed=500;motor.motorSpeedInput=500;motor.motorPrecision=1;motor.motorPulse=1600;motor.motorPulseInput=1600;
    compare(snapshot,"refined-motor");save("screen-motor");
    snapshot.cardCount=5;snapshot.pages[4]=snapshot.pages[0];snapshot.pages[4].cardCount=5;snapshot.activePageIndex=4;std::strcpy(snapshot.pages[4].title,u8"系统");
    const char* ids[]={"brightness","sleep-time","touch-beep","confirm-idle","sleep"};
    const char* titles[]={u8"屏幕亮度",u8"自动息屏",u8"触摸提示音",u8"操作确认间隔",u8"立即息屏"};
    const ScreenVisualType visuals[]={ScreenVisualType::SLIDER,ScreenVisualType::SELECT,ScreenVisualType::SWITCH,ScreenVisualType::SELECT,ScreenVisualType::ACTION};
    for(int i=0;i<5;++i){auto& card=snapshot.cards[i];card={};card.rect={12,static_cast<uint16_t>(8+i*94),456,88};
        card.kind=ScreenCardKind::SYSTEM;card.visualType=visuals[i];card.interactive=true;card.quality=ScreenValueQuality::GOOD;
        std::strcpy(card.id,ids[i]);std::strcpy(card.systemActionId,ids[i]);std::strcpy(card.title,titles[i]);}
    snapshot.cards[0].numericValue=70;snapshot.cards[1].numericValue=120;snapshot.cards[3].numericValue=60;
    std::strcpy(snapshot.cards[2].value,"true");
    compare(snapshot,"industrial-system");save("screen-system");
}

// Public example dimensions and simulated readings, rendered via the real
// stripe loop. No device credentials, hardware or audio I/O are involved.
void osptekLayout() {
    using Renderer = largefont::StripeRenderer;
    using Kind = ScreenCardKind;
    using Visual = ScreenVisualType;
    ScreenPanelSnapshot snapshot{};
    snapshot.pageCount = 4;
    snapshot.cardCount = 14;
    std::strcpy(snapshot.homePageId, "overview");
    std::strcpy(snapshot.backgroundPresetId, "solid");
    auto page = [&](int index, const char* id, const char* title, int first, int count) {
        auto& p = snapshot.pages[index];
        std::strcpy(p.id, id);
        std::strcpy(p.title, title);
        p.firstCard = first;
        p.cardCount = count;
    };
    page(0, "overview", u8"首页", 0, 4);
    page(1, "voice", u8"语音", 4, 1);
    page(2, "motor", u8"电机", 5, 1);
    page(3, "home", u8"设置", 6, 8);
    auto add = [&](int index, int p, Kind kind, Visual visual, const char* title,
                   ScreenPanelRect rect, const char* binding, const char* value) -> ScreenPanelCardSnapshot& {
        auto& c = snapshot.cards[index];
        std::snprintf(c.id, sizeof(c.id), "sample%d", index);
        std::strcpy(c.pageId, snapshot.pages[p].id);
        std::strcpy(c.title, title);
        c.kind = kind;
        c.visualType = visual;
        c.rect = rect;
        c.interactive = kind == Kind::SYSTEM || kind == Kind::CONTROL;
        c.quality = ScreenValueQuality::GOOD;
        std::strcpy(c.value, value);
        if (kind == Kind::SYSTEM) std::strcpy(c.systemActionId, binding);
        else if (kind == Kind::CONTROL) std::strcpy(c.controlRef, binding);
        else std::strcpy(c.sourceRef, binding);
        return c;
    };
    add(0, 0, Kind::CLOCK, Visual::CLOCK, u8"本地时间", {16,16,216,320}, "", "");
    auto& weather = add(1, 0, Kind::WEATHER, Visual::WEATHER, u8"天气", {248,16,216,320}, "weather.local", "");
    weather.hasWeatherTemperature = true;
    weather.weatherTemperature = @WEATHER_TEMP@;
    std::strcpy(weather.weatherCity, @WEATHER_CITY@);
    std::strcpy(weather.weatherDescription, @WEATHER_DESCRIPTION@);
    std::strcpy(weather.weatherCondition, @WEATHER_CONDITION@);
    add(2, 0, Kind::DATA, Visual::STATUS, u8"网络状态", {16,352,216,112}, "system.network", "connected");
    auto& signal = add(3, 0, Kind::DATA, Visual::VALUE, u8"无线信号", {248,352,216,112}, "system.wifiRssi", "-56");
    std::strcpy(signal.unit, "dBm");
    auto& voice = add(4, 1, Kind::SYSTEM, Visual::ACTION, u8"AI 语音", {8,8,464,464}, "voice-chat", "");
    auto& motor = add(5, 2, Kind::CONTROL, Visual::MOTOR_CONTROL, u8"步进电机 8", {8,8,464,464}, "motor.demo", "");
    motor.motorKnown = motor.motorStationaryConfirmed = motor.motorSoftLimitEnabled = true;
    motor.motorSpeed = motor.motorSpeedInput = 120;
    motor.motorPulse = motor.motorPulseInput = 1600;
    add(6, 3, Kind::SYSTEM, Visual::ACTION, u8"本地录放，不上传", {16,16,448,116}, "local-audio", u8"点击允许本地录放");
    add(7, 3, Kind::SYSTEM, Visual::SLIDER, u8"画面亮度", {16,140,216,96}, "brightness", "").numericValue=70;
    add(11, 3, Kind::SYSTEM, Visual::SLIDER, u8"临时音量", {248,140,216,96}, "volume", "").numericValue=35;
    add(12, 3, Kind::SYSTEM, Visual::SELECT, u8"自动息屏", {16,244,216,96}, "sleep-time", "").numericValue=0;
    add(13, 3, Kind::SYSTEM, Visual::SELECT, u8"操作确认间隔", {248,244,216,96}, "confirm-idle", "").numericValue=60;
    add(8, 3, Kind::SYSTEM, Visual::SWITCH, u8"触摸提示音", {16,348,144,116}, "touch-beep", "true");
    add(9, 3, Kind::SYSTEM, Visual::ACTION, u8"轻触息屏", {168,348,144,116}, "sleep", "");
    add(10, 3, Kind::SYSTEM, Visual::ACTION, u8"重启设备", {320,348,144,116}, "restart", "").requiresConfirmation = true;

    MemoryDisplay display;
    Renderer renderer;
    DisplayConfigParams config{};
    std::strcpy(config.backend,"rgb");
    config.bufferLines = 16;
    String error;
    assert(renderer.begin(&display, config, error));
    assert(renderer.canWakeOnCard(voice, snapshot.pages[1]));
    auto smallVoice = voice;
    smallVoice.rect.h = 160;
    assert(!renderer.canWakeOnCard(smallVoice, snapshot.pages[1]));
    AudioService audio{AudioService::VoicePhase::Ready, ""};
    audio.wakeWord = u8"小蜜蜂";
    const auto frame = [&](const char* name, int index, uint8_t brightness=100) {
        snapshot.activePageIndex = index;
        auto pixels = raster<Renderer>(snapshot, 16, "", false, &audio, brightness);
        equalPixels(raster<Renderer>(snapshot, 480, "", false, &audio, brightness), pixels, name, 16);
        if (const char* directory = std::getenv("FASTBEE_SCREEN_PREVIEW_DIR")) {
            const std::string file = std::string(directory) + "/r24-" + name + "-" + snapshot.themeId + ".ppm";
            FILE* output = std::fopen(file.c_str(), "wb");
            assert(output);
            std::fprintf(output, "P6\n480 480\n255\n");
            for (uint16_t pixel : pixels) {
                std::fputc(((pixel >> 11) & 31) * 255 / 31, output);
                std::fputc(((pixel >> 5) & 63) * 255 / 63, output);
                std::fputc((pixel & 31) * 255 / 31, output);
            }
            assert(std::fclose(output) == 0);
        }
        return pixels;
    };
    std::strcpy(snapshot.themeId, "dark");
    {
        ScreenPanelSnapshot industrial{};
        industrial.pageCount = 1;
        auto& panel = industrial.pages[0];
        panel.logicalWidth = 1024;
        panel.logicalHeight = 600;
        panel.palette = {0x0845, 0x1109, 0xefff, 0x2efb, 15};
        panel.cardCount = industrial.cardCount = 6;
        const char* labels[] = {u8"设备温度", u8"空气湿度", u8"电机转速", u8"网络状态", u8"运行时间", u8"无线信号"};
        const char* readings[] = {"32.8", "58.2", "1450", "connected", "126", "-56"};
        const char* units[] = {"C", "%", "rpm", "", "h", "dBm"};
        for (unsigned i = 0; i < 6; ++i) {
            auto& card = industrial.cards[i];
            card.rect = {static_cast<uint16_t>(14 + i % 3 * 336), static_cast<uint16_t>(14 + i / 3 * 278), 324, 266};
            card.quality = ScreenValueQuality::GOOD;
            std::strcpy(card.title, labels[i]);
            std::strcpy(card.value, readings[i]);
            std::strcpy(card.unit, units[i]);
            if (i < 3) {
                card.visualType = ScreenVisualType::GAUGE;
                card.hasRange = true;
                card.rangeMax = i == 2 ? 2000 : 100;
            }
            if (i == 3) {
                card.visualType = ScreenVisualType::STATUS;
                std::strcpy(card.sourceRef, "system.network");
            }
        }
        industrial.cards[0].hasHighColor = true;
        industrial.cards[0].highAt = 30;
        industrial.cards[0].highColor = 0xfb48;
        {
            MemoryDisplay<1024, 600> display;
            DisplayConfigParams cfg{};
            std::strcpy(cfg.backend, "rgb");
            cfg.bufferLines = 16;
            Renderer probe;
            String error;
            assert(probe.begin(&display, cfg, error));
            auto& first = industrial.cards[0];
            for (uint16_t rotation : {0, 90, 180, 270}) {
                panel.rotation = rotation;
                const auto b = probe.cardBounds(industrial, first);
                assert(b.w > 0 && b.h > 0 && b.x >= 0 && b.y >= 0);
                assert(probe.hitTest(industrial, b.x + b.w / 2, b.y + b.h / 2) == -1);
                first.visualType = ScreenVisualType::LINE;
                assert(probe.hitTest(industrial, b.x, b.y) == 0);
                assert(probe.hitTest(industrial, b.x + b.w - 1, b.y + b.h - 1) == 0);
                assert(probe.hitTest(industrial, b.x + b.w, b.y) == -1);
                assert(probe.hitTest(industrial, b.x, b.y + b.h) == -1);
                assert(probe.hitTest(industrial, b.x, 599) == -1);
                first.visualType = ScreenVisualType::GAUGE;
            }
            panel.rotation = 0;
            probe.end();
        }
        auto pixels = raster<Renderer, 1024, 600>(industrial, 16);
        equalPixels(raster<Renderer, 1024, 600>(industrial, 600), pixels, "industrial-1024", 16);
        industrial.cards[0].unit[0] = 0;
        const auto withoutUnit = raster<Renderer, 1024, 600>(industrial, 16);
        assert(withoutUnit != pixels);
        industrial.cards[0].quality = ScreenValueQuality::OFFLINE;
        const auto offline = raster<Renderer, 1024, 600>(industrial, 16);
        std::strcpy(industrial.cards[0].value, "0");
        equalPixels(raster<Renderer, 1024, 600>(industrial, 16), offline, "offline-gauge", 16);
        assert(std::count(pixels.begin(), pixels.end(), 0xfb48) > 10);
        uint8_t scanline[1024 * 3 + 2] = {};
        scanline[0] = scanline[sizeof(scanline) - 1] = 0xBE;
        const uint16_t primaries[] = {0xf800, 0x07e0, 0x001f, 0xffff};
        assert(!FastBee::Screen::expandRgb565(primaries, 4, scanline + 1, 11));
        assert(scanline[1] == 0);
        assert(FastBee::Screen::expandRgb565(primaries, 4, scanline + 1, 12));
        const uint8_t expected[] = {255,0,0, 0,255,0, 0,0,255, 255,255,255};
        assert(!std::memcmp(scanline + 1, expected, sizeof(expected)));
        for (size_t y = 0; y < 600; ++y) {
            assert(FastBee::Screen::expandRgb565(pixels.data() + 1024 * y, 1024, scanline + 1, 3072));
            for (size_t x = 0; x < 1024; ++x) {
                const uint8_t* rgb = scanline + 1 + 3 * x;
                assert(optimized::rgb565(rgb[0], rgb[1], rgb[2]) == pixels[y * 1024 + x]);
            }
            assert(scanline[0] == 0xBE && scanline[sizeof(scanline) - 1] == 0xBE);
        }
        if (const char* directory = std::getenv("FASTBEE_SCREEN_PREVIEW_DIR")) {
            const std::string file = std::string(directory) + "/r24-industrial-1024.ppm";
            FILE* output = std::fopen(file.c_str(), "wb");
            assert(output);
            std::fprintf(output, "P6\n1024 600\n255\n");
            for (size_t y = 0; y < 600; ++y) {
                assert(FastBee::Screen::expandRgb565(pixels.data() + 1024 * y, 1024, scanline + 1, 3072));
                assert(std::fwrite(scanline + 1, 1, 3072, output) == 3072);
            }
            assert(std::fclose(output) == 0);
        }
    }
    // A populated but stale/failed reading must not leak a previous temperature.
    const auto live = weather;
    weather.quality = ScreenValueQuality::UNKNOWN;
    weather.hasWeatherTemperature = false;
    auto pending = frame("weather-loading", 0);
    weather = live;
    std::strcpy(weather.weatherReason, "network_offline");
    auto offline = frame("weather-offline", 0);
    assert(offline != pending);
    weather.weatherTemperature = -80;
    equalPixels(offline, raster<Renderer>(snapshot, 16), "offline hides stale temperature", 16);
    weather = live;
    weather.quality = ScreenValueQuality::STALE;
    auto stale = frame("weather-stale", 0);
    assert(stale != offline);
    weather.hasWeatherTemperature = false;
    equalPixels(stale, raster<Renderer>(snapshot, 16), "stale hides temperature", 16);
    weather = live;
    display.failRow = 464;
    assert(!renderer.render(snapshot, "", error) && trace.messages == 0);
    display.failRow = -1;
    renderer.toggleNavigation();
    assert(renderer.render(snapshot, "", error) && trace.messages == 0);
    renderer.closeNavigation();
    assert(renderer.render(snapshot, "", error) && trace.messages == 1);
    assert(trace.temperature10 == int(std::lround(double(weather.weatherTemperature) * 10)));
    auto current = raster<Renderer>(snapshot, 16);
    assert(current != stale && current != pending && trace.messages == 1);
    // On a page without sliders, both the clock and the footer must change.
    // Re-render from the same snapshot to check the stripe cache and avoid
    // accumulating the previous frame's attenuation.
    for (unsigned percent : {0,70,100}) {
        auto expected = current;
        scalePictureBrightness(expected.data(),expected.size(),percent);
        if (percent!=100) {
            assert(expected!=current);
            equalPixels(expected,frame(percent ? "brightness-70" : "brightness-min",0,percent),"brightness preview",16);
        }
        const auto before=display.pushes;
        assert(renderer.setPictureBrightness(percent) && renderer.render(snapshot,"",error));
        assert(display.pushes>before && std::equal(expected.begin(),expected.end(),display.pixels.begin()+1));
        const auto changedRows=display.pushes;
        assert(!renderer.setPictureBrightness(percent) && renderer.render(snapshot,"",error));
        assert(display.pushes==changedRows && trace.messages==1);
    }
    std::strcpy(weather.weatherDescription, u8"模拟天气");
    auto changed = raster<Renderer>(snapshot, 16);
    assert(current != changed);
    const auto bounds = renderer.mapRect(weather.rect, snapshot.pages[0]);
    for (int y = 0; y < 480; ++y)
        for (int x = 0; x < 480; ++x)
            if (!screenRectContains(bounds, x, y)) assert(current[y*480+x] == changed[y*480+x]);
    weather = live;
    for (const char* theme : {"dark", "light", "high-contrast"}) {
        std::strcpy(snapshot.themeId, theme);
        const auto palette = largefont::paletteFor(theme);
        for (int active = 0; active < 4; ++active) {
            const auto pixels = frame(snapshot.pages[active].id, active);
            if (active == 3) {
                for (int i = 6; i <= 13; ++i) {
                    const auto box = renderer.cardBounds(snapshot, snapshot.cards[i]);
                    assert(box.y + box.h <= 420 && box.x + box.w <= 480 && box.w >= 100);
                    if (snapshot.cards[i].visualType == Visual::SELECT) {
                        for (bool next : {false, true}) {
                            const auto b = screenSelectButton(box, next);
                            assert(b.w >= 42 && b.h >= 42 && b.y + b.h < box.y + box.h);
                            assert(renderer.hitTest(snapshot, b.x + b.w/2, b.y + b.h/2) == i);
                        }
                        assert(renderer.hitTest(snapshot, box.x + box.w/2, box.y + box.h*3/4) == -1);
                    } else {
                        assert(renderer.hitTest(snapshot, box.x + box.w/2, box.y + box.h*3/4) == i);
                    }
                }
            }
            for (int tab = 0; tab < 4; ++tab) {
                const int x = tab * 120;
                const auto ink = tab == active ? palette.accent : palette.text;
                assert(renderer.pageNavigationHit(snapshot, x + 60, 445) == tab);
                assert(renderer.navigationPageIndex(snapshot, tab) == tab);
                const auto fill = tab == active ? largefont::blend565(ink, palette.card, 32) : palette.card;
                assert(pixels[440*480 + x + 14] == fill);
                int icon = 0, label = 0;
                for (int y = 422; y < 468; ++y)
                    for (int col = x + 16; col < x + 104; ++col)
                        if (pixels[y*480 + col] == ink) (y < 444 ? icon : label)++;
                assert(icon > 12 && label > 50);
            }
        }
    }
    std::strcpy(snapshot.themeId, "dark");
    // Keep extra live weather frames after the first-publication assertions.
    snapshot.pages[0].palette = {0x0845, 0x1109, 0xefff, 0x2efb, 15};
    signal.hasHighColor = true;
    signal.highAt = -60;
    signal.highColor = 0x5fd3;
    frame("palette", 0);
    snapshot.pages[0].palette = {};
    signal.hasHighColor = false;
    audio.handsFree = true;
    frame("handsfree", 1);
    audio.state = AudioService::VoicePhase::Listening;
    frame("listening", 1);
    audio.state = AudioService::VoicePhase::Ready;
    audio.handsFree = false;
    audio.consent = true;
    frame("consent", 1);
    audio.consent = false;
    audio.state = AudioService::VoicePhase::Confirm;
    audio.ticket = 42;
    audio.answer = u8"打开「客厅灯」？\n请核对设备名称";
    frame("confirmation", 1);
    audio.state = AudioService::VoicePhase::Ready;
    audio.ticket = 0;
    audio.answer = "";
    // The non-audio S3 uses the same dimensions, no active motor binding.
    const auto saved = snapshot;
    page(1, "status", u8"状态", 14, 3);
    snapshot.cardCount = 17;
    auto& uptime = add(14, 1, Kind::DATA, Visual::VALUE, u8"运行时间", {16,16,216,168}, "system.uptime", "3600");
    std::strcpy(uptime.unit, "s");
    auto& memory = add(15, 1, Kind::DATA, Visual::VALUE, u8"可用内存", {248,16,216,168}, "system.freeHeap", "124180");
    std::strcpy(memory.unit, "B");
    auto& chart = add(16, 1, Kind::CHART, Visual::LINE, u8"信号趋势", {16,200,448,264}, "system.wifiRssi", "");
    std::strcpy(chart.unit, "dBm");
    chart.historyCount = 10;
    const int samples[] = {-69,-65,-66,-63,-59,-61,-58,-60,-54,-56};
    for (int i = 0; i < 10; ++i) {
        chart.history[i].sequence = i + 1;
        chart.history[i].uptimeMs = 60000 + i * 30000;
        chart.history[i].value = samples[i];
    }
    motor = {};
    add(5, 2, Kind::CONTROL, Visual::MOTOR_CONTROL, u8"步进电机", {8,8,464,464}, "", "").interactive=false;
    std::strcpy(motor.error, "binding_unconfigured");
    add(6, 3, Kind::SYSTEM, Visual::SLIDER, u8"屏幕亮度", {16,16,448,144}, "brightness", "").numericValue=70;
    snapshot.pages[3].cardCount = 6;
    add(7, 3, Kind::SYSTEM, Visual::SELECT, u8"自动息屏", {16,176,216,136}, "sleep-time", "").numericValue=120;
    add(11, 3, Kind::SYSTEM, Visual::SELECT, u8"操作确认间隔", {248,176,216,136}, "confirm-idle", "").numericValue=60;
    for (int i=8;i<=10;++i) { snapshot.cards[i].rect.y=328; snapshot.cards[i].rect.h=136; }
    frame("waveshare", 0);
    frame("status", 1);
    frame("unbound", 2);
    frame("settings", 3);
    snapshot = saved;
    // Existing three-page deployments keep their original ordering and bounds.
    snapshot.pageCount = 3;
    auto oldAudio = snapshot.pages[3];
    oldAudio.cardCount = 3;
    std::strcpy(oldAudio.title, u8"本地录放");
    add(6, 3, Kind::SYSTEM, Visual::ACTION, u8"本地录放，不上传", {10,10,460,180}, "local-audio", u8"点击允许本地录放");
    add(7, 3, Kind::SYSTEM, Visual::SWITCH, u8"触摸提示音", {10,200,225,148}, "touch-beep", "true");
    add(8, 3, Kind::SYSTEM, Visual::ACTION, u8"轻触息屏", {245,200,225,148}, "sleep", "");
    snapshot.pages[0] = snapshot.pages[1];
    snapshot.pages[1] = oldAudio;
    std::strcpy(snapshot.homePageId, "voice");
    frame("legacy-voice", 0);
    frame("legacy-home", 1);
    frame("legacy-motor", 2);
}

void faults() {
    auto snapshot = scene(ScreenVisualType::VALUE, 132, 80);
    MemoryDisplay display; optimized::StripeRenderer renderer;
    DisplayConfigParams config{}; config.bufferLines = 16; String error;
    assert(renderer.begin(&display, config, error));
    assert(renderer.render(snapshot, "", error));
    const auto normal = display.pixels;
    assert(renderer.render(snapshot, "", error, optimized::SCREEN_FAULT_TOUCH));
    const auto touchFault = display.pixels;
    assert(touchFault != normal);
    assert(renderer.render(snapshot, "", error, optimized::SCREEN_FAULT_RENDER_RETRY));
    const auto renderFault = display.pixels;
    assert(renderFault != normal && renderFault != touchFault);
    assert(renderer.render(snapshot, "", error,
        static_cast<uint8_t>(optimized::SCREEN_FAULT_RENDER_RETRY | optimized::SCREEN_FAULT_TOUCH)));
    const auto both = display.pixels;
    assert(both != normal && both != touchFault && both != renderFault);
    assert(renderer.render(snapshot, "", error));
    assert(display.pixels == normal);
    // The strip is a warning-colored 12px label at the top-right corner.
    const auto palette = optimized::paletteFor("dark");
    bool foundWarning = false;
    for (int y = 4; y < 16 && !foundWarning; ++y)
        for (int x = 480 - 108; x < 480 - 8; ++x)
            if (touchFault[1 + y * 480 + x] == palette.warning) { foundWarning = true; break; }
    assert(foundWarning);
    snapshot.pages[1].palette = {palette.warning, palette.warning, palette.warning, palette.warning, 15};
    renderer.toggleNavigation();
    assert(renderer.render(snapshot, "", error, optimized::SCREEN_FAULT_TOUCH));
    for (int y = 2; y < 18; ++y)
        for (int x = 480 - 8 - 48; x < 480 - 8; ++x)
            assert(display.pixels[1 + y * 480 + x] == touchFault[1 + y * 480 + x]);
}


void ellipsis() {
    const char* longLabel = "室内温度设定值与回读对比";
    auto frame = [](const char* value, uint16_t maxWidth, uint8_t scale) {
        std::vector<uint16_t> guard(480 * 480 + 2, 0xBEEF);
        {
            optimized::StripeCanvas canvas(guard.data() + 1, 480, 480, 0, 480);
            canvas.clear(0);
            canvas.text(10, 100, value, 0x7E3F, maxWidth, scale);
        }
        assert(guard.front() == 0xBEEF && guard.back() == 0xBEEF);
        return std::vector<uint16_t>(guard.begin() + 1, guard.end() - 1);
    };
    for (uint8_t scale : {1, 2}) {
        const int unit = 12 * scale;
        char ellipsisText[4];
        ellipsisText[0] = char(0xE2); ellipsisText[1] = char(0x80);
        ellipsisText[2] = char(0xA6); ellipsisText[3] = 0;
        const auto solo = frame(ellipsisText, 480, scale);
        size_t soloInk = 0;
        for (int gy = 100; gy < 100 + unit; ++gy)
            for (int gx = 10; gx < 10 + unit; ++gx)
                if (solo[gy * 480 + gx]) ++soloInk;
        assert(soloInk > 0); // the U+2026 glyph really renders from this font
        const uint16_t fitsWidth = static_cast<uint16_t>(10 + unit * 12);
        const auto fits = frame(longLabel, fitsWidth, scale);
        for (uint16_t width : {static_cast<uint16_t>(10 + unit * 3),
                               static_cast<uint16_t>(10 + unit * 7)}) {
            const auto cut = frame(longLabel, width, scale);
            assert(cut != fits);
            // Ink never crosses the requested width bound.
            for (size_t i = 0; i < cut.size(); ++i)
                if (cut[i]) assert(int(i % 480) < 10 + int(width));
            // The freed last slot is the previous glyph with the U+2026
            // glyph OR-ed over it (font mode 1 draws transparently).
            const int slot = 10 + (int(width) - 10) / unit * unit - unit;
            const int glyphs = (int(width) - 10) / unit;
            char prefixValue[40] = {};
            std::strncpy(prefixValue, longLabel, static_cast<size_t>(glyphs) * 3);
            const auto prefix = frame(prefixValue, 480, scale);
            for (int gy = 100; gy < 100 + unit; ++gy)
                for (int gx = 0; gx < unit; ++gx)
                    assert(cut[gy * 480 + slot + gx] ==
                           uint16_t(prefix[gy * 480 + slot + gx] | solo[gy * 480 + 10 + gx]));
            // A label that fits keeps its final character instead.
            const int fitSlot = 10 + unit * 11;
            bool differsFromEllipsis = false;
            for (int gy = 100; gy < 100 + unit && !differsFromEllipsis; ++gy)
                for (int gx = 0; gx < unit; ++gx)
                    if (fits[gy * 480 + fitSlot + gx] != solo[gy * 480 + 10 + gx])
                        { differsFromEllipsis = true; break; }
            assert(differsFromEllipsis);
        }
    }
}

void historySelect() {
    auto snapshot = scene(ScreenVisualType::LINE, 300, 8);
    auto& card = snapshot.cards[0];
    card.kind = ScreenCardKind::DATA;
    card.interactive = false;  // panel config never marks trend cards interactive
    card.pending = false;
    card.precision = 2;
    std::strcpy(card.unit, "C");
    const double samples[] = {3, 9, 4, 18, 22, 8, 15, 27, 12, 6};
    for (int i = 0; i < 10; ++i) {
        card.history[i].value = samples[i];
        card.history[i].sequence = 101 + i;
        card.history[i].uptimeMs = 10000U + i * 30000U;
        card.history[i].epochMs = 1790000000000ULL + i * 30000ULL;
    }
    MemoryDisplay display; optimized::StripeRenderer renderer;
    DisplayConfigParams config{}; config.bufferLines = 16; String error;
    assert(renderer.begin(&display, config, error));
    const auto bounds = renderer.cardBounds(snapshot, card);
    const int16_t plotX = bounds.x + 48, plotW = bounds.w - 62;
    assert(plotW >= 20);
    // Tap routing: the chart answers taps without being interactive, so the
    // existing gesture state machine reaches the selection branch.
    assert(renderer.hitTest(snapshot, bounds.x + bounds.w / 2, bounds.y + bounds.h / 2) == 0);
    assert(renderer.tapTarget(snapshot, bounds.x + bounds.w / 2, bounds.y + bounds.h / 2, "") > 0);
    assert(renderer.actionHitTest(snapshot, card, bounds.x + 30, bounds.y + 60));
    // Uptime is evenly spaced (30s), so the dots spread linearly; a tap on
    // each dot's pixel x selects exactly that sample (10/10 individually).
    const auto axis = optimized::StripeRenderer::historyAxis(card);
    assert(axis.uptime && axis.epoch);
    for (uint8_t i = 0; i < 10; ++i) {
        const double fraction = static_cast<double>(i) / 9;
        const int16_t pointX = static_cast<int16_t>(plotX + fraction * plotW);
        assert(renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(pointX)) == i);
        assert(renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(pointX + 5)) == i);
        assert(renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(pointX - 5)) == i);
    }
    // Between neighbours the nearer dot wins; an exact midpoint is a tie that
    // keeps the left sample.
    for (uint8_t i = 0; i < 9; ++i) {
        const int16_t midX = static_cast<int16_t>(plotX + ((i + 0.5) / 9) * plotW);
        const int picked = renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(midX));
        assert(picked == i || picked == i + 1);
    }
    // No usable clock: positions fall back to sample order, still even.
    for (auto& point : card.history) { point.uptimeMs = 10000; point.epochMs = 0; }
    assert(!optimized::StripeRenderer::historyAxis(card).epoch);
    for (uint8_t i = 0; i < 10; ++i)
        assert(renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(
            static_cast<int16_t>(plotX + (static_cast<double>(i) / 9) * plotW))) == i);
    // Epoch-only axis (uptime discontinuity): position follows wall clock.
    for (int i = 0; i < 10; ++i) {
        card.history[i].uptimeMs = i == 5 ? 999U : 10000U + i * 30000U;
        card.history[i].epochMs = 1790000000000ULL + i * 30000ULL;
    }
    const auto epochAxis = optimized::StripeRenderer::historyAxis(card);
    assert(epochAxis.epoch && !epochAxis.uptime);
    for (uint8_t i = 0; i < 10; ++i)
        assert(renderer.historyTapIndex(card, bounds, static_cast<uint16_t>(
            static_cast<int16_t>(plotX + (static_cast<double>(i) / 9) * plotW))) == i);
    // Restore the primary uptime axis for the rendering checks below.
    for (int i = 0; i < 10; ++i) card.history[i].uptimeMs = 10000U + i * 30000U;

    auto band = [](const std::vector<uint16_t>& pixels, int y0, int y1) {
        return std::vector<uint16_t>(pixels.begin() + y0 * 480, pixels.begin() + y1 * 480);
    };
    // Selecting a point changes what the detail row reads; all ten points
    // produce pairwise distinct detail rows.
    const int16_t detailTop = bounds.y + bounds.h - 24, detailBottom = bounds.y + bounds.h - 6;
    const auto unselected = raster<optimized::StripeRenderer>(snapshot, 16);
    std::vector<std::vector<uint16_t>> detailRows;
    for (uint8_t i = 0; i < 10; ++i) {
        card.selectedHistorySequence = card.history[i].sequence;
        const auto frame = raster<optimized::StripeRenderer>(snapshot, 16);
        assert(i != 0 || frame != unselected);
        const auto row = band(frame, detailTop, detailBottom);
        for (const auto& previous : detailRows) assert(previous != row);
        detailRows.push_back(row);
    }
    // The top Y tick carries the unit; the middle tick must not change when
    // the unit is removed.
    const int16_t topTick = bounds.y + 30, midTick = bounds.y + 35 + (bounds.h - 91) / 2 - 5;
    std::strcpy(card.unit, "C");
    const auto withUnit = raster<optimized::StripeRenderer>(snapshot, 16);
    std::strcpy(card.unit, "");
    const auto withoutUnit = raster<optimized::StripeRenderer>(snapshot, 16);
    assert(band(withUnit, topTick, topTick + 12) != band(withoutUnit, topTick, topTick + 12));
    assert(band(withUnit, midTick, midTick + 12) == band(withoutUnit, midTick, midTick + 12));
    // Tick precision follows card.precision instead of being clamped to 1.
    std::strcpy(card.unit, "C");
    card.precision = 0;
    const auto wholeTicks = raster<optimized::StripeRenderer>(snapshot, 16);
    card.precision = 2;
    const auto hundredthTicks = raster<optimized::StripeRenderer>(snapshot, 16);
    assert(band(wholeTicks, topTick, topTick + 12) != band(hundredthTicks, topTick, topTick + 12));
    assert(band(wholeTicks, midTick, midTick + 12) != band(hundredthTicks, midTick, midTick + 12));
    compare(snapshot, "history-selected-precision-unit");
}

// F3 large-font tiers: the wqy16 build ("largefont" namespace, compiled with
// FASTBEE_SCREEN_LARGE_FONT=1) switches the card value to tier 3 (32px
// wqy16 X2) and the title to tier 4 (16px wqy16 native) at rect.h>=120,
// while the default build degrades those requests to the wqy12 tiers.
void largeFont() {
    // mapRect scales logical rows into the 408-row content area; pin the
    // page logical height so the card heights below are physical pixels.
    const auto physical = [](ScreenPanelSnapshot snapshot) {
        snapshot.pages[1].logicalHeight = 408;
        return snapshot;
    };
    // Value tier threshold: identical pixels below 120, different at 120.
    for (int h : {119, 120}) {
        auto snapshot = physical(scene(ScreenVisualType::VALUE, h, 60));
        snapshot.cards[0].pending = false;
        const auto small = raster<optimized::StripeRenderer>(snapshot, 16);
        const auto large = raster<largefont::StripeRenderer>(snapshot, 16);
        if (h == 119) equalPixels(small, large, "value-tier-below-threshold", 16);
        else assert(small != large);
    }
    // Title tier in isolation: STATUS cards draw no drawValue, so only the
    // title can differ when it switches to the 16px face at rect.h>=120.
    for (int h : {119, 120}) {
        auto snapshot = physical(scene(ScreenVisualType::STATUS, h, 60));
        snapshot.cards[0].pending = false;
        const auto small = raster<optimized::StripeRenderer>(snapshot, 16);
        const auto large = raster<largefont::StripeRenderer>(snapshot, 16);
        if (h == 119) equalPixels(small, large, "title-tier-below-threshold", 16);
        else assert(small != large);
    }
    // The 32px face spans multiple stripes: every stripe height, including
    // the 16-line production one, must reproduce the full-frame reference.
    auto snapshot = physical(scene(ScreenVisualType::VALUE, 160, 60));
    snapshot.cards[0].pending = false;
    const auto wanted = raster<largefont::StripeRenderer>(snapshot, 480);
    for (int lines : {480, 1, 7, 16, 31})
        equalPixels(wanted, raster<largefont::StripeRenderer>(snapshot, lines), "large-font-stripes", lines);
    // Tier 3 lays down more ink than the 24px wqy12 X2 tier.
    const auto small = raster<optimized::StripeRenderer>(snapshot, 16);
    const auto textColor = optimized::paletteFor("dark").text;
    const auto ink = [&](const std::vector<uint16_t>& pixels) {
        return std::count(pixels.begin(), pixels.end(), textColor);
    };
    assert(ink(wanted) > ink(small));
}

void voice() {
    using Phase = AudioService::VoicePhase;
    auto snapshot = scene(ScreenVisualType::ACTION, 380, 8);
    snapshot.pages[1].logicalWidth = 480;
    snapshot.pages[1].logicalHeight = 408;
    auto& card = snapshot.cards[0];
    card.kind = ScreenCardKind::SYSTEM;
    card.pending = false;
    card.rect = {10, 8, 460, 380};
    std::strcpy(card.systemActionId, "voice-chat");
    std::strcpy(card.title, u8"车间语音");
    AudioService audio{Phase::Ready, ""};
    const auto ready = raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio);
    for (auto phase : {Phase::Disabled, Phase::Unpaired, Phase::Pair, Phase::Opening, Phase::Ready,
                       Phase::Starting, Phase::Recording, Phase::Sending, Phase::Speaking, Phase::Closing,
                       Phase::Muted, Phase::Failed, Phase::Bound, Phase::Offline, Phase::Retry,
                       Phase::TimedOut, Phase::Cancelled, Phase::Listening, Phase::HandsFreeRecording}) {
        audio.state = phase;
        const auto frame = raster<optimized::StripeRenderer>(snapshot, 17, "", false, &audio);
        equalPixels(raster<unculled::StripeRenderer>(snapshot, 480, "", false, &audio), frame, "voice-phase", 17);
        if (phase != Phase::Ready) assert(frame != ready);
    }
    audio.state = Phase::Recording;
    const auto full = raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio);
    audio.remaining = 4001;
    assert(full == raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio));
    audio.remaining = 4000;
    assert(full != raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio));
    audio.state = Phase::Unpaired;
    const auto connected = raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio);
    audio.address = "";
    assert(connected != raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio));
    audio.state = Phase::Ready;
    audio.answer = u8"这是一段中文回答，第二行和第三行应当正常显示。系统正在运行，设备状态良好。";
    const auto longAnswer = raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio);
    equalPixels(raster<unculled::StripeRenderer>(snapshot, 480, "", false, &audio),
                longAnswer, "voice-answer", 16);
    audio.textOnly = true;
    assert(longAnswer != raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio));
    audio.textOnly = false;
    audio.answer = u8"这是一段中文回答，第二行和第三行应当正常显示。系统正在运行，设备状态不同。";
    const auto changed = raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio);
    assert(longAnswer != changed); // The differing bytes are beyond the old 65-byte card value.
    std::strcpy(card.title, u8"设备问答");
    assert(changed != raster<optimized::StripeRenderer>(snapshot, 16, "", false, &audio));
    MemoryDisplay display;
    optimized::StripeRenderer renderer;
    DisplayConfigParams config{};
    config.bufferLines = 16;
    String error;
    assert(renderer.begin(&display, config, error));
    assert(renderer.updateVoice(audio));
    auto savedText = audio.answer;
    std::string extended;
    for(int i=0;i<20;++i) extended+=u8"请看这段较长的回答。";
    std::string book;
    for (unsigned i=0; i<4; ++i) book += extended;
    audio.answer=book.c_str();
    assert(renderer.updateVoice(audio));
    size_t pages=0, previous=0;
    do {
        assert(renderer.voiceAnswerTap({0,0,460,360}, 100,100));
        assert(++pages < 20);
        assert(!renderer._voiceOffset || renderer._voiceOffset > previous);
        previous=renderer._voiceOffset;
        renderer.updateVoice(audio);
    } while (renderer._voiceOffset);
    assert(pages>2);
    audio.answer=extended.c_str();
    audio.state=Phase::Listening;
    assert(renderer.updateVoice(audio) && renderer.handsFreeActive() && renderer.voiceBusy());
    assert(strlen(renderer._voiceAnswer)==extended.size());
    const auto follow=raster<largefont::StripeRenderer>(snapshot,16,"",false,&audio);
    audio.state=Phase::HandsFreeRecording;
    assert(renderer.updateVoice(audio) && renderer.handsFreeActive());
    assert(follow!=raster<largefont::StripeRenderer>(snapshot,16,"",false,&audio));
    audio.answer=savedText;
    audio.state=Phase::Ready;
    assert(renderer.updateVoice(audio) && !renderer.handsFreeActive());
    const auto button = renderer.voiceButton(renderer.cardBounds(snapshot, card));
    assert(button.h >= 72);
    const auto bounds = renderer.cardBounds(snapshot, card);
    const int left = button.x + 30, right = button.x + button.w - 30;
    const int center = button.x + button.w / 2, y = button.y + button.h / 2;
    assert(renderer.voiceChoice(bounds, right, y) == 0);
    const auto toggle = renderer.handsFreeButton(bounds);
    const int tx = toggle.x + toggle.w/2, ty = toggle.y + toggle.h/2;
    assert(toggle.h >= 44 && toggle.y + toggle.h < button.y);
    assert(renderer.hitTest(snapshot, tx, ty) < 0);
    assert(!renderer.updateHandsFree(false, true, true, u8"小蜜蜂"));
    // An admission failure must be visible even without a learned wake word.
    const auto plain = raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio);
    audio.notice = u8"未开始录音，松开后重按";
    assert(renderer.updateHandsFree(false, false, false, nullptr, audio.notice));
    assert(renderer.showVoiceNotice() && renderer.hitTest(snapshot, center, y) == 0);
    const auto refused = raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio);
    assert(plain != refused);
    equalPixels(refused, raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio),
                "manual-retry", 16);
    audio.notice = nullptr;
    assert(renderer.updateHandsFree(false, false, false, nullptr));
    equalPixels(plain, raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio),
                "manual-retry-clear", 16);
    audio.wakeWord = u8"小蜜蜂";
    assert(renderer.updateHandsFree(true, false, false, audio.wakeWord));
    assert(!renderer.updateHandsFree(true, false, false, audio.wakeWord));
    assert(renderer.handsFreeChoice(bounds, tx, ty) == 3);
    assert(renderer.handsFreeChoice(bounds, toggle.x - 1, ty) == 0);
    assert(renderer.handsFreeChoice(bounds, right, y) == 0);
    assert(renderer.hitTest(snapshot, tx, ty) == 0 && renderer.hitTest(snapshot, center, y) == 0);
    const auto off = raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio);
    audio.consent = true;
    assert(renderer.updateHandsFree(true, false, true, audio.wakeWord));
    assert(!renderer.voiceChoiceTicket() && renderer.voiceChoice(bounds, right, y) == 0);
    assert(renderer.handsFreeChoice(bounds, tx, ty) == 0 && renderer.hitTest(snapshot, tx, ty) < 0);
    assert(renderer.handsFreeChoice(bounds, left, y) == 1);
    assert(renderer.handsFreeChoice(bounds, right, y) == 2);
    assert(renderer.hitTest(snapshot, left, y) == 0 && renderer.hitTest(snapshot, right, y) == 0);
    assert(renderer.hitTest(snapshot, center, y) < 0);
    assert(renderer.handsFreeChoice({10, 8, 319, 380}, left, y) == 0);
    assert(renderer.handsFreeChoice({30, 8, 460, 380}, right, y) == 0);
    const ScreenPixelRect minimum{0, 0, 320, 230};
    const auto consentButton = renderer.voiceChoiceButton(minimum, true);
    assert(renderer.handsFreeChoice(minimum, consentButton.x + 1, consentButton.y + 1) == 2);
    renderer.toggleNavigation();
    assert(!renderer.handsFreeChoice(bounds, right, y));
    renderer.toggleNavigation();
    const auto consent = raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio);
    assert(consent != off);
    audio.answer = u8"旧回答不得盖住免提确认";
    equalPixels(consent, raster<largefont::StripeRenderer>(snapshot, 13, "", false, &audio),
                "hands-free-consent", 13);
    audio.answer = savedText;
    audio.consent = false;
    audio.handsFree = true;
    assert(renderer.updateHandsFree(true, true, false, audio.wakeWord));
    assert(renderer.handsFreeChoice(bounds, tx, ty) == 4 && renderer.hitTest(snapshot, center, y) == 0);
    const auto on = raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio);
    assert(on != consent && on != off);
    equalPixels(on, raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio), "hands-free-on", 16);
    audio.notice = u8"免提未启动，请稍后重试";
    assert(renderer.updateHandsFree(true, true, false, audio.wakeWord, audio.notice));
    assert(on != raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio));
    for (auto priority : {Phase::Retry, Phase::Confirm, Phase::Recording, Phase::Listening}) {
        audio.state = priority;
        audio.ticket = priority == Phase::Confirm ? 84 : 0;
        audio.answer = priority == Phase::Confirm ? u8"步进电机正转？" : u8"可用内存不足";
        assert(renderer.updateVoice(audio) && !renderer.showVoiceNotice());
        const auto withNotice = raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio);
        audio.notice = nullptr;
        equalPixels(withNotice, raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio),
                    "manual-notice-priority", 16);
        audio.notice = u8"已取消收音，松开后再按";
    }
    audio.state = Phase::Ready;
    audio.answer = savedText;
    assert(renderer.updateVoice(audio));
    audio.notice = nullptr;
    assert(renderer.updateHandsFree(true, true, false, audio.wakeWord));
    assert(!renderer._handsFreeNotice[0]);
    for (auto busy : {Phase::Unpaired, Phase::Listening, Phase::HandsFreeRecording, Phase::Recording, Phase::Sending}) {
        audio.state = busy;
        assert(renderer.updateVoice(audio));
        assert(!renderer.handsFreeChoice(bounds, tx, ty) && renderer.hitTest(snapshot, tx, ty) < 0);
    }
    assert(renderer.updateHandsFree(true, false, true, audio.wakeWord));
    audio.wakeWord = nullptr;
    audio.handsFree = false;
    audio.state = Phase::Confirm;
    audio.answer = u8"打开客厅灯？\n请核对设备名称";
    assert(renderer.updateVoice(audio));
    assert(renderer.voiceChoice(bounds, right, y) == 0);
    audio.ticket = 53;
    assert(renderer.updateVoice(audio) && renderer.voiceChoiceTicket() == 53);
    assert(!renderer.handsFreeChoice(bounds, right, y));
    assert(renderer.updateHandsFree(false, false, false, nullptr));
    assert(renderer.voiceChoice(bounds, left, y) == 1);
    assert(renderer.voiceChoice(bounds, right, y) == 2);
    assert(renderer.voiceChoice(bounds, center, y) == 0);
    assert(renderer.voiceChoice(bounds, right, button.y - 1) == 0);
    assert(renderer.voiceChoice(bounds, right, button.y + button.h) == 0);
    assert(renderer.hitTest(snapshot, right, y) == 0 && renderer.hitTest(snapshot, left, y) == 0);
    assert(renderer.hitTest(snapshot, center, y) < 0);
    const auto question = raster<optimized::StripeRenderer>(snapshot, 13, "", false, &audio);
    equalPixels(raster<unculled::StripeRenderer>(snapshot, 480, "", false, &audio),
                question, "voice-choice", 13);
    assert(question != ready);
    audio.remaining = 14999;
    assert(renderer.updateVoice(audio) && renderer._voiceSeconds == 15);
    audio.remaining = 14001;
    assert(!renderer.updateVoice(audio));
    audio.remaining = 14000;
    assert(renderer.updateVoice(audio) && renderer._voiceSeconds == 14);
    auto clipped = bounds;
    clipped.x = -1;
    assert(!renderer.voiceChoice(clipped, right, y));
    audio.answer = u8"打开「龘」？";
    assert(renderer.updateVoice(audio));
    assert(renderer.voiceChoice(bounds, right, y) == 0);
    assert(renderer.voiceChoice(bounds, left, y) == 1);
    for (auto prompt : {u8"步进电机正转？\n正反转和停止 60 秒内免确认",
                        u8"步进电机反转？\n正反转和停止 600 秒内免确认",
                        u8"停止步进电机？\n正反转和停止 15 秒内免确认",
                        u8"将音量调到 50%？\n同一设备 60 秒内免确认",
                        u8"打开「客厅灯」？\n同一设备 60 秒内免确认"}) {
        audio.answer = prompt;
        assert(renderer.updateVoice(audio));
        assert(renderer.voiceChoice(bounds, right, y) == 2 && renderer.voiceChoice(bounds, left, y) == 1);
        equalPixels(raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio),
                    raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio), "voice-control", 16);
    }
    for (auto prompt : {u8"打开「客厅灯」？", u8"将音量调到 50%？", u8"查看 MQTT 连接状态？",
                        u8"查看本机可用内存？", u8"查看 WiFi 信号？", u8"预览草案：温度高于30度打开风扇"}) {
        audio.answer = prompt;
        assert(renderer.updateVoice(audio));
        assert(renderer.voiceChoice(bounds, right, y) == 2);
    }
    audio.ticket = 54;
    assert(renderer.updateVoice(audio) && renderer.voiceChoiceTicket() == 54);
    audio.answer = u8"打开卧室灯？\n请核对设备名称";
    assert(question != raster<optimized::StripeRenderer>(snapshot, 13, "", false, &audio));
    audio.answer = "";
    assert(renderer.updateVoice(audio));
    assert(renderer.hitTest(snapshot, right, y) < 0 && renderer.hitTest(snapshot, left, y) == 0);
    audio.answer = u8"第一行\n第二行\n第三行\n第四行";
    assert(renderer.updateVoice(audio));
    card.rect = {10, 8, 180, 148};
    const auto small = renderer.cardBounds(snapshot, card);
    const auto half = renderer.voiceButton(small);
    assert(renderer.voiceChoice(small, half.x + 15, half.y + 15) == 1);
    assert(renderer.voiceChoice(small, half.x + half.w - 15, half.y + 15) == 0);
    equalPixels(raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio),
                raster<largefont::StripeRenderer>(snapshot, 16, "", false, &audio), "voice-choice-small", 16);
    card.rect = {10, 8, 172, 140};
    assert(renderer.hitTest(snapshot, 115, 96) < 0);
    card.rect = {10, 8, 460, 380};
    audio.ticket = 0;
    audio.answer = u8"这是一段中文回答，第二行和第三行应当正常显示。系统正在运行，设备状态不同。";
    audio.state = Phase::Speaking;
    assert(renderer.updateVoice(audio) && renderer.speaking() && !renderer.voiceCanPress());
    assert(renderer.hitTest(snapshot, button.x + 24, button.y + 24) == 0);
    for (auto disabled : {Phase::Unpaired, Phase::Offline, Phase::Sending}) {
        audio.state = disabled;
        assert(renderer.updateVoice(audio));
        assert(renderer.hitTest(snapshot, button.x + 24, button.y + 24) < 0);
    }
    audio.state = Phase::Ready;
    assert(renderer.updateVoice(audio));
    for (auto w : {179, 180, 320, 460}) {
        for (auto h : {96, 147, 148, 380}) {
            card.rect.w = w;
            card.rect.h = h;
            const auto r = renderer.cardBounds(snapshot, card);
            const int cx = r.x + r.w / 2;
            if (w >= 180 && h >= 148) {
                const auto button = renderer.voiceButton(r);
                assert(renderer.hitTest(snapshot, cx, button.y + button.h/2) == 0);
                assert(renderer.hitTest(snapshot, cx, button.y - 1) < 0);
                assert(renderer.hitTest(snapshot, cx, button.y + button.h) < 0);
                assert(renderer.hitTest(snapshot, button.x - 1, button.y + 10) < 0);
            } else {
                assert(renderer.hitTest(snapshot, cx, r.y + r.h/2 + 4) == 0);
            }
            const auto whole = raster<largefont::StripeRenderer>(snapshot, 480, "", false, &audio);
            for (int stripe : {13, 16})
                equalPixels(whole, raster<largefont::StripeRenderer>(snapshot, stripe, "", false, &audio),
                            "voice-size-" + std::to_string(w) + "x" + std::to_string(h), stripe);
        }
    }
    assert(renderer.updateHandsFree(true, true, false, u8"小蜜蜂", u8"免提未启动"));
    renderer.clearVoice();
    assert(!renderer._wakeWord[0] && !renderer._handsFreeNotice[0] && !renderer._handsFreeEnabled);
    assert(!renderer._voiceAnswer[0] && renderer._voicePhase == Phase::Disabled && !renderer.voiceChoiceTicket());
}

int main(int argc, char** argv) {
    static_assert(sizeof(u8g2_uint_t) == 2, "480px requires 16-bit U8g2 coordinates");
    assert(argc == 2);
    const std::string group = argv[1];
    if (group == "visuals") visuals();
    else if (group == "weather") weather();
    else if (group == "geometry") geometry();
    else if (group == "primitives") primitives();
    else if (group == "sensitivity") sensitivity();
    else if (group == "labels") labels();
    else if (group == "themes") themes();
    else if (group == "bars") bars();
    else if (group == "preview") preview();
    else if (group == "osptek") osptekLayout();
    else if (group == "navigation-history") navigationHistory();
#if FASTBEE_SCREEN_LVGL
    else if (group == "lvgl-reentry") {
        desktopPressure(480);
        desktopPressure(1024);
        desktopReentry(480,480);
        desktopReentry(1024,600);
    }
#endif
    else if (group == "landscape") {
        landscape(57,91); landscape(317,231); landscape(480,480); landscape(1024,600);
    }
    else if (group == "wallpaper-switch") {
        wallpaperSwitches<480,480>("S3-F8R8",ScreenPhoto::maxWidth(false,0xb0000),5760);
        wallpaperSwitches<480,480>("S3-F16R8",ScreenPhoto::maxWidth(false,0x1f0000),8448);
        wallpaperSwitches<1024,600>("P4",ScreenPhoto::maxWidth(true,0x1f0000),12480);
    }
    else if (group == "desktop") {
        desktop<320,240>(); desktop<480,480>(); desktop<480,480>(4); desktop<800,480>(); desktop<1024,600>();
    }
    else if (group == "control-targets") controlTargets();
    else if (group == "faults") faults();
    else if (group == "ellipsis") ellipsis();
    else if (group == "history-select") historySelect();
    else if (group == "large-font") largeFont();
    else if (group == "voice") voice();
    else return 3;
    assert(allocations.empty());
    std::printf("%s raster comparisons passed (%zu pixel comparisons)\n", group.c_str(), comparisons);
}
'''


if __name__ == "__main__":
    unittest.main()
