"""Isolate the JC T03 app and generate only the app and comparison table."""
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "scripts/idf"))
import entry
from build import _environment, job_limit

PROJECT = "fastbee-jc-t03"
CORE = ("src/core/BoardProfile.cpp", "include/core/BoardProfile.h", "include/core/ChipConfig.h",
        "include/camera/boards/Jc1060P470C.h", "include/core/MemoryBudget.h")
PROJECT_FILES = ("CMakeLists.txt", "main/CMakeLists.txt", "main/startup.cpp",
                 "partitions.csv", "sdkconfig.defaults")
BUILD_TOOLS = ("entry.py", "build.py", "requirements.txt", "libraries.json")


def directory(name):
    if not re.fullmatch(r"jc1060-\d{8}-\d{4}", name):
        raise ValueError("Expected a local JC evidence directory name")
    return entry.local(ROOT / "artifacts" / name)


def inputs():
    paths = [*(ROOT / n for n in CORE), *(HERE / n for n in PROJECT_FILES),
             HERE / "offline.py", HERE / "offline.ps1", ROOT / "scripts/firmware-build-lock.ps1",
             *(entry.HERE / n for n in BUILD_TOOLS)]
    return {p.relative_to(ROOT).as_posix(): entry.sha(entry.local(p)) for p in paths}


def build(run):
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    out = directory(run)
    out.mkdir()
    work = entry.local(ROOT / "tmp" / ("fastbee-jct03-" + run[7:]))
    work.mkdir()
    before = inputs()
    entry.save(out / "inputs.json", before)
    staged = {}
    for name in (*CORE, *PROJECT_FILES):
        source = (ROOT if name in CORE else HERE) / name
        (work / name).parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(source, work / name)
        staged[name] = before[source.relative_to(ROOT).as_posix()]
    for name in ("tools", "t"):
        (work / name).mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    entry.verify_files(work, staged)
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="0", IDF_COMPONENT_CHECK_NEW_VERSION="0")
    commands = [
        ("configure", [tools["cmake"], "-G", "Ninja", "-B", "build", "-DIDF_TARGET=esp32p4",
                       "-DPYTHON=" + str(tools["python"]), "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]),
        ("application", [tools["ninja"], "-C", "build", f"-j{min(8, job_limit() or 6)}",
                         "app", "partition_table_bin"]),
    ]
    for name, command in commands:
        print(name, run, flush=True)
        with (out / (name + ".log")).open("xb") as log:
            proc = subprocess.run(command, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT)
        entry.save(out / (name + ".json"), dict(command=command, exitCode=proc.returncode))
        proc.check_returncode()

    generated = ["sdkconfig", "build/config/sdkconfig.h", "build/compile_commands.json",
                 "build/build.ninja", "build/project_description.json", "build/partition_table/partition-table.bin",
                 f"build/{PROJECT}.elf", f"build/{PROJECT}.bin"]
    for obj in ("startup", "BoardProfile"):
        paths = list((work / "build/esp-idf/main").rglob(obj + ".cpp.obj"))
        if len(paths) != 1:
            raise ValueError("Unexpected FastBee object count for " + obj)
        generated.append(paths[0].relative_to(work).as_posix())
    files = {}
    for name in generated:
        path = work / name
        files[path.name] = entry.sha(path)
        shutil.copyfile(path, out / path.name)
    entry.verify_files(out, files)
    entry.verify_files(work, staged)
    entry.validate_inputs(before, inputs())
    entry.require_lock()
    entry.save(out / "build.json", dict(inputs=entry.digest(before), files=files,
               idf=(tools["idf"] / "version.txt").read_text().strip(), python=sys.version,
               environment="esp32p4-F16R32", profile="jc1060p470c-i-w-y-v3", hardware="NOT_RUN",
               work=work.relative_to(ROOT).as_posix(), written=False, release=False))
    print("Offline build complete", files[PROJECT + ".bin"])


if __name__ == "__main__":
    build(sys.argv[1])
