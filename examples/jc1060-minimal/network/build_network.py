"""Build one JC diagnostic app only. No USB, images for C6, OTA or filesystem generation."""
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "panel"))
import build_panel as panel
from build_panel import ROOT, entry, directory, _environment, job_limit
import hosted

STAGES = ("T06", "T07")
T05 = directory("jc1060-20261227-1603") / "T05"


def inputs():
    paths = [HERE / name for name in ("offline.ps1", "build_network.py", "hosted.py",
                                       "CMakeLists.txt", "sdkconfig.network")]
    paths.extend(entry.files(HERE / "main"))
    paths.extend((entry.HERE / "p4-application.lock", *hosted.files(entry)))
    previous = panel.inputs()
    entry.validate_inputs(entry.read(T05 / "inputs.json"), previous)
    if entry.digest(previous) != entry.read(T05 / "build.json")["inputs"]:
        raise ValueError("T05 receipt drift")
    return {**previous, **{p.relative_to(ROOT).as_posix(): entry.sha(p) for p in paths}}


def prepare(work, tools):
    hashes = panel.prepare(work, "T05", tools)
    shutil.copyfile(HERE / "CMakeLists.txt", work / "CMakeLists.txt")
    for file in (HERE / "main").iterdir():
        shutil.copyfile(file, work / "main" / file.name)
    with (work / "sdkconfig.defaults").open("ab") as f:
        f.write((HERE / "sdkconfig.network").read_bytes())
    hosted.stage(work, entry)
    return hashes


def build(run, stage):
    entry.require_lock()
    entry.check_python()
    if stage not in STAGES:
        raise ValueError("Unexpected JC stage")
    tools = entry.find_tools("esp32p4")
    out = directory(run) / stage
    entry.local(out).mkdir(parents=True)
    work = entry.local(ROOT / "tmp" / ("fastbee-jn" + stage[-1] + "-" + run[7:]))
    before = inputs()
    entry.save(out / "inputs.json", before)
    hashes = prepare(work, tools)
    staged = entry.tree(work)
    entry.save(out / "staged.json", staged)
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="0", IDF_COMPONENT_CHECK_NEW_VERSION="0")
    commands = [
        ("configure", [tools["cmake"], "-G", "Ninja", "-B", "build", "-DIDF_TARGET=esp32p4",
                       "-DPYTHON=" + str(tools["python"]), "-DJC_NETWORK_STAGE=" + stage[-1],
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
        panel.dsi.verify(work, tools["idf"], hashes)

    project = "fastbee-jc-" + stage.lower()
    products = ["sdkconfig", "build/config/sdkconfig.h", "build/compile_commands.json", "build/build.ninja",
                "build/project_description.json", "build/partition_table/partition-table.bin",
                *(f"build/{project}.{ext}" for ext in ("bin", "elf", "map"))]
    objects = list((work / "build/esp-idf/main").rglob("*.cpp.obj"))
    expected = {"BoardProfile", "entry", "display", "touch", "network", "management"}
    if stage == "T07":
        expected.add("telemetry")
    if sorted(p.name for p in objects) != sorted(name + ".cpp.obj" for name in expected):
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
    entry.save(out / "build.json", dict(inputs=entry.digest(before), staged=entry.digest(staged),
               files=receipt, project=project, stage=stage, dsi=entry.digest(hashes), idf="5.5.4",
               compiler="14.2.0+20260121", python=sys.version, environment="esp32p4-F16R32",
               profile="jc1060p470c-i-w-y-v3", hardware="NOT_RUN", written=False, release=False,
               c6Modified=False, componentManager=False, t05=entry.digest(panel.inputs())))
    print("Offline application", project, receipt[project + ".bin"])


if __name__ == "__main__":
    build(*sys.argv[1:])
