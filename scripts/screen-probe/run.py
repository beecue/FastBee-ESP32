"""Offline, non-flashable LVGL / Brookesia screen comparison. See the screen plan."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import zipfile
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ARCHIVES = {
    "lvgl": ("lvgl", "9.2.2", "088ecd39d31ac3514dec4a8e1a6f2d1564a7563bcdf76862c118914c9bb61c62"),
    "esp-brookesia": ("espressif", "0.5.0", "f11178897ec227076b40a560d62a9b69e32bfd288b5e4750f3743e39c7389777"),
    "esp-lib-utils": ("espressif", "0.2.3", "58793aaac7a0f492edcae6ab96a4487bce35fd27beea75d7b3ddfd48b3b1e0f3"),
}
TOOLS = {"s3": "xtensa-esp32s3-elf-", "p4": "riscv32-esp-elf-", "host": ""}
COLORS = [0x137ED6, 0x008E85, 0x466280, 0x087B9E]
PATHS = [
    [(4, 11, 12, 4), (12, 4, 20, 11), (5, 11, 5, 20), (19, 11, 19, 20),
     (5, 20, 10, 20), (14, 20, 19, 20), (10, 20, 10, 14), (14, 20, 14, 14), (10, 14, 14, 14)],
    [(4, 4, 4, 20), (4, 20, 20, 20), (8, 14, 12, 9), (12, 9, 16, 12), (16, 12, 21, 5)],
    [(4, 7, 20, 7), (4, 17, 20, 17), (15, 5, 15, 9), (9, 15, 9, 19)],
    [(x, 12-y, x, 12+y) for x, y in zip(range(4, 21, 4), [2, 5, 9, 5, 2])],
]


def extract(cache):
    for name, (ns, version, digest) in ARCHIVES.items():
        path = cache / (name + ".zip")
        url = f"https://components-file.espressif.com/components/{ns}/{name}/{version}/{ns}__{name}-v{version}.zip"
        if not path.exists() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Supply verified archive {url} as {path}, SHA-256 {digest}")
        dest = cache / name
        with zipfile.ZipFile(path) as package:
            for member in package.namelist():
                if name == "lvgl" and "/" in member and not member.startswith("src/"):
                    continue
                if not (dest / member).resolve().is_relative_to(dest.resolve()):
                    raise ValueError("Archive path outside dependency directory")
                target = dest / member
                if not member.endswith("/") and (not target.is_file() or target.read_bytes() != package.read(member)):
                    package.extract(member, dest)


def icon(side, index):
    """Packed indexed path raster. The same bytes back both engines."""
    def hit(x, y, a, b, c, d):
        u, v = c - a, d - b
        t = max(0, min(1, ((x - a) * u + (y - b) * v) / (u*u + v*v)))
        return math.hypot(x - a - t*u, y - b - t*v) < 0.94

    color = COLORS[index]
    pixels = bytearray(struct.pack("<4I", 0, 0xff000000 | color, 0xffffffff, 0xff000000 | (color + 0x101010)))
    for y in range(side):
        for x in range(side):
            dx, dy = abs(x+.5-side/2), abs(y+.5-side/2)
            v = 3 if (x-side*.15)**2 + (y+side*1.1)**2 < (side*1.57)**2 else 1
            if math.hypot(max(0, dx-side/4), max(0, dy-side/4)) > side/4:
                v = 0
            elif any(hit((x+.5)*32/side-4, (y+.5)*32/side-4, *p) for p in PATHS[index]):
                v = 2
            if not x % 4:
                pixels.append(0)
            pixels[-1] |= v << (6 - (x%4)*2)
    return pixels


def header(desktop, dest):
    # Resolve both grids through the actual designer instead of duplicating the snapping rules.
    script = """
const fs=require('node:fs'),vm=require('node:vm'), box={AppState:{},structuredClone};
vm.runInNewContext(fs.readFileSync('web-src/modules/runtime/screen-panel-model.js','utf8'),box);
const h=box.AppState._screenPanelModelHelpers;
const config=h.normalizeConfig(JSON.parse(fs.readFileSync(process.argv[1],'utf8')));
const page=config.pages.find(p=>p.id===config.settings.homePageId);
if(page.cards.map(c=>c.targetPageId).join()!=='desk,health,display,media' ||
   page.cards.map(c=>c.iconId).join()!=='app-home,app-line,app-settings,app-local-audio')
   throw Error('Expected four-page JC V3 offline desktop fixture');
const layouts = [1024,480].map(width=>{
  page.canvas={width,height:width===480?480:600};
  h.layoutTemplatePage(page,config,{_spReferenceSize:p=>p.canvas});
  return page.cards.map(({rect:r})=>[r.x,r.y,r.w,r.h]);
});
process.stdout.write(JSON.stringify(layouts));
"""
    layouts = json.loads(subprocess.check_output(["node", "-e", script, desktop], cwd=ROOT))
    text = "#if PROBE_P4\n"
    for i, (grid, side) in enumerate(zip(layouts, [112, 88])):
        if i:
            text += "#else\n"
        text += f"constexpr int side = {side};\n"
        text += "constexpr int positions[4][4] = " + json.dumps(grid).replace("[", "{").replace("]", "}") + ";\n"
        text += "alignas(4) constexpr unsigned char resources[4][16+side*side/4] = {\n"
        for index in range(4):
            text += "{" + ",".join(map(str, icon(side, index))) + "},\n"
        text += "};\n"
    text += "#endif\n"
    path = dest / "desktop.h"
    if not path.exists() or path.read_text() != text:
        path.write_text(text, encoding="ascii")


def capture(frame, png, width, height):
    """Serialize actual LVGL RGB565 flushes, with no resizing or overlay."""
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    data = frame.read_bytes()
    if len(data) != 2 * width * height:
        raise ValueError("Incomplete capture")
    scan = bytearray()
    for n, (v,) in enumerate(struct.iter_unpack("<H", data)):
        if not n % width:
            scan.append(0)
        scan.extend(((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31))
    png.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(scan)) + chunk(b"IEND", b""))


def host_measure(binary, evidence):
    run = evidence / binary.stem
    run.mkdir()
    result = subprocess.run([binary], cwd=run, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    (run / "session.log").write_bytes(result.stdout)
    result.check_returncode()
    samples = {}
    for name, current, peak, largest, flushes, live, high in re.findall(
            rb"sample (\w+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)", result.stdout):
        samples[name.decode()] = dict(used=int(current), peak=int(peak), largest=int(largest),
                                      flushes=int(flushes), cpp=int(live), cpp_peak=int(high))
    phases = {"display", "home", "warm", "final", "released"}
    if not binary.stem.endswith("-lvgl"):
        phases.add("paused")
    if set(samples) != phases:
        raise ValueError("Missing lifecycle samples")
    w, h = (480, 480) if binary.name.startswith("s3") else (1024, 600)
    if b"[E][Brookesia]" in result.stdout:
        raise ValueError("Phone reported a runtime error")
    for metric in ("used", "cpp", "largest"):
        if samples["warm"][metric] != samples["final"][metric]:
            raise ValueError(f"Allocator change after warm-up: {metric}")
    capture(run / "home.rgb565", run / "home.png", w, h)
    return samples


def link_measure(binary, prefix, evidence):
    report = {}
    for command, options in [("size", ["-A"]), ("nm", ["-u"]), ("objdump", ["-h"])]:
        data = subprocess.check_output([prefix + command, *options, binary])
        (evidence / (binary.name + "." + command)).write_bytes(data)
        report[command] = data.decode("utf-8")
    sizes = dict(code=0, readonly=0, initialized=0, zero=0)
    for size, flags in re.findall(r"^\s*\d+\s+\S+\s+([0-9a-f]+)[^\n]*\n\s*([A-Z, ]+)", report["objdump"], re.M):
        if "ALLOC" not in flags:
            continue
        key = ("code" if "CODE" in flags else "readonly" if "READONLY" in flags else
               "initialized" if "CONTENTS" in flags else "zero")
        sizes[key] += int(size, 16)
    if re.search(r"\bU (?:lv_|esp_brookesia_|esp_utils_)", report["nm"]):
        raise ValueError("Unresolved GUI component")
    if not sizes["code"] or sizes["zero"] < 2 * 1024 * 1024:
        raise ValueError("Invalid section report")
    return {**sizes, "undefined": len(report["nm"].splitlines())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=TOOLS)
    parser.add_argument("cache", type=Path, help="Dedicated tmp/ directory with the three pinned component ZIPs")
    parser.add_argument("desktop", type=Path, help="Non-private JC V3 desktop.json from the raster test")
    parser.add_argument("output", type=Path, help="New evidence directory")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    cache = args.cache.resolve()
    if not cache.is_relative_to((ROOT / "tmp").resolve()) or not cache.name.startswith("fastbee-"):
        parser.error("Use tmp/fastbee-... for the isolated build")
    args.output.mkdir(exist_ok=False, parents=True)
    dest = cache / args.target
    dest.mkdir(exist_ok=True)
    extract(cache)
    header(args.desktop, dest)
    prefix = TOOLS[args.target]
    options = [f"-DDEPS={cache.as_posix()}", f"-DCMAKE_C_COMPILER={prefix}gcc", f"-DCMAKE_CXX_COMPILER={prefix}g++"]
    if prefix:
        options.extend(["-DCMAKE_SYSTEM_NAME=Generic", "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"])
    if args.target == "p4":
        options.extend(f"-DCMAKE_{lang}_FLAGS=-march=rv32imafc_zicsr_zifencei -mabi=ilp32f" for lang in ["C", "CXX"])
    boards = [args.target] if prefix else ["s3", "p4"]
    targets = [board + "-" + name for board in boards for name in ["lvgl", "phone", "slim"]]
    subprocess.run(["cmake", "-S", HERE, "-B", dest, "-G", "Ninja", *options], check=True)
    subprocess.run(["cmake", "--build", dest, "--parallel", str(args.jobs), "--target", *targets], check=True)
    report = {"compiler": subprocess.check_output([prefix + "gcc", "--version"], text=True).splitlines()[0],
              "sha256": {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                         for p in [*sorted(HERE.glob("*.*")), args.desktop, dest / "desktop.h"] if p.is_file()}}
    for target in targets:
        binary = dest / target
        if prefix:
            result = link_measure(binary, prefix, args.output)
        else:
            result = host_measure(binary.with_suffix(".exe") if (dest / (target + ".exe")).exists() else binary,
                                  args.output)
        report[target] = result
        print(target, result, flush=True)
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
