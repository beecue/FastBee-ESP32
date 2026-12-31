"""ESP-IDF with Arduino as a component. The Node entry owns the repository lock."""
from __future__ import annotations

import hashlib
import importlib.metadata
import json
import os
import re
import shutil
import sys
import traceback
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


TARGETS = tuple(name for name in read(HERE / "libraries.json") if name != "common")
DEVELOPMENT_TARGETS = tuple(read(HERE / "development.json"))
BUILD_TARGETS = TARGETS + DEVELOPMENT_TARGETS


def check_targets(ini):
    environments = re.findall(r"^\[env:(esp32[\w-]*)\]", ini, re.M)
    if (len(TARGETS) != 10 or DEVELOPMENT_TARGETS != ("esp32s3-F4R0",)
            or set(TARGETS).intersection(DEVELOPMENT_TARGETS)
            or sorted(environments) != sorted(BUILD_TARGETS)):
        raise ValueError("IDF library targets differ from the official PlatformIO matrix")


def check_frameworks(ctx, base):
    """Check both generators' resolved settings, not just the requested names."""
    options = (base / "pio/build-options.txt").read_text(encoding="utf-8-sig")
    frameworks = re.findall(r"^\s*'PIOFRAMEWORK':\s*(.+)$", options, re.M)
    if frameworks != ["['arduino'],"]:
        raise ValueError("unexpected PlatformIO framework")
    desc = read(base / "idf/project_description.json")
    chip = ctx["env"].split("-")[0]
    if (desc["target"] != chip or desc["build_type"] != "flash_app"
            or desc["app_bin"] != "firmware.bin" or desc["app_elf"] != "firmware.elf"
            or Path(desc["idf_path"]).resolve() != ctx["tools"]["idf"]
            or Path(desc["project_path"]).resolve() != ctx["work"] / "c"):
        raise ValueError("wrong IDF project, target or SDK")
    for component, path in (("framework-arduinoespressif32", ctx["tools"]["arduino"]),
                            ("main", ctx["work"] / "c/main")):
        if (desc["build_components"].count(component) != 1
                or Path(desc["build_component_info"][component]["dir"]).resolve() != path):
            raise ValueError("unexpected IDF component: " + component)
    return dict(target=chip, reference="platformio/arduino", candidate="espidf",
                component="framework-arduinoespressif32")


def save(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2, sort_keys=True, ensure_ascii=False, default=str)
        stream.write("\n")


def sha(path):
    with path.open("rb") as stream:
        h = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
        return h.hexdigest()


def digest(data):
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()


def local(path):
    if path.resolve() != path.absolute() or ROOT not in path.parents:
        raise ValueError("unsafe workspace path: " + str(path))
    return path


def files(folder):
    for base, dirs, names in os.walk(local(folder), onerror=lambda e: fail(str(e))):
        dirs[:] = [d for d in dirs if d not in ("__pycache__", ".pio", ".git", "node_modules")]
        for part in dirs:
            local(Path(base) / part)
        for name in names:
            yield local(Path(base) / name)


def fail(message):
    raise RuntimeError(message)


def tree(folder):
    return {f.relative_to(folder).as_posix(): sha(f) for f in files(folder)}


def inputs(base):
    result = {}
    for name in ("src", "include", "lib", "vendor", "patches", "partitions", "scripts",
                 "web-src", "data/config"):
        for f in files(base / name) if (base / name).is_dir() else ():
            if f.parent == base / "scripts/idf" and f.match("compare*.py"):
                continue  # Independent analysis tools have their own audit below.
            if f.suffix not in (".md", ".pyc", ".log"):
                result[f.relative_to(base).as_posix()] = sha(f)
    for name in ("platformio.ini", "package.json", "package-lock.json", "CMakeLists.txt",
                 "dependencies.lock", "data/www/assets/logo.png", "data/www/assets/favicon.ico"):
        result[name] = sha(local(base / name))
    return result


def validate_inputs(expected, actual):
    changes = sorted(k for k in set(expected) | set(actual) if expected.get(k) != actual.get(k))
    if changes:
        raise ValueError("source mismatch: " + ", ".join(changes[:8]))


def verify_files(root, hashes):
    for name, expected in hashes.items():
        path = root / name
        if (not path.is_file() or path.resolve() != path.absolute() or root.resolve() not in path.resolve().parents
                or sha(path) != expected):
            raise ValueError("artifact mismatch: " + name)


def require_lock():
    owner = ROOT / ".pio/locks/firmware-build.owner.json"
    if os.environ.get("FASTBEE_FIRMWARE_LOCK_ROOT") and owner.is_file():
        meta = read(owner)
        if (Path(os.environ["FASTBEE_FIRMWARE_LOCK_ROOT"]).resolve() == ROOT
                and Path(meta["projectRoot"]).resolve() == ROOT
                and meta.get("token") and meta["token"] == os.environ.get("FASTBEE_FIRMWARE_LOCK_TOKEN")
                and str(meta["pid"]) == os.environ.get("FASTBEE_FIRMWARE_LOCK_OWNER_PID")
                and str(meta["processStartTicks"]) == os.environ.get("FASTBEE_FIRMWARE_LOCK_OWNER_STARTED_TICKS")):
            return
    fail("IDF entry requires the main repository firmware lock")


def find_tools(env):
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR") or Path.home() / ".platformio").resolve()
    packages = core / "packages"
    xtensa = env.startswith(("esp32-", "esp32s3-"))
    compiler = "toolchain-xtensa-esp-elf" if xtensa else "toolchain-riscv32-esp"
    exe = ".exe" if os.name == "nt" else ""
    tools = dict(idf=packages / "framework-espidf", arduino=packages / "framework-arduinoespressif32",
                 libs=packages / "framework-arduinoespressif32-libs", python=Path(sys.executable),
                 cmake=packages / "tool-cmake/bin" / ("cmake" + exe),
                 ninja=packages / "tool-ninja" / ("ninja" + exe),
                 compiler_bin=packages / compiler / "bin", rom=packages / "tool-esp-rom-elfs",
                 components=ROOT / ".pio/idf-components", constraints=HERE / "requirements.txt",
                 core=core, pio_python=core / "penv" / ("Scripts/python.exe" if exe else "bin/python"))
    for key, path in tools.items():
        if not path.exists():
            fail(f"missing dependency {key}: {path}. See scripts/README.md")
    for package, version in {"framework-arduinoespressif32": "3.3.8",
                             "framework-arduinoespressif32-libs": "5.5.4+sha.735507283d",
                             compiler: "14.2.0+20260121", "tool-cmake": "4.0.3",
                             "tool-ninja": "1.13.1", "tool-esp-rom-elfs": "2024.10.11"}.items():
        desc = packages / package / "package.json"
        if not desc.is_file() or read(desc)["version"] != version:
            fail(f"missing dependency or version mismatch: {package} {version}")
    if (tools["idf"] / "version.txt").read_text().strip() != "5.5.4":
        fail("ESP-IDF 5.5.4 required")
    return tools


def check_python():
    if sys.version_info < (3, 11) or not __debug__:
        fail("use Python 3.11+ without -O")
    for line in (HERE / "requirements.txt").read_text(encoding="utf-8-sig").splitlines():
        if ";" in line and os.name != "nt":
            continue
        name, version = line.split(";")[0].split("==")
        if importlib.metadata.version(name) != version:
            fail("Python dependency mismatch: " + name)


def prepare():
    from build import verify_components
    from idf_component_tools.manifest import SolvedComponent
    from idf_component_tools.sources.web_service import WebServiceSource

    destination = local(ROOT / ".pio/idf-components")
    if not destination.exists():
        staging = local(ROOT / "tmp" / ("idf-components-" + stamp()))
        staging.mkdir(parents=True)
        os.environ["IDF_COMPONENT_CACHE_PATH"] = str(staging / "cache")
        source = WebServiceSource(registry_url="https://components.espressif.com/")
        for name, data in read(HERE / "components.json").items():
            component = SolvedComponent(name=name.replace("__", "/"), version=data["version"],
                                        source=source, component_hash=data["hash"])
            source.download(component, str(staging / "components" / name))
        verify_components(staging / "components")
        (staging / "components").rename(destination)
    verify_components(destination)
    print("IDF components verified", destination)


def stamp():
    return datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")


def run(mode, env):
    require_lock()
    temp = local(ROOT / "tmp/idf-tools")
    temp.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
    if mode == "prepare":
        check_python()
        return prepare()

    from build import build, verify_components
    from compare import compare, write_report
    from baseline import arduino, verify_baseline

    output = local(ROOT / "artifacts/idf" / env)
    run_dir = output / stamp()
    run_dir.mkdir(parents=True)
    status = dict(mode=mode, env=env, start=stamp(), exit=1)
    print("Evidence:", run_dir)
    pointer = None
    try:
        check_python()
        check_targets((ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
        status["analysis"] = {p.name: sha(p) for p in HERE.glob("compare*.py")}
        tools = find_tools(env)
        verify_components(tools["components"], tools["libs"] / env.split("-")[0])
        manifest = inputs(ROOT)
        source = digest(manifest)
        status["source"] = source
        save(run_dir / "inputs.json", manifest)
        latest = local(output / "latest.json")
        base = run_dir
        if mode == "compare":
            if not latest.is_file():
                fail("missing successful baseline. Run npm run build:idf first")
            info = read(latest)
            if info["env"] != env or info["source"] != source:
                raise ValueError("source mismatch: rebuild this target")
            if not re.fullmatch(r"\d{8}T\d{12}Z", info["run"]):
                fail("invalid build path")
            base = local(output / info["run"])
            if read(base / "receipt.json") != info or read(base / "status.json")["exit"] != 0:
                fail("incomplete build receipt")
        work = local(ROOT / "tmp/fastbee-idf" / env.split("-")[0] / digest([source, base.name])[:10])
        pio = local(work / "p")
        status["work"] = str(work)
        ctx = dict(root=ROOT, env=env, run=run_dir, work=work, pio=pio,
                   artifacts=local(base / "pio"), source=source, tools=tools, log=print)
        if mode == "build":
            work.mkdir(parents=True)
            arduino(ctx, manifest)
            validate_inputs(manifest, inputs(pio))
            built = build(ctx)
            if built["source"] != source or not built["cold"]:
                raise ValueError("source mismatch: IDF result")
            save(run_dir / "built.json", built)
            info = dict(source=source, env=env, run=run_dir.name, pio=tree(ctx["artifacts"]),
                        idf=tree(run_dir / "idf"), result=sha(run_dir / "built.json"),
                        baseline=sha(run_dir / "baseline.json"))
            if not info["idf"] or not info["pio"]:
                fail("empty IDF or Arduino artifacts")
            save(run_dir / "receipt.json", info)
        else:
            validate_inputs(manifest, read(base / "inputs.json"))
            verify_files(base, {"built.json": info["result"], "baseline.json": info["baseline"]})
            verify_files(base / "idf", info["idf"])
            verify_files(ctx["artifacts"], info["pio"])
            validate_inputs(manifest, inputs(pio))
            built = read(base / "built.json")
            status["build"] = base.name
        status["frameworks"] = check_frameworks(ctx, base)
        baseline = read(base / "baseline.json")
        if baseline["jobLimit"] != built["jobLimit"] or built["ninjaPool"]["depth"] != built["jobLimit"]:
            raise ValueError("PlatformIO and IDF job limits differ")
        verify_baseline(ctx, baseline)
        if mode == "compare":
            ctx["build_run"] = base
            report = compare(ctx, built)
            report["frameworks"] = status["frameworks"]
        validate_inputs(manifest, inputs(ROOT))
        validate_inputs(manifest, inputs(pio))
        validate_inputs(status["analysis"], {p.name: sha(p) for p in HERE.glob("compare*.py")})
        verify_files(base / "idf", info["idf"])
        verify_files(ctx["artifacts"], info["pio"])
        if mode == "build":
            pointer = output / (run_dir.name + ".tmp")
            save(pointer, info)
        else:
            write_report(ctx, report)
            status["reportSHA256"] = sha(run_dir / "compare.json")
        status["exit"] = 0
    except Exception:
        (run_dir / "failure.txt").write_text(traceback.format_exc(), encoding="utf-8")
        raise
    finally:
        status["end"] = stamp()
        save(run_dir / "status.json", status)
    if pointer is not None:
        try:
            pointer.replace(latest)
        except OSError:
            (run_dir / "failure.txt").write_text(traceback.format_exc(), encoding="utf-8")
            status.update(exit=1, end=stamp(), phase="publish-pointer")
            save(run_dir / "failed.json", status)
            (run_dir / "failed.json").replace(run_dir / "status.json")
            raise


def main(argv):
    try:
        if argv == ["prepare"]:
            run("prepare", None)
        elif len(argv) == 2 and argv[0] in ("build", "compare") and argv[1] in BUILD_TARGETS:
            run(*argv)
        else:
            raise ValueError("Unsupported IDF target")
        return 0
    except Exception as exc:
        print(f"IDF: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
