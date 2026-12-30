"""Prepare an isolated, non-release S3 project or stage the same LVGL sources for JC V3."""
import argparse
from pathlib import Path
import shutil
import zipfile

import entry

VERSION = "9.2.2"
DIGEST = "088ecd39d31ac3514dec4a8e1a6f2d1564a7563bcdf76862c118914c9bb61c62"
FLAGS = ["-DFASTBEE_SCREEN_LVGL=1", "-DLV_KCONFIG_IGNORE=1", "-DLV_CONF_PATH=screen/lvgl/lv_conf.h"]


def stage(archive, dest):
    if entry.sha(archive) != DIGEST:
        raise ValueError(f"Expected LVGL {VERSION}, SHA-256 {DIGEST}")
    dest.mkdir()
    with zipfile.ZipFile(archive) as package:
        for name in package.namelist():
            # Only C units are built. ThorVG's unused C++ RapidJSON headers
            # contain "$ref", which conflicts with the Web property audit in src/.
            if name.startswith("src/libs/thorvg/rapidjson/"):
                continue
            if name not in ("lvgl.h", "lv_version.h", "LICENCE.txt") and not (
                    name.startswith("src/") and name.endswith((".h", ".c"))):
                continue
            entry.local(dest / name)
            package.extract(name, dest)
    return sorted(dest.rglob("*.c"))


def s3(target, archive, output):
    entry.require_lock()
    output = entry.local(output.absolute())
    if output.parent != entry.ROOT / "tmp" or not output.name.startswith("fastbee-"):
        raise ValueError("Expected a fresh tmp/fastbee-... directory")
    project = output / "p"
    output.mkdir()
    manifest = entry.inputs(entry.ROOT)
    for name in manifest:
        dst = project / name
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(entry.ROOT / name, dst)
    entry.validate_inputs(manifest, entry.inputs(project))
    stage(archive, project / "src/lvgl")
    ini = project / "platformio.ini"
    text = ini.read_text(encoding="utf-8-sig")
    start = text.index("build_flags =\n", text.index("[env:" + target + "]")) + len("build_flags =\n")
    flags = [*FLAGS, "-Isrc/lvgl"]
    ini.write_text(text[:start] + "".join("\t" + flag + "\n" for flag in flags) + text[start:], encoding="utf-8")
    entry.save(output / "inputs.json", dict(source=entry.digest(manifest), environment=target,
                                             archive=DIGEST, inputs=entry.inputs(project)))
    print(f"Private LVGL project: {project} ({target}). Do not publish.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=["esp32s3-F8R8", "esp32s3-F16R8"])
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    s3(args.target, args.archive, args.output)
