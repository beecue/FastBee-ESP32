"""Offline Jazzy profile diagnostics. No device, network or control API."""
import argparse
import hashlib
import json
import re
from pathlib import Path

from robot_contract import (Blocked, ROS_NAME, TOPICS, digest, fields, label, read_json,
                            require, uint, verdict)

TYPES = dict(TOPICS, uptime=("pub", "std_msgs/msg/Float32"),
             uptime_seconds=("pub", "std_msgs/msg/Float32"),
             internal_free_bytes=("pub", "std_msgs/msg/Int32"),
             battery=("pub", "std_msgs/msg/Float32"))
RATES = dict(imu=20, odom_raw=20, scan=10, cmd_vel=20, servo_s1=10, servo_s2=10)
PROFILES = {}
for capacity in ("F4R0", "F4R2", "F16R8"):
    if capacity != "F16R8":
        PROFILES[capacity + "-telemetry"] = (capacity, "serial", ["uptime_seconds", "internal_free_bytes"])
    for leaf in ("uptime", "odom_raw"):
        PROFILES[capacity + ("-screen-" if capacity == "F16R8" else "-web-") + leaf] = (
            capacity, "udp", [leaf])
for variant, capacity, transport, scan in (
    ("F16R8-standard", "F16R8", "serial", False),
    ("F16R8-full", "F16R8", "udp", True),
    ("F4R2-vehicle-serial", "F4R2", "serial", False),
    ("F4R2-vehicle", "F4R2", "udp", True),
    ("F4R2-vehicle-no-scan", "F4R2", "udp", False),
):
    names = [k for k in TOPICS if scan or k != "scan"]
    PROFILES[variant] = (capacity, transport, names)
    PROFILES[variant + "-battery"] = (capacity, transport, names + ["battery"])


def template(profile, namespace="/", domain=20, robot=None):
    require(isinstance(profile, str) and profile in PROFILES, "PROFILE")
    capacity, transport, names = PROFILES[profile]
    require(uint(domain, 0, 101) and isinstance(namespace, str) and len(namespace) < 48
            and (namespace == "/" or ROS_NAME.fullmatch(namespace)), "ROS_SCOPE")
    serial_pair = profile.endswith("-telemetry")
    if serial_pair:
        require(domain == 20 and namespace == "/", "FIXED_SERIAL")
    identity = {}
    prefix = ""
    if robot is not None:
        require(type(robot) is str and re.fullmatch("[a-z][a-z0-9]{0,15}", robot)
                and len(names) >= 6, "ROBOT_ID")
        prefix = "/qualification/" + robot
        require(namespace in ("/", prefix), "NAMESPACE_MISMATCH")
        namespace = prefix
        identity = dict(robot=robot, node="fastbee_" + robot, tfPrefix=robot + "/")
    topics = []
    for name in names:
        direction, msg = TYPES[name]
        # RobotConfig uses absolute mappings. A node namespace does not remap them.
        topic = ("/fastbee/" if serial_pair else prefix + "/") + name
        topics.append(dict(topic=topic, direction=direction, type=msg,
                           hz=1 if len(names) == 1 else RATES.get(name, 1),
                           depth=1, history="KEEP_LAST", durability="VOLATILE",
                           reliability="RELIABLE" if name in ("odom_raw", "scan") else "BEST_EFFORT"))
    return dict(**identity, version=2 if identity else 1, distro="jazzy", profile=profile, namespace=namespace, domain=domain,
                environment="esp32s3-" + capacity + ("-ros" if capacity.startswith("F4") else ""),
                flashMiB=16 if capacity == "F16R8" else 4, psramMiB=int(capacity[-1]),
                transport=transport, web=not serial_pair, topics=topics, runId=None, boardId=None,
                firmwareSha256=None, configSha256=None, webSha256=None)


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False)


def validate(scope):
    require(type(scope) is dict, "SCHEMA")
    expected = template(scope.get("profile"), scope.get("namespace"), scope.get("domain"), scope.get("robot"))
    for k in ("runId", "boardId", "firmwareSha256", "configSha256", "webSha256"):
        value = scope.get(k)
        if k == "webSha256" and not expected["web"]:
            continue
        require(label(value) if k.endswith("Id") else digest(value), "IDENTITY")
        expected[k] = value
    require(canonical(scope) == canonical(expected), "SCOPE")
    return expected


def check(scope, report):
    expected = validate(scope)
    fields(report, ("scopeSha256", "windowMs", "endpoints"))
    require(report["scopeSha256"] == hashlib.sha256(canonical(scope).encode()).hexdigest(), "BINDING")
    ms = report["windowMs"]
    require(uint(ms, 10000, 3600000), "WINDOW")
    remaining = {t["topic"]: t for t in expected["topics"]}
    rows = report["endpoints"]
    require(type(rows) is list and len(rows) == len(remaining), "COUNT")
    for row in rows:
        require(type(row) is dict and isinstance(row.get("topic"), str), "ENDPOINT")
        spec = remaining.pop(row["topic"], None)
        require(spec is not None, "TOPIC")
        fields(row, (*spec, "instances", "received", "maxGapMs", "ageMs"))
        require(canonical({k: row[k] for k in spec}) == canonical(spec), "CONTRACT")
        require(uint(row["instances"], 1, 1), "DUPLICATE_ENDPOINT")
        # Observe subscription discovery only. Never request motion for a frequency test.
        if spec["direction"] == "sub":
            require(all(row[k] is None for k in ("received", "maxGapMs", "ageMs")), "READ_ONLY")
            continue
        count, gap, age = row["received"], row["maxGapMs"], row["ageMs"]
        hz = spec["hz"]
        require(uint(count, 1) and 95 * ms * hz <= count * 100000 <= 105 * ms * hz, "RATE")
        require(uint(gap, 1, 2000 // hz) and uint(age, 0, gap)
                and gap * (count + 1) >= ms, "STALE")
    return verdict(profile=expected["profile"], endpointCount=len(rows), observationOnly=True)


def fleet(entries):
    """Cross-check 2-4 versioned, independently bound endpoint observations."""
    require(type(entries) is list and 2 <= len(entries) <= 4, "FLEET_COUNT")
    batch = None
    used = {key: set() for key in ("robot", "boardId", "configSha256")}
    for entry in entries:
        fields(entry, ("scope", "report", "observed"))
        scope = entry["scope"]
        check(scope, entry["report"])
        require(scope["version"] == 2, "QUALIFIED_SCOPE_REQUIRED")
        actual = entry["observed"]
        keys = ("robot", "node", "namespace", "tfPrefix", "domain", "transport", "boardId")
        fields(actual, keys)
        require(canonical(actual) == canonical({k: scope[k] for k in keys}), "FLEET_OWNER")
        pair = (scope["domain"], scope["runId"])
        require(batch is None or pair == batch, "FLEET_BATCH")
        batch = pair
        for key, values in used.items():
            require(scope[key] not in values, "FLEET_REUSE")
            values.add(scope[key])
    return verdict(vehicles=len(entries), observationOnly=True, commandAuthorized=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    new = sub.add_parser("template")
    new.add_argument("profile", choices=sorted(PROFILES))
    new.add_argument("--namespace", default="/")
    new.add_argument("--robot", help="qualified multi-topic vehicle, e.g. rb1")
    new.add_argument("--domain", type=int, default=20)
    review = sub.add_parser("check")
    for key in ("scope", "report"):
        review.add_argument(key, type=Path)
        review.add_argument(key + "_sha256")
    draft = sub.add_parser("draft")
    draft.add_argument("scope", type=Path)
    draft.add_argument("scope_sha256")
    group = sub.add_parser("fleet")
    group.add_argument("file", type=Path)
    group.add_argument("sha256")
    sub.add_parser("profiles")
    args = parser.parse_args()
    try:
        if args.action == "template":
            result = template(args.profile, args.namespace, args.domain, args.robot)
        elif args.action == "profiles":
            result = sorted(PROFILES)
        elif args.action == "fleet":
            result = fleet(read_json(args.file, args.sha256, 262144))
        elif args.action == "draft":
            scope = read_json(args.scope, args.scope_sha256, 65536)
            validate(scope)
            result = dict(scopeSha256=hashlib.sha256(canonical(scope).encode()).hexdigest(),
                          windowMs=None, endpoints=[dict(t, instances=None, received=None,
                                                         maxGapMs=None, ageMs=None)
                                                    for t in scope["topics"]])
        else:
            result = check(read_json(args.scope, args.scope_sha256, 65536),
                           read_json(args.report, args.report_sha256, 65536))
    except Blocked as exc:
        result = verdict(str(exc))
    except (OSError, ValueError, RecursionError):
        result = verdict("INVALID_INPUT")
    print(json.dumps(result, indent=2))
    return int(isinstance(result, dict) and result.get("preflight") == "BLOCKED")


if __name__ == "__main__":
    raise SystemExit(main())
