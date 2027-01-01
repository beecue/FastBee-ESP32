"""Prepare or run the fixed Jazzy Agent host probe. Only 'fetch' uses the Internet."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import signal
import subprocess
import sys
import tarfile
import time
import urllib.request


HERE = Path(__file__).resolve().parent
CACHE = HERE.parents[2] / "tmp" / "fastbee-jazzy-agent"
SOURCES = CACHE / "sources"
AGENT = "lib/micro_ros_agent/micro_ros_agent"
CLIENT = "bin/fastbee_jazzy_probe"
REPOSITORIES = {
    "micro-ROS/micro-ROS-Agent", "micro-ROS/micro_ros_msgs", "eProsima/micro-CDR",
    "eProsima/Micro-XRCE-DDS-Client", "eProsima/Micro-XRCE-DDS-Agent",
}
PATH = "/usr/bin:/bin:/usr/sbin:/sbin"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def read_lock():
    lock = json.loads((HERE / "jazzy.lock.json").read_text("utf-8"))
    require((lock["schema"], lock["ros"], lock["platform"]) == (1, "jazzy", "ubuntu-24.04-x86_64"),
            "Unexpected Agent platform")
    repos = [item["repository"] for item in lock["sources"]]
    require(len(repos) == len(REPOSITORIES) and set(repos) == REPOSITORIES, "Invalid source set")
    for item in lock["sources"]:
        require(re.fullmatch("[a-f0-9]{40}", item["commit"]) and
                re.fullmatch("[a-f0-9]{64}", item["sha256"]), "Invalid source pin")
    return lock


def archive(item):
    return SOURCES / (item["repository"].split("/")[1] + "-" + item["commit"] + ".tar.gz")


def verify(item):
    path = archive(item)
    require(not path.is_symlink() and path.is_file() and digest(path) == item["sha256"],
            f"Missing or corrupt archive {path.name}")
    return path


def fetch(lock):
    SOURCES.mkdir(parents=True, exist_ok=True)
    for item in lock["sources"]:
        dest = archive(item)
        if not dest.exists():
            url = "https://codeload.github.com/{repository}/tar.gz/{commit}".format(**item)
            with urllib.request.urlopen(url, timeout=60) as response:
                require(response.url == url, "Unexpected archive redirect")
                data = response.read(8 * 1024 * 1024)
            require(hashlib.sha256(data).hexdigest() == item["sha256"], "Upstream digest mismatch")
            with dest.open("xb") as stream:
                stream.write(data)
        print(verify(item).name)


def member_ok(member, root):
    path = PurePosixPath(member.name)
    return (not path.is_absolute() and path.parts[:1] == (root,) and ".." not in path.parts and
            "\\" not in member.name and (member.isfile() or member.isdir()))


def archive_root(item):
    # The firmware SDK URL spells micro-CDR differently from GitHub's archive root.
    name = item["repository"].split("/")[1]
    if name == "micro-CDR":
        name = "Micro-CDR"
    return name + "-" + item["commit"]


def unpack(item, dest):
    path = verify(item)
    root = archive_root(item)
    with tarfile.open(path, "r:gz") as tar:
        members = tar.getmembers()
        require(members and all(member_ok(m, root) for m in members), "Unsafe archive member")
        tar.extractall(dest, members, filter="data")
    return dest / root


def identity(lock):
    info = platform.freedesktop_os_release()
    require((info["ID"], info["VERSION_ID"], platform.machine()) == ("ubuntu", "24.04", "x86_64"),
            "Use the Ubuntu 24.04 amd64 Jazzy environment")
    packages = subprocess.check_output(
        ["/usr/bin/dpkg-query", "-W", "-f=${Package} ${Version} ${db:Status-Status}\n",
         "ros-jazzy-*", "cmake", "gcc", "g++", "libspdlog-dev", "libfmt-dev"],
        text=True, env={"PATH": PATH, "LANG": "C.UTF-8"}, timeout=20)
    versions = {}
    for row in packages.splitlines():
        if row.endswith(" installed"):
            name, version, _ = row.split()
            versions[name] = version
    for name, version in lock["packages"].items():
        require(versions.get(name, "").split("-")[0] == version, "Wrong package " + name)
    scripts = {p.name: digest(p) for p in HERE.iterdir() if p.is_file()}
    binaries = ["/usr/bin/python3", "/usr/bin/cmake", "/usr/bin/g++", "/usr/bin/gcc",
                "/opt/ros/jazzy/lib/libfastrtps.so", "/opt/ros/jazzy/lib/libfastcdr.so"]
    return {"packages": versions, "scripts": scripts, "tools": {p: digest(Path(p)) for p in binaries},
            "sources": {verify(item).name: item["sha256"] for item in lock["sources"]}}


def setup(work, prefix):
    home = work / "home"
    home.mkdir()
    env = dict(PATH=PATH, LANG="C.UTF-8", HOME=str(home), TMPDIR=str(work), ROS_HOME=str(home / "ros"),
               PYTHONDONTWRITEBYTECODE="1", PYTHONNOUSERSITE="1", PIP_NO_INDEX="1")
    raw = subprocess.check_output(
        ["/bin/bash", "--noprofile", "--norc", "-ec",
         "source /opt/ros/jazzy/local_setup.bash >&2; env -0"], cwd=work, env=env, timeout=30)
    env = dict(x.split("=", 1) for x in raw.decode().split("\0") if x)
    require(env.get("ROS_DISTRO") == "jazzy", "Jazzy environment missing")
    for key, value in (("CMAKE_PREFIX_PATH", str(prefix) + ":/opt/ros/jazzy"), ("AMENT_PREFIX_PATH", prefix),
                       ("LD_LIBRARY_PATH", prefix / "lib")):
        env[key] = os.pathsep.join(filter(None, [str(value), env.get(key)]))
    return env


def outputs(prefix):
    for exe in (AGENT, CLIENT):
        require((prefix / exe).is_file() and os.access(prefix / exe, os.X_OK), "Missing " + exe)
    return {str(p.relative_to(prefix)): digest(p) for p in prefix.rglob("*") if p.is_file()}


def build(lock, work, jobs):
    prefix = work / "install"
    prefix.mkdir()
    env = setup(work, prefix)
    sources = {item["repository"].split("/")[1]: unpack(item, work / "src") for item in lock["sources"]}
    projects = [
        (sources["micro-CDR"], "UCDR_SUPERBUILD=OFF UCDR_ISOLATED_INSTALL=OFF BUILD_SHARED_LIBS=OFF"),
        (sources["Micro-XRCE-DDS-Client"], "UCLIENT_SUPERBUILD=OFF UCLIENT_PROFILE_UDP=ON "
         "UCLIENT_PROFILE_SERIAL=ON UCLIENT_PROFILE_STREAM_FRAMING=ON UCLIENT_PROFILE_TCP=OFF "
         "UCLIENT_PROFILE_DISCOVERY=OFF BUILD_SHARED_LIBS=OFF"),
        # XRCE Agent 2.4.3 logs its endpoints via operator<<. Ubuntu 24.04's
        # external fmt 9 requires opting in to that spdlog/ostream fallback.
        (sources["Micro-XRCE-DDS-Agent"], "CMAKE_CXX_FLAGS=-DFMT_DEPRECATED_OSTREAM "
         "UAGENT_SUPERBUILD=OFF UAGENT_USE_SYSTEM_FASTDDS=ON "
         "UAGENT_USE_SYSTEM_FASTCDR=ON UAGENT_USE_SYSTEM_LOGGER=ON UAGENT_P2P_PROFILE=OFF "
         "UAGENT_CED_PROFILE=OFF UAGENT_SOCKETCAN_PROFILE=OFF UAGENT_DISCOVERY_PROFILE=OFF "
         "UAGENT_BUILD_EXECUTABLE=OFF UAGENT_BUILD_TESTS=OFF BUILD_SHARED_LIBS=ON"),
        (sources["micro_ros_msgs"], ""),
        (sources["micro-ROS-Agent"] / "micro_ros_agent", "MICROROSAGENT_SUPERBUILD=OFF UROSAGENT_GENERATE_PROFILE=OFF"),
        (HERE, ""),
    ]
    with (work / "build.log").open("xb") as log:
        for i, (src, options) in enumerate(projects):
            folder = work / ("build-" + str(i))
            print("Building", src.name, flush=True)
            configure = ["cmake", "-S", src, "-B", folder, "-DCMAKE_BUILD_TYPE=Release",
                         "-DCMAKE_INSTALL_PREFIX=" + str(prefix), "-DCMAKE_INSTALL_LIBDIR=lib",
                         "-DBUILD_TESTING=OFF", "-DPython3_EXECUTABLE=/usr/bin/python3",
                         "-DFETCHCONTENT_FULLY_DISCONNECTED=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                         "-DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=ON", *["-D" + opt for opt in options.split()]]
            for command in (configure, ["cmake", "--build", folder, "--target", "install", "--parallel", str(jobs)]):
                log.write(("\n" + " ".join(map(str, command)) + "\n").encode())
                log.flush()
                with subprocess.Popen(command, env=env, cwd=work, stdout=log, stderr=subprocess.STDOUT,
                                      start_new_session=True) as job:
                    try:
                        code = job.wait(timeout=1800)
                    except (subprocess.TimeoutExpired, KeyboardInterrupt):
                        # Do not leave descendants building after the coordinator releases its lock.
                        if job.poll() is None:
                            os.killpg(job.pid, signal.SIGKILL)
                        raise
                    if code:
                        raise subprocess.CalledProcessError(code, command)
    return outputs(prefix)


def validate_observation(mode, data):
    expected = [-1001, -1002, -1003, 2001, 2002, 2003]
    require(mode in ("udp", "serial") and data.get("mode") == mode
            and data.get("domain") == 20 and data.get("topic") == "/fastbee/jazzy_probe/int32",
            "Wrong endpoint or transport")
    require(data.get("observed") == expected and data.get("acknowledged") == expected, "Missing or stale samples")
    exits = data.get("agentExit", [])
    require(data.get("sessions") == [1, 2] and data.get("publishers") == [0, 1, 0, 1, 0]
            and len(exits) == 2 and all(code in (0, -2) for code in exits) and data.get("clientExit") == 0
            and data.get("lost") is True and data.get("cleanup") is True, "Incomplete recovery")


def validate_build(record, inputs, prefix):
    require(record["action"] == "build" and record["state"] == "PASS" and record["inputs"] == inputs
            and record["outputs"] == outputs(prefix), "Build stale or incomplete")


def loopback(mode, work, prefix):
    env = setup(work, prefix)
    env.update(ROS_DOMAIN_ID="20", RMW_IMPLEMENTATION="rmw_fastrtps_cpp")
    namespaces = [os.readlink("/proc/self/ns/" + k) for k in ("net", "ipc", "mnt")]
    command = ["/usr/bin/unshare", "--user", "--map-root-user", "--net", "--ipc", "--mount",
               "--propagation", "private", "--pid", "--fork", "--kill-child", "--mount-proc",
               "/usr/bin/python3", "-B", HERE / "isolated.py", mode, prefix / AGENT, prefix / CLIENT, *namespaces]
    with (work / "isolated.log").open("xb") as log:
        subprocess.run(command, env=env, cwd=work, stdout=log, stderr=subprocess.STDOUT, timeout=165, check=True)
    evidence = json.loads((work / "observation.json").read_text("utf-8"))
    validate_observation(mode, evidence)
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("fetch", "build", "udp", "serial"))
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=2)
    args = parser.parse_args()
    lock = read_lock()
    if args.action == "fetch":
        fetch(lock)
        return
    require(sys.platform == "linux" and sys.version_info >= (3, 12), "Use /usr/bin/python3 on Ubuntu 24.04")
    work = CACHE / f"{args.action}-{time.time_ns()}"
    work.mkdir(parents=True)
    print(work, flush=True)
    report = {"action": args.action, "state": "FAIL", "hardware": "NOT_RUN", "firmware": "NOT_RUN",
              "motion": "NOT_RUN", "simulation": "NOT_RUN"}
    try:
        inputs = report["inputs"] = identity(lock)
        if args.action == "build":
            report["outputs"] = build(lock, work, args.jobs)
        else:
            chosen = sorted(CACHE.glob("build-*/result.json"))[-1:]
            require(chosen, "Run build first")
            record = json.loads(chosen[0].read_text("utf-8"))
            prefix = chosen[0].parent / "install"
            validate_build(record, inputs, prefix)
            report["build"] = {"directory": prefix.parent.name, "sha256": digest(chosen[0])}
            report["observation"] = loopback(args.action, work, prefix)
            require(record["outputs"] == outputs(prefix), "Install changed during observation")
        require(identity(read_lock()) == inputs, "Inputs changed during run")
        report["state"] = "PASS"
    finally:
        (work / "result.json").write_text(json.dumps(report, indent=2) + "\n", "utf-8")
        print(args.action, report["state"], work / "result.json", flush=True)


if __name__ == "__main__":
    main()
