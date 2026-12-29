"""Build two independent JC applications without changing the T03 project or IDF tree."""
from pathlib import Path
import shutil
import subprocess
import sys

PANEL = Path(__file__).resolve().parent
sys.path.insert(0, str(PANEL.parent))
import offline as base
import jc_dsi_patch as dsi
from offline import ROOT, entry, directory, _environment, job_limit

EXTRA = ("include/screen/ScreenBacklight.h", "src/screen/JcJd9165Init.h")
PREFLIGHT = 'extern "C" void app_main() {'
STAGES = ("T04", "T05")


def inputs():
    paths = [PANEL / name for name in ("offline.ps1", "build_panel.py", "CMakeLists.txt")]
    paths.extend(entry.files(PANEL / "main"))
    paths.extend(ROOT / name for name in EXTRA)
    paths.extend((dsi.PATCH, entry.HERE / "jc_dsi_patch.py"))
    return {**base.inputs(), **{p.relative_to(ROOT).as_posix(): entry.sha(entry.local(p)) for p in paths}}


def prepare(work, stage, tools):
    work.mkdir()
    for name in ("tools", "t", "main"):
        (work / name).mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    for name in (*base.CORE, *EXTRA):
        dest = work / name.replace("src/screen/", "include/screen/")
        dest.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(ROOT / name, dest)
    shutil.copyfile(PANEL / "CMakeLists.txt", work / "CMakeLists.txt")
    for file in (PANEL / "main").iterdir():
        if stage == "T04" and file.name in ("touch.cpp", "gesture.h"):
            continue
        shutil.copyfile(file, work / "main" / file.name)
    # The original T03 preflight has internal linkage. Reuse it byte for byte;
    # only app_main is replaced. Leave the original project and its receipt intact.
    source = (base.HERE / "main/startup.cpp").read_bytes()
    if source.count(PREFLIGHT.encode()) != 1:
        raise ValueError("Unexpected T03 entry")
    (work / "main/t03_check.inc").write_bytes(source.partition(PREFLIGHT.encode())[0])
    shutil.copyfile(base.HERE / "partitions.csv", work / "partitions.csv")
    defaults = (base.HERE / "sdkconfig.defaults").read_bytes()
    (work / "sdkconfig.defaults").write_bytes(defaults + b"\nCONFIG_FREERTOS_HZ=1000\n")
    return dsi.stage(work, tools["idf"])


def build(run, stage):
    entry.require_lock()
    entry.check_python()
    if stage not in STAGES:
        raise ValueError("Unknown panel stage")
    tools = entry.find_tools("esp32p4")
    out = directory(run) / stage
    entry.local(out).mkdir(parents=True)
    work = entry.local(ROOT / "tmp" / ("fastbee-jc" + stage.lower() + "-" + run[7:]))
    before = inputs()
    entry.save(out / "inputs.json", before)
    hashes = prepare(work, stage, tools)
    staged = entry.tree(work)
    entry.save(out / "staged.json", staged)
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="0", IDF_COMPONENT_CHECK_NEW_VERSION="0")
    commands = [
        ("configure", [tools["cmake"], "-G", "Ninja", "-B", "build", "-DIDF_TARGET=esp32p4",
                       "-DPYTHON=" + str(tools["python"]), "-DJC_STAGE=" + stage[-1],
                       "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]),
        ("application", [tools["ninja"], "-C", "build", f"-j{min(8, job_limit() or 6)}",
                         "app", "partition_table_bin"]),
    ]
    for name, command in commands:
        print(name, stage, run, flush=True)
        with (out / (name + ".log")).open("xb") as log:
            result = subprocess.run(command, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT)
        entry.save(out / (name + ".json"), dict(command=command, exitCode=result.returncode))
        result.check_returncode()
        dsi.verify(work, tools["idf"], hashes)

    project = "fastbee-jc-" + stage.lower()
    products = ["sdkconfig", "build/config/sdkconfig.h", "build/compile_commands.json",
                "build/build.ninja", "build/project_description.json", "build/partition_table/partition-table.bin",
                *(f"build/{project}.{ext}" for ext in ("bin", "elf", "map"))]
    objects = list((work / "build/esp-idf/main").rglob("*.cpp.obj"))
    expected = {"BoardProfile.cpp.obj", "entry.cpp.obj", "display.cpp.obj"}
    if stage == "T05":
        expected.add("touch.cpp.obj")
    if len(objects) != len(expected) or {p.name for p in objects} != expected:
        raise ValueError("Unexpected application objects")
    products.extend(p.relative_to(work).as_posix() for p in objects)
    receipt = {}
    for name in products:
        p = work / name
        receipt[p.name] = entry.sha(p)
        shutil.copyfile(p, out / p.name)
    entry.verify_files(out, receipt)
    entry.verify_files(work, staged)
    entry.validate_inputs(before, inputs())
    entry.require_lock()
    entry.save(out / "build.json", dict(inputs=entry.digest(before), staged=entry.digest(staged), files=receipt,
               project=project, stage=stage, dsi=entry.digest(hashes), idf="5.5.4", python=sys.version,
               environment="esp32p4-F16R32", profile="jc1060p470c-i-w-y-v3", hardware="NOT_RUN",
               written=False, release=False))
    print("Offline application", project, receipt[project + ".bin"])


if __name__ == "__main__":
    build(*sys.argv[1:])
