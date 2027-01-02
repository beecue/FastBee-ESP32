"""Explicit Linux/ESP-IDF dependency preparation. Never imported by a firmware build."""
import argparse
import hashlib
from importlib import metadata
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from integration import GROUPS, HERE, STANDALONE, archive_check, contents, identity, profile, sha, verify_config


def write(path, text):
    path.write_text(text, encoding="utf-8")


def dump(path, obj):
    write(path, json.dumps(obj, indent=2, sort_keys=True) + "\n")


def output(*argv, cwd=None):
    return subprocess.check_output(argv, cwd=cwd, text=True).strip()


def source_digest(path, commit):
    """Hash git ls-tree -rz followed by the corresponding cat-file --batch records.

    Recreate the records from disk to also catch checkout filters and newline changes.
    The pinned repositories contain only regular source files, without submodules.
    """
    path = path.resolve()
    tree = subprocess.check_output(["git", "ls-tree", "-rz", "--full-tree", commit], cwd=path)
    digest = hashlib.sha256(tree)
    for entry in tree.split(b"\0")[:-1]:
        metadata, name = entry.split(b"\t", 1)
        mode, kind, oid = metadata.split()
        file = path / os.fsdecode(name)
        if (mode not in (b"100644", b"100755") or kind != b"blob" or file.is_symlink()
                or not file.resolve().is_relative_to(path)):
            raise ValueError("unsupported source entry: " + str(file))
        data = file.read_bytes()
        digest.update(oid + b" blob " + str(len(data)).encode() + b"\n")
        digest.update(data)
        digest.update(b"\n")
    return digest.hexdigest()


def checkout(path, url, commit, tree_sha):
    if (not re.fullmatch(r"https://github\.com/[\w.-]+/[\w.-]+", url)
            or not re.fullmatch(r"[0-9a-f]{40}", commit) or not re.fullmatch(r"[0-9a-f]{64}", tree_sha)):
        raise ValueError("expected immutable GitHub commit and source digest")
    path.mkdir(parents=True, exist_ok=False)
    for args in (["init", "-q"], ["-c", "fetch.fsckObjects=true", "fetch", "--depth=1", "--no-tags",
                                "--no-recurse-submodules", url + ".git", commit],
                 ["-c", "core.autocrlf=false", "checkout", "-q", "--detach", "FETCH_HEAD"]):
        subprocess.run(["git", *args], cwd=path, check=True)
    if output("git", "rev-parse", "HEAD", cwd=path) != commit or source_digest(path, commit) != tree_sha:
        raise ValueError("wrong checkout: " + url)


def patch_meta(component, plan):
    path = component / "colcon.meta"
    meta = json.loads(path.read_text(encoding="utf-8"))
    # Both eProsima sources are already locked and staged by the parent workspace.
    meta["names"]["microcdr"] = {"cmake-args": ["-DUCDR_SUPERBUILD=OFF", "-DUCDR_ISOLATED_INSTALL=OFF"]}
    meta["names"]["microxrcedds_client"]["cmake-args"].extend(
        ["-DUCLIENT_SUPERBUILD=OFF", "-DUCLIENT_ISOLATED_INSTALL=OFF"])
    for package, options in (("microxrcedds_client", plan["xrce"]), ("rmw_microxrcedds", plan["rmw"])):
        args = meta["names"][package]["cmake-args"]
        args[:] = [arg for arg in args if arg.split("=")[0][2:] not in options]
        args.extend(f"-D{k}={v}" for k, v in options.items())
    dump(path, meta)


def stage(component, plan):
    """Keep upstream's toolchain, colcon flags and archive recipe. Remove floating clone steps."""
    lock = plan["lock"]
    spec = lock["component"]
    checkout(component, spec["repository"], spec["commit"], spec["treeSha256"])
    for name, digest in spec["sha256"].items():
        if sha(component / name) != digest:
            raise ValueError("unrecognized component input: " + name)
    make = component / "libmicroros.mk"
    original = make.read_text(encoding="utf-8")
    dev = original.index("$(EXTENSIONS_DIR)/micro_ros_dev/install:")
    src = original.index("$(EXTENSIONS_DIR)/micro_ros_src/src:")
    build = original.index("$(EXTENSIONS_DIR)/micro_ros_src/install:")
    found = set()
    for section, folder in ((original[dev:src], "micro_ros_dev"), (original[src:build], "micro_ros_src")):
        for branch, url, name in re.findall(r"git clone -b (\S+) (\S+) src/([\w.-]+);", section):
            if "embeddedrtps" in url.lower():
                continue
            expected = "ros2" if url.startswith("https://github.com/eProsima/") else "jazzy"
            if branch != expected or url in found or url not in lock["sources"] or name in (".", ".."):
                raise ValueError("unexpected Jazzy dependency: " + url)
            checkout(component / folder / "src" / name, url, lock["sources"][url], lock["treeSha256"][url])
            found.add(url)
    if found != set(lock["sources"]):
        raise ValueError("component dependency list changed")
    for name in re.findall(r"touch (src/[\w./-]+/COLCON_IGNORE);", original[src:build]):
        marker = component / "micro_ros_src" / name
        # The 24.0.0 recipe still names a logging plugin no longer present in Jazzy.
        if name == "src/rcl_logging/rcl_logging_log4cxx/COLCON_IGNORE" and not marker.parent.exists():
            continue
        marker.touch()
    recipe = (original[:dev] + "$(EXTENSIONS_DIR)/micro_ros_dev/install:\n"
              + "\tcd micro_ros_dev && colcon build --executor sequential --cmake-args -DBUILD_TESTING=OFF "
                "-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++\n"
              + original[build:].replace("colcon build ", "colcon build --executor sequential ")
                                .replace("-DTHIRDPARTY=ON", "-DTHIRDPARTY=OFF"))
    write(make, recipe)
    cmake = component / "CMakeLists.txt"
    # Upstream invokes make synchronously. There is no standalone libmicroros_project target.
    text = cmake.read_text(encoding="utf-8").replace(" -j -f libmicroros.mk", " -j1 -f libmicroros.mk")
    write(cmake, text.replace("add_dependencies(libmicroros-prebuilt libmicroros_project)", ""))
    patch_meta(component, plan)


def require_tools(plan):
    if (sys.platform != "linux" or not os.environ.get("IDF_PATH")
            or any(os.environ.get(k) for k in ("AMENT_PREFIX_PATH", "COLCON_PREFIX_PATH", "ROS_DISTRO"))):
        raise ValueError("use a clean Linux ESP-IDF shell without a sourced ROS environment")
    lock = plan["lock"]
    for name, version in lock["python"].items():
        if metadata.version(name) != version:
            raise ValueError(f"expected {name}=={version}")
    for tool in ("make", "git", "cmake", "ninja", "colcon", "gcc", "g++", "xtensa-esp32s3-elf-nm"):
        if not shutil.which(tool):
            raise ValueError("missing " + tool)
    idf_version = output("idf.py", "--version")
    compiler = output("xtensa-esp32s3-elf-gcc", "--version").splitlines()[0]
    if not re.fullmatch(r"ESP-IDF v?5\.5\.4", idf_version) or lock["sdk"]["compiler"] not in compiler:
        raise ValueError("ESP-IDF/xtensa-esp32s3 toolchain mismatch")
    return {"compiler": compiler, "idf": idf_version, "python": sys.version.split()[0],
            "cmake": output("cmake", "--version").splitlines()[0], "ninja": output("ninja", "--version"),
            "colcon": {d.name: d.version for d in metadata.distributions() if d.name.startswith("colcon-")}}


def build(plan):
    tools = require_tools(plan)
    tmp = HERE.parents[1] / "tmp"
    tmp.mkdir(exist_ok=True)
    project = Path(tempfile.mkdtemp(prefix="fastbee-ros-jazzy-", dir=tmp))
    if not re.fullmatch(r"[/\w.-]+", project.as_posix()):
        raise ValueError("the component makefile needs a simple path without spaces or shell metacharacters")
    print("Workspace", project, flush=True)
    component = project / "components" / "micro_ros_espidf_component"
    stage(component, plan)
    (project / "main").mkdir()
    write(project / "CMakeLists.txt",
          'cmake_minimum_required(VERSION 3.16)\n'
          'set(BUILD_WLAN_INTERFACE OFF CACHE BOOL "" FORCE)\n'
          'set(BUILD_ETHERNET_INTERFACE OFF CACHE BOOL "" FORCE)\n'
          'include("$ENV{IDF_PATH}/tools/cmake/project.cmake")\nproject(fastbee_ros_deps)\n')
    write(project / "main/CMakeLists.txt", "idf_component_register(REQUIRES micro_ros_espidf_component)\n")
    f4 = plan["target"] in STANDALONE
    standalone = f4 and plan["lock"]["sdk"]["board"] == "yahboom-microros-robot"
    write(project / "sdkconfig.defaults",
          ("CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y\n" if f4 else "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y\n")
          + "CONFIG_FREERTOS_HZ=1000\nCONFIG_LWIP_MAX_SOCKETS=16\n"
          "CONFIG_LWIP_IPV4=y\nCONFIG_LWIP_IPV6=y\nCONFIG_LWIP_SO_RCVBUF=y\n")
    if standalone:
        import firmware
        firmware.configure(project, plan)
    elif f4 and STANDALONE[plan["target"]]:
        with (project / "sdkconfig.defaults").open("a", encoding="utf-8") as defaults:
            defaults.write("CONFIG_SPIRAM=y\nCONFIG_SPIRAM_MODE_QUAD=y\nCONFIG_SPIRAM_BOOT_INIT=y\n")
    env = dict(os.environ, IDF_TARGET="esp32s3", IDF_COMPONENT_MANAGER="0", CMAKE_BUILD_PARALLEL_LEVEL="2",
               ROS_DISTRO="jazzy", GIT_ALLOW_PROTOCOL="file", PIP_NO_INDEX="1")
    # The official component generates the .a and headers during CMake configuration.
    subprocess.run(["idf.py", "reconfigure"], cwd=project, env=env, check=True)
    if '#define CONFIG_IDF_TARGET_ESP32S3 1' not in (project / "build/config/sdkconfig.h").read_text():
        raise ValueError("unexpected SDK target")
    if f4 and not standalone:
        config = (project / "build/config/sdkconfig.h").read_text().splitlines()
        quad = bool(STANDALONE[plan["target"]])
        if ("#define CONFIG_ESPTOOLPY_FLASHSIZE_4MB 1" not in config
                or ("#define CONFIG_SPIRAM 1" in config) != quad
                or ("#define CONFIG_SPIRAM_MODE_QUAD 1" in config) != quad):
            raise ValueError("unexpected F4 control SDK memory configuration")
    package = project / "package"
    package.mkdir()
    archive = package / "libmicroros.a"
    shutil.copyfile(component / archive.name, archive)
    shutil.copytree(component / "include", package / "include")
    archive_check(archive)
    verify_config(package / "include", plan)
    symbols = output("xtensa-esp32s3-elf-nm", "-g", "--defined-only", str(archive))
    required = ["rmw_init", "rmw_shutdown", "rmw_publish", "rmw_take", "rmw_uros_ping_agent_options",
                "rmw_uros_options_set_udp_address" if plan["transport"] == "udp"
                else "rmw_uros_options_set_custom_transport"]
    for name in plan["messages"]:
        namespace, message = name.split("/")
        required.append(f"rosidl_typesupport_c__get_message_type_support_handle__{namespace}__msg__{message}")
    actual = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    if not set(required) <= actual:
        raise ValueError("missing micro-ROS exports: " + ", ".join(sorted(set(required) - actual)))
    manifest = package / "manifest.json"
    dump(manifest, {**identity(plan), "profile": plan, "tools": tools, "files": contents(package),
                    "sdkconfig": sha(project / "sdkconfig"), "recipe": sha(Path(__file__)),
                    "meta": sha(component / "colcon.meta"), "symbols": sorted(required)})
    if standalone:
        firmware.build(project, env, plan, sha(manifest))
    else:
        print("FASTBEE_MICRO_ROS_DIR=" + str(package))
        print("FASTBEE_MICRO_ROS_SHA256=" + sha(manifest))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--transport", choices=("udp", "serial"), required=True)
    parser.add_argument("--groups", choices=tuple(GROUPS), nargs="+", required=True)
    parser.add_argument("--firmware", choices=tuple(STANDALONE), help="also build an isolated serial telemetry image")
    parser.add_argument("--control-sdk", choices=tuple(STANDALONE), help="prepare only the FastBee F4 control SDK")
    parser.add_argument("--build", action="store_true", help="fetch pinned dependencies and cross-compile")
    args = parser.parse_args()
    spec = profile(args.transport, sorted(set(args.groups)), args.firmware, control=args.control_sdk)
    if args.build:
        build(spec)
    else:
        print(json.dumps(spec, indent=2))
