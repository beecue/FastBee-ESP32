"""Offline PlatformIO / ESP-IDF entry points. Only an explicit S3 trial may open a package."""
import hashlib
import json
import os
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
LOCK = HERE / "jazzy.lock.json"
TARGET = "esp32s3-F16R8"
STANDALONE = {"esp32s3-F4R0-ros": 0, "esp32s3-F4R2-ros": 2}
CONTROL = {"esp32s3-F4R0-ros": "5", "esp32s3-F4R2-ros": "6"}
CONTROL_BOARD = "esp32-s3-devkitc-1"
BASE_GROUPS = {"scalar", "odometry"}
VEHICLE_GROUPS = BASE_GROUPS | {"motion", "sensors"}
CONTROL_FEATURES = ("WEB_SERVER", "WEB_STATIC", "WEB_API", "AUTH", "SESSION", "PERIPH_EXEC",
                    "DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "CHASSIS", "ODOMETRY",
                    "IMU_ICM42670P", "ROBOT_BATTERY", "LIDAR_MS200")
PREFIX = "FASTBEE_ENABLE_MICRO_ROS"
GROUPS = {
    "scalar": ["std_msgs/Float32", "std_msgs/Bool", "std_msgs/Int32", "std_msgs/UInt16"],
    "motion": ["geometry_msgs/Twist"],
    "sensors": ["sensor_msgs/Imu"],
    "odometry": ["nav_msgs/Odometry"],
    "scan": ["sensor_msgs/LaserScan"],
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def locked():
    lock = json.loads(LOCK.read_text(encoding="utf-8"))
    component, sdk = lock["component"], lock["sdk"]
    if (component["repository"] != "https://github.com/micro-ROS/micro_ros_espidf_component"
            or component["distribution"] != "jazzy" or component["version"] != "24.0.0"
            or sdk["idf"] != "5.5.4" or sdk["target"] != "esp32s3"
            or sdk["compiler"] != "esp-14.2.0_20260121" or sdk["arduino"] != "3.3.8"
            or sdk["board"] != "esp32-s3-devkitc1-n16r8"):
        raise ValueError("expected the Jazzy 24.0.0 S3/IDF 5.5.4 lock")
    sources, trees = lock["sources"], lock["treeSha256"]
    if (len(sources) != 29 or sources.keys() != trees.keys()
            or set(component["sha256"]) != {"CMakeLists.txt", "libmicroros.mk", "esp32_toolchain.cmake.in",
                                            "colcon.meta", "idf_component.yml"}
            or not all(re.fullmatch(r"https://github\.com/[\w.-]+/[\w.-]+", url) for url in sources)
            or not all(re.fullmatch("[0-9a-f]{40}", commit) for commit in (component["commit"], *sources.values()))
            or not all(re.fullmatch("[0-9a-f]{64}", digest)
                       for digest in (component["treeSha256"], *component["sha256"].values(), *trees.values()))):
        raise ValueError("incomplete or unpinned Jazzy sources")
    return lock


def identity(plan):
    component = plan["lock"]["component"]
    if plan["lockSha256"] != sha(LOCK):
        raise ValueError("Jazzy lock changed during build")
    return dict(distribution=component["distribution"], componentVersion=component["version"],
                componentCommit=component["commit"], lockSha256=plan["lockSha256"])


def profile(transport, groups, firmware=None, *, control=None):
    if transport not in ("udp", "serial") or not groups or not set(groups) <= set(GROUPS):
        raise ValueError("unknown micro-ROS transport or message profile")
    lock = locked()
    compact = control is not None and set(groups) == BASE_GROUPS
    if control is not None:
        vehicle = control == "esp32s3-F4R2-ros" and set(groups) in (VEHICLE_GROUPS, VEHICLE_GROUPS | {"scan"})
        if (firmware is not None or control not in CONTROL or not (compact or vehicle)
                or (transport == "serial" and (compact or "scan" in groups))):
            raise ValueError("F4 control requires UDP or a dedicated F4R2 serial vehicle without scan")
        lock["sdk"].update(board=CONTROL_BOARD, flashMiB=4, psramMiB=STANDALONE[control],
                           status="UNVERIFIED", application="fastbee-control",
                           partitionSha256=sha(HERE.parents[1] / "partitions/4MB.csv"))
    elif firmware is not None:
        if firmware not in STANDALONE or transport != "serial" or set(groups) != {"scalar"}:
            raise ValueError("standalone firmware requires S3 F4, serial and scalar only")
        sdk = lock["sdk"]
        del sdk["arduino"]
        sdk.update(board="yahboom-microros-robot", flashMiB=4, psramMiB=STANDALONE[firmware],
                   status="UNVERIFIED", partitionSha256=sha(HERE.parents[1] / "partitions/4MB.csv"))
    scan = "scan" in groups
    standard = set(groups) != {"scalar"}
    udp = transport == "udp"
    return {
        "schema": 2,
        "target": control or firmware or TARGET,
        "lock": lock,
        "lockSha256": sha(LOCK),
        "transport": transport,
        "messages": sorted(name for group in groups for name in GROUPS[group]),
        "rmw": {
            "RMW_UXRCE_TRANSPORT": "udp" if udp else "custom",
            "RMW_UXRCE_MAX_SESSIONS": 1,
            "RMW_UXRCE_MAX_NODES": 1,
            "RMW_UXRCE_MAX_WAIT_SETS": 1,
            # Only compact F4 control uses a single mapping without subscriptions.
            "RMW_UXRCE_MAX_PUBLISHERS": 1 if compact else 4 if scan else 3 if standard else 2,
            "RMW_UXRCE_MAX_SUBSCRIPTIONS": 1 if compact else 4 if standard else 2,
            "RMW_UXRCE_MAX_HISTORY": 1 if compact else 4 if standard else 2,
            "RMW_UXRCE_NODE_NAME_MAX_LENGTH": 96,
            "RMW_UXRCE_TOPIC_NAME_MAX_LENGTH": 128,
            "RMW_UXRCE_STREAM_HISTORY_INPUT": 2,
            "RMW_UXRCE_STREAM_HISTORY_OUTPUT": 8 if scan else 4,
            "RMW_UXRCE_ENTITY_CREATION_TIMEOUT": 100,
            "RMW_UXRCE_ENTITY_DESTROY_TIMEOUT": 0,
            "RMW_UXRCE_PUBLISH_RELIABLE_TIMEOUT": 40,
            "RMW_UXRCE_ALLOW_DYNAMIC_ALLOCATIONS": "OFF",
            "RMW_UXRCE_GRAPH": "OFF",
        },
        "xrce": {
            "UCLIENT_MAX_SESSION_CONNECTION_ATTEMPTS": 2,
            "UCLIENT_MIN_SESSION_CONNECTION_INTERVAL": 100,
            "UCLIENT_PROFILE_DISCOVERY": "OFF",
            "UCLIENT_PROFILE_SERIAL": "OFF",
            "UCLIENT_PROFILE_TCP": "OFF",
            "UCLIENT_PROFILE_CAN": "OFF",
            "UCLIENT_PROFILE_SHARED_MEMORY": "OFF",
            "UCLIENT_PROFILE_UDP": "ON" if udp else "OFF",
            "UCLIENT_PROFILE_CUSTOM_TRANSPORT": "OFF" if udp else "ON",
            "UCLIENT_PROFILE_STREAM_FRAMING": "OFF" if udp else "ON",
            "UCLIENT_UDP_TRANSPORT_MTU" if udp else "UCLIENT_CUSTOM_TRANSPORT_MTU": 512,
        },
    }


def selected(target, defines):
    names = [PREFIX] + [PREFIX + "_" + key.upper() for key in ("udp", "serial", *GROUPS)]
    enabled = set()
    for key, value in defines.items():
        if not key.startswith((PREFIX, "FASTBEE_ENABLE_MICROROS")):
            continue
        if key not in names or str(value) not in ("0", "1"):
            raise ValueError("invalid micro-ROS option: " + key)
        if str(value) == "1":
            enabled.add(key)
    if target in CONTROL:
        required = ("FASTBEE_CUSTOM_FEATURES", "FASTBEE_ENABLE_ROBOT_CONSOLE",
                    "FASTBEE_ENABLE_ROBOT_PREVIEW", "FASTBEE_ROBOT_DEVELOPMENT",
                    *("FASTBEE_ENABLE_" + key for key in CONTROL_FEATURES))
        groups = [key for key in GROUPS if PREFIX + "_" + key.upper() in enabled]
        transports = [x for x in ("udp", "serial") if PREFIX + "_" + x.upper() in enabled]
        if (PREFIX not in enabled or len(transports) != 1
                or ("scan" in groups) != (str(defines.get("FASTBEE_ENABLE_LIDAR_FULL_SCAN", "0")) == "1")
                or str(defines.get("FASTBEE_ROBOT_PROFILE")) != CONTROL[target]
                or str(defines.get("FASTBEE_USE_PSRAM")) != ("1" if STANDALONE[target] else "0")
                or not all(str(defines.get(k)) == "1" for k in required)
                or any(k.startswith("FASTBEE_BOARD_") and str(v) != "0" for k, v in defines.items())):
            raise ValueError("invalid FastBee F4 control or memory profile")
        return profile(transports[0], groups, control=target)
    if not enabled:
        return None
    required = ("FASTBEE_CUSTOM_FEATURES", "FASTBEE_ENABLE_ROBOT_CONSOLE", "FASTBEE_ENABLE_ROBOT_PREVIEW",
                "FASTBEE_USE_PSRAM", "FASTBEE_ROBOT_DEVELOPMENT")
    if (target != TARGET or PREFIX not in enabled or str(defines.get("FASTBEE_ROBOT_PROFILE")) != "4"
            or not all(str(defines.get(k)) == "1" for k in required)
            or any(k.startswith("FASTBEE_BOARD_") and str(v) != "0" for k, v in defines.items())):
        raise ValueError("micro-ROS requires the custom S3-F16R8 development console")
    transports = [x for x in ("udp", "serial") if PREFIX + "_" + x.upper() in enabled]
    if len(transports) != 1:
        raise ValueError("select exactly one micro-ROS transport")
    return profile(transports[0], [key for key in GROUPS if PREFIX + "_" + key.upper() in enabled])


def archive_check(archive):
    """Require a regular ar archive with real 32-bit little-endian Xtensa relocatable objects."""
    objects = 0
    with archive.open("rb") as f:
        if f.read(8) != b"!<arch>\n":
            raise ValueError("expected a static libmicroros.a")
        size = os.fstat(f.fileno()).st_size
        while f.tell() < size:
            header = f.read(60)
            if len(header) != 60 or header[-2:] != b"\x60\n" or not header[48:58].strip().isdigit():
                raise ValueError("malformed micro-ROS archive")
            length = int(header[48:58])
            end = f.tell() + length + length % 2
            if end > size:
                raise ValueError("truncated micro-ROS archive")
            if header[:16].rstrip() not in (b"/", b"//", b"/SYM64/"):
                elf = f.read(20)
                if length < 52 or elf[:7] != b"\x7fELF\x01\x01\x01" or elf[16:20] != b"\x01\x00\x5e\x00":
                    raise ValueError("libmicroros.a contains a non-Xtensa object")
                objects += 1
            f.seek(end)
    if not objects:
        raise ValueError("empty micro-ROS archive")


def verify_config(include, plan):
    def header(path):
        found = [p for p in (include / path, *(d / path for d in include.iterdir() if d.is_dir())) if p.is_file()]
        if len(found) != 1:
            raise ValueError("missing or duplicate micro-ROS header " + path)
        return found[0].read_text(encoding="utf-8")

    rmw = header("rmw_microxrcedds_c/config.h")
    client = header("uxr/client/config.h")

    def defined(text, key, value=None):
        # A feature guarded by #ifdef remains enabled even if the replacement text is zero.
        suffix = r"[ \t]+" + str(value) if value is not None else r"(?:[ \t]+.*)?"
        return bool(re.search(r"^[ \t]*#define[ \t]+" + key + suffix + r"[ \t]*$", text, re.M))

    for key, value in plan["rmw"].items():
        if isinstance(value, int) and not defined(rmw, key, value):
            raise ValueError("micro-ROS pool mismatch: " + key)
        if value == "OFF" and defined(rmw, key):
            raise ValueError("unexpected micro-ROS option: " + key)
    udp = plan["transport"] == "udp"
    for suffix in ("UDP", "CUSTOM", "TCP", "SERIAL", "IPV4", "IPV6"):
        want = suffix in (("UDP", "IPV4") if udp else ("CUSTOM",))
        if defined(rmw, "RMW_UXRCE_TRANSPORT_" + suffix) != want:
            raise ValueError("micro-ROS transport mismatch")
    for key, value in plan["xrce"].items():
        if isinstance(value, int):
            if not defined(client, key.replace("UCLIENT_", "UXR_CONFIG_"), value):
                raise ValueError("XRCE limit mismatch: " + key)
        elif defined(client, key) != (value == "ON"):
            raise ValueError("XRCE profile mismatch: " + key)


def contents(root):
    files = {}
    for p in sorted(root.rglob("*")):
        if p.is_symlink() or not p.resolve().is_relative_to(root):
            raise ValueError("micro-ROS package cannot contain external paths")
        if p.is_file() and p != root / "manifest.json":
            files[p.relative_to(root).as_posix()] = sha(p)
    return files


def package(plan):
    folder = os.environ.get("FASTBEE_MICRO_ROS_DIR", "")
    pin = os.environ.get("FASTBEE_MICRO_ROS_SHA256", "").lower()
    if not folder or not re.fullmatch("[0-9a-f]{64}", pin):
        raise ValueError("set FASTBEE_MICRO_ROS_DIR and FASTBEE_MICRO_ROS_SHA256 (docs/robot-micro-ros-build.md)")
    root = Path(folder).resolve(strict=True)
    path = root / "manifest.json"
    if not path.is_file() or path.is_symlink() or sha(path) != pin:
        raise ValueError("untrusted micro-ROS package manifest")
    manifest = json.loads(path.read_text(encoding="utf-8"))
    if manifest.get("profile") != plan or not identity(plan).items() <= manifest.items():
        raise ValueError("micro-ROS component, SDK, transport or message profile mismatch")
    if manifest.get("files") != contents(root):
        raise ValueError("micro-ROS package files changed")
    include = root / "include"
    archive = root / "libmicroros.a"
    archive_check(archive)
    verify_config(include, plan)
    paths = [include, *(p for p in sorted(include.iterdir()) if p.is_dir())]
    if any(re.search(r'[";$\r\n]', p.as_posix()) for p in paths):
        raise ValueError("unsupported micro-ROS package path")
    return root, pin, paths, archive


def configure_platformio(env, flags):
    definitions = {}
    for flag in flags:
        if not flag.startswith(("-DFASTBEE_", "-UFASTBEE_")):
            continue
        name, _, value = flag[2:].partition("=")
        if name.startswith((PREFIX, "FASTBEE_ENABLE_MICROROS")) and (name in definitions or flag.startswith("-U")):
            raise ValueError("ambiguous micro-ROS build flags")
        definitions[name] = value or "1"
    plan = selected(env.subst("$PIOENV"), definitions)
    if plan is None:
        return None
    if env.subst("$BOARD") != plan["lock"]["sdk"]["board"]:
        raise ValueError("micro-ROS board mismatch")
    root, pin, paths, archive = package(plan)
    identity = (str(root), pin)
    prior = env.get("__FASTBEE_MICRO_ROS")
    if prior is not None and tuple(prior) != identity:
        raise ValueError("micro-ROS inputs changed between PlatformIO hooks")
    if prior is None:
        env.AppendUnique(CPPPATH=[str(p) for p in paths], LIBS=[env.File(str(archive))])
        env.Replace(__FASTBEE_MICRO_ROS=identity)
    return pin


def configure_idf(target, defines):
    if target in CONTROL:
        raise ValueError("use the isolated PlatformIO configuration for FastBee F4 control")
    plan = selected(target, defines)
    if plan is None:
        return {"cmake": "", "sha256": None, "folders": []}
    root, pin, paths, archive = package(plan)
    lines = [
        'if(NOT IDF_TARGET STREQUAL "esp32s3" OR NOT CONFIG_ESPTOOLPY_FLASHSIZE_16MB)',
        '    message(FATAL_ERROR "micro-ROS SDK target mismatch")',
        'endif()',
        'idf_component_get_property(ros_main main COMPONENT_LIB)',
        f'add_prebuilt_library(fastbee_microros "{archive.as_posix()}" REQUIRES lwip)',
        'target_include_directories(fastbee_microros INTERFACE',
        *(f'    "{p.as_posix()}"' for p in paths),
        ')',
        'target_link_libraries(${ros_main} PUBLIC fastbee_microros)',
    ]
    return {"cmake": "\n".join(lines) + "\n", "sha256": pin, "folders": [root, HERE]}
