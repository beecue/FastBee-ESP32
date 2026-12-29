"""Compose an isolated T08 application from the verified T07 and T05 implementations."""
from pathlib import Path
import json
import shutil
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "network"))
import build_network as net
from build_network import ROOT, entry, directory, panel
from hosted import substitute

T07 = directory("jc1060-20261227-1903") / "T07"
SAMPLE = ROOT / "docs/examples/pending/jc1060p470c/screen-layout.json"
MODEL = ROOT / "web-src/modules/runtime/screen-panel-model.js"
LIB = ROOT / ".pio/libdeps/esp32s3-F16R8"
AJ = LIB / "ArduinoJson/src"
U8 = LIB / "U8g2/src/clib"
FONT_UNITS = ("u8g2_font.c", "u8g2_setup.c", "u8g2_hvline.c", "u8g2_intersection.c",
              "u8g2_ll_hvline.c", "u8g2_kerning.c", "u8x8_8x8.c")
STRIPE = ROOT / "src/screen/StripeRenderer.h"
DECODE = STRIPE.with_suffix(".cpp")
PROJECT = "fastbee-jc-t08"


def dependencies():
    paths = [SAMPLE, MODEL, STRIPE, DECODE, HERE / "stage.py", HERE / "offline.ps1", HERE / "build_t08.py",
             HERE / "test/host.cpp"]
    for package, version in (("U8g2", "2.36.18"), ("ArduinoJson", "7.4.2")):
        desc = LIB / package / "library.properties"
        if "version=" + version not in desc.read_text(encoding="utf-8").splitlines():
            raise ValueError("Unexpected " + package)
        paths.append(desc)
    paths.extend(entry.files(AJ))
    paths.extend(U8.glob("*.h"))
    paths.extend(U8 / name for name in (*FONT_UNITS, "u8g2_fonts.c"))
    paths.extend(entry.files(HERE / "main"))
    return paths


def inputs():
    if entry.sha(SAMPLE) != "11c695cf88ae03be24810f464edd4b1383e79052ca8c9af8ec1212e0b0cda401":
        raise ValueError("Recheck bindings and five-page order before changing the JC template")
    old = net.inputs()
    entry.validate_inputs(entry.read(T07 / "inputs.json"), old)
    receipt = entry.read(T07 / "build.json")
    if receipt["inputs"] != entry.digest(old) or receipt["stage"] != "T07":
        raise ValueError("T07 source mismatch")
    entry.verify_files(T07, receipt["files"])
    return {**old, **{p.relative_to(ROOT).as_posix(): entry.sha(entry.local(p)) for p in dependencies()}}


def text(path):
    return path.read_text(encoding="utf-8")


def write(path, value):
    path.write_bytes(value.encode("utf-8"))


def between(src, start, end):
    offset = src.index(start)
    return src[offset:src.index(end, offset)]


def canvas(main):
    # The production canvas is guarded by Arduino-only service dependencies.
    # Select its complete C++ implementation and UTF-8 decoder without an Arduino stub.
    source = text(STRIPE)
    code = between(source, "constexpr uint16_t rgb565(", "struct Palette {")
    code += between(text(DECODE), "uint16_t decodeUtf8(", "// U8g2 omits")
    code += between(source, "class StripeCanvas;", "enum class NumericControlHit")
    write(main / "jc_canvas.inc", "namespace FastBee::Screen {\n" + code +
          "\nStripeCanvas* activeFontCanvas = nullptr;\n}\n")
    glyph = main / "glyph"
    glyph.mkdir()
    for f in (*U8.glob("*.h"), *(U8 / unit for unit in FONT_UNITS)):
        shutil.copyfile(f, glyph / f.name)
    fonts = (U8 / "u8g2_fonts.c").read_bytes()
    pos = fonts.index(b"const uint8_t u8g2_font_wqy12_t_gb2312[")
    font = fonts[fonts.rindex(b"/*", 0, pos):fonts.index(b"#endif", pos)]
    if font.count(b"const uint8_t ") != 1 or not font.rstrip().endswith(b";"):
        raise ValueError("Unexpected WQY font boundary")
    (glyph / "jc_font.c").write_bytes(b'#include "u8g2.h"\n' + font + b'\n#endif\n')


def unique(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("Duplicate layout key")
    return obj


def compact(path):
    if path.stat().st_size > 32768:
        raise ValueError("Oversized layout")
    data = json.loads(text(path), object_pairs_hook=unique)
    blob = json.dumps(data, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode()
    if len(blob) > 12288:
        raise ValueError("Oversized canonical layout")
    return blob


def assets(main, boot):
    (main / "schema.json").write_bytes(compact(SAMPLE))
    (main / "boot.json").write_bytes(boot)
    markup = substitute(text(main / "index.html"), '<section id="probe"', text(HERE / "main/screen.html") +
                        '\n<section id="probe"')
    write(main / "index.html", markup)
    # The same panel helpers provide snapping, color and geometry operations.
    model = text(MODEL).split("// Settings share the existing lazy model asset")[0]
    if "var helpers =" not in model or "apiPost" in model:
        raise ValueError("Screen panel helpers changed")
    code = text(main / "app.js").replace("s.stage !== 7", "s.stage < 7")
    code += "\n(() => {\nconst AppState = {};\n" + model + "\n})();\n"
    write(main / "app.js", code + text(HERE / "main/screen.js") + "\n})();\n")


def integrate(main):
    for f in (HERE / "main").iterdir():
        if f.suffix not in (".js", ".html"):
            shutil.copyfile(f, main / f.name)
    for filename in ("network.h", "network.cpp", "management.cpp", "entry.cpp", "touch.cpp", "display.cpp"):
        path = main / filename
        code = text(path).replace("JC_NETWORK_STAGE == 7", "JC_NETWORK_STAGE >= 7")
        if filename != "network.h":
            code = '#include "service.h"\n' + code
        if filename == "entry.cpp":
            code = substitute(code, "    vTaskDelete(nullptr);",
                              "    Jc::Design::panelDone();\n    Jc::Design::release();\n    vTaskDelete(nullptr);")
            code = substitute(code, "T05 panel result", "T08 panel result")
            start = code.index("    if (panel && xTaskCreate")
            end = code.index('    std::puts("Use private', start)
            code = code[:start] + """    if (!Jc::Design::begin()) {
        std::puts("HOLD. Layout admission failed.");
        return;
    }
    if (panel) {
        Jc::Design::retain();
        if (xTaskCreate(panelTask, "jc-panel", 12288, nullptr, 4, nullptr) != pdPASS) {
            Jc::Design::release();
            std::puts("Panel task unavailable.");
        }
    }
""" + code[end:]
            code = substitute(code, "    wipe(key, sizeof(key));", "    wipe(key, sizeof(key));\n    Jc::Design::release();")
        elif filename == "network.cpp":
            code = substitute(code, "m.active = wanted;", "m.active = wanted;\n            Design::radio(m.ipReady, now);")
            code = substitute(code, "bool released = stopWeb();", """m.ipReady = false;
        Design::radio(false, 0);
        bool released = stopWeb();
        if (!released) Design::retain(); // Callback lifetime uncertain. Keep its workspace.""")
        elif filename == "management.cpp":
            code = substitute(code, "esp_err_t serve(httpd_req_t* req) {",
                              '#include "routes.inc"\n\nesp_err_t serve(httpd_req_t* req) {')
            code = substitute(code, "    if (req->method == HTTP_POST) return control(req);",
                              """    if (!std::strcmp(req->uri, "/api/screen-panel/config")) return screenConfig(req);
    if (req->method == HTTP_POST) return control(req);""")
            code = substitute(code, "config.stack_size = 6144;", "config.stack_size = 12288;")
            code = substitute(code, "config.max_uri_handlers = 4;", "config.max_uri_handlers = 6;")
            code = substitute(code, '    for (auto path : {"/",', """    httpd_uri_t layout{};
    layout.uri = "/api/screen-panel/config";
    layout.handler = serve;
    for (auto method : {HTTP_GET, HTTP_POST}) {
        layout.method = method;
        if (httpd_register_uri_handler(server, &layout) != ESP_OK) return false;
    }
    for (auto path : {"/",""")
        elif filename == "touch.cpp":
            code = code[:code.index("esp_err_t exercise() {")] + '#include "screen_loop.inc"\n'
        elif filename == "display.cpp":
            a = code.index("    for (int y = 0; y < height; ++y)")
            b = code.index("esp_err_t illuminate(", a)
            code = code[:a] + """    if (!Design::frame(pixels)) return ESP_ERR_INVALID_STATE;
    esp_err_t rc = esp_cache_msync(pixels, frameBytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (rc != ESP_OK || !scanning) return rc;
    xSemaphoreTake(refresh, 0);
    return xSemaphoreTake(refresh, 200) ? ESP_OK : ESP_ERR_TIMEOUT;
}

""" + code[b:]
            code = substitute(code, "duty(30, step)", "duty(Design::brightness(), step)")
        write(path, code)


def prepare(work, tools, boot):
    hashes = net.prepare(work, tools)
    entry.validate_inputs(entry.read(T07 / "staged.json"), entry.tree(work))
    main = work / "main"
    canvas(main)
    shutil.copytree(AJ, work / "include/arduinojson")
    assets(main, boot)
    integrate(main)
    write(work / "CMakeLists.txt", """cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
set(PROJECT_VER "T08-r302")
project(fastbee-jc-t08)
""")
    cmake = main / "CMakeLists.txt"
    c = text(cmake)
    c = c[:c.index('if("$ENV')] + """list(APPEND sources "telemetry.cpp" "layout.cpp" "service.cpp" "render.cpp"
    """ + " ".join('"glyph/' + n + '"' for n in (*FONT_UNITS, "jc_font.c")) + """)
list(APPEND drivers mqtt)
""" + c[c.index("idf_component_register("):]
    c = substitute(c, 'INCLUDE_DIRS "../include"', 'INCLUDE_DIRS "../include" "../include/arduinojson" "glyph"')
    c = substitute(c, 'EMBED_TXTFILES "index.html" "app.js"', 'EMBED_TXTFILES "index.html" "app.js" "schema.json" "boot.json"')
    c = substitute(c, "JC_NETWORK_STAGE=$" + "{JC_NETWORK_STAGE}", "JC_NETWORK_STAGE=8 U8G2_USE_LARGE_FONTS")
    write(cmake, c)
    defaults = work / "sdkconfig.defaults"
    write(defaults, substitute(text(defaults), "CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192",
                               "CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288"))
    return hashes
