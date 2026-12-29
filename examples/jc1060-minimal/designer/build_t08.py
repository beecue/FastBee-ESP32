"""Build only the T08 P4 application and comparison table. No deploy targets."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from stage import (ROOT, HERE, entry, net, panel, directory, T07, PROJECT, SAMPLE, FONT_UNITS, inputs,
                   compact, prepare, canvas, AJ, text)


def native(work, out, boot):
    cc, cxx = shutil.which("gcc"), shutil.which("g++")
    if not cc or not cxx:
        raise ValueError("Host GCC/G++ required")
    canvas(work)
    glyph = work / "glyph"
    exe = work / "jc-layout.exe"
    with (out / "admission.log").open("xb") as log:
        def compile(args):
            subprocess.run(args, cwd=work, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
        compile([cxx, "--version"])
        units = [glyph / name for name in (*FONT_UNITS, "jc_font.c")]
        compile([cc, "-std=gnu11", "-O2", "-DU8G2_USE_LARGE_FONTS", "-c", *units])
        compile([cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-DU8G2_USE_LARGE_FONTS",
                 "-I", work, "-I", AJ, "-I", glyph, "-I", HERE / "main",
                 HERE / "main/layout.cpp", HERE / "main/render.cpp", HERE / "test/host.cpp",
                 *sorted(work.glob("*.o")), "-o", exe])
        ref, candidate = work / "schema.json", work / "boot.json"
        ref.write_bytes(compact(SAMPLE))
        candidate.write_bytes(boot)
        # Refuse an invalid cold-start layout before staging any of it in an application.
        proc = subprocess.run([exe, ref, candidate], cwd=work, input=b"", stdout=subprocess.DEVNULL,
                              stderr=log, timeout=20)
        if proc.returncode:
            raise ValueError("Host admission rejected startup layout")
    shutil.copyfile(exe, out / exe.name)


def build(run, custom=None):
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    out = directory(run) / "T08"
    entry.local(out).mkdir(parents=True)
    work = entry.local(ROOT / "tmp" / ("fastbee-jd8-" + run[7:]))
    before = inputs()
    entry.save(out / "inputs.json", before)
    layout = Path(custom) if custom else SAMPLE
    boot = compact(layout)
    print("Native layout admission", run, flush=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jd-host-") as temp:
        native(Path(temp), out, boot)
    hashes = prepare(work, tools, boot)
    staged = entry.tree(work)
    entry.save(out / "staged.json", staged)
    env = net._environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="0", IDF_COMPONENT_CHECK_NEW_VERSION="0")
    for name, command in [
        ("configure", [tools["cmake"], "-G", "Ninja", "-B", "build", "-DIDF_TARGET=esp32p4",
                       "-DPYTHON=" + str(tools["python"]), "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]),
        ("application", [tools["ninja"], "-C", "build", f"-j{min(8, net.job_limit() or 6)}",
                         "app", "partition_table_bin"])]:
        print(name, "T08", run, flush=True)
        with (out / (name + ".log")).open("xb") as log:
            result = subprocess.run(command, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT)
        entry.save(out / (name + ".json"), dict(command=command, exitCode=result.returncode))
        result.check_returncode()
        panel.dsi.verify(work, tools["idf"], hashes)
    products = ["sdkconfig", "build/config/sdkconfig.h", "build/compile_commands.json", "build/build.ninja",
                "build/project_description.json", "build/partition_table/partition-table.bin",
                "main/boot.json", "main/schema.json", "main/app.js", "main/index.html", "main/management.cpp",
                *(f"build/{PROJECT}.{ext}" for ext in ("bin","elf","map"))]
    objects = list((work / "build/esp-idf/main").rglob("*.cpp.obj"))
    expected = {"BoardProfile","entry","display","touch","network","management","telemetry","layout","render","service"}
    if sorted(p.name for p in objects) != sorted(name + ".cpp.obj" for name in expected):
        raise ValueError("Unexpected application objects")
    products.extend(p.relative_to(work).as_posix() for p in objects)
    receipt = {"jc-layout.exe": entry.sha(out / "jc-layout.exe")}
    for name in products:
        p = work / name
        receipt[p.name] = entry.sha(p)
        shutil.copyfile(p, out / p.name)
    entry.verify_files(out, receipt)
    entry.verify_files(work, staged)
    entry.validate_inputs(before, inputs())
    if compact(layout) != boot:
        raise ValueError("Cold-start layout changed")
    entry.require_lock()
    entry.save(out / "build.json", dict(inputs=entry.digest(before), staged=entry.digest(staged),
               files=receipt, project=PROJECT, stage="T08", dsi=entry.digest(hashes), idf="5.5.4",
               compiler="14.2.0+20260121", python=sys.version, environment="esp32p4-F16R32",
               profile="jc1060p470c-i-w-y-v3", hardware="NOT_RUN", written=False, release=False,
               c6Modified=False, customLayout=bool(custom), t07=entry.read(T07 / "build.json")["inputs"]))
    print(PROJECT, receipt[PROJECT + ".bin"])


if __name__ == "__main__":
    build(*sys.argv[1:])
