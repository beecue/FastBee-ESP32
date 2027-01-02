"""Strict, offline scope and observation checks. No device or ROS imports."""

import hashlib
import json
import re
import stat
import time
from pathlib import Path

YAHBOOM = "esp32s3-F4R2"
REFERENCE = "esp32s3-F16R8"
ROS_DISTRO = "jazzy"
ROS_RMW = "rmw_fastrtps_cpp"
# Capacity is a constraint, never a positive identification of a board.
BOARDS = {
    "esp32s3-F8R0": (8, 0, 2),
    "esp32s3-F8R8": (8, 8, 4),
    "esp32s3-F16R0": (16, 0, 4),
    REFERENCE: (16, 8, 4),
    YAHBOOM: (4, 2, 4),
}
# MicroROS-ESP32/10485, MCU perspective. Not MicroROS-V2/20031.
FOUR_WHEEL = {
    "m1": [4, 5, 6, 7], "m2": [15, 16, 47, 48],
    "m3": [9, 10, 11, 12], "m4": [13, 14, 1, 2],
    "servo": [8, 21], "imu": [40, 39, 41], "lidar": [17, 18],
    "boot": [0], "key": [42], "led": [45], "beep": [46], "battery": [3],
    "consoleOrAgent": [43, 44], "expansion": [35, 36],
}
TOPICS = {
    "imu": ("pub", "sensor_msgs/msg/Imu"),
    "odom_raw": ("pub", "nav_msgs/msg/Odometry"),
    "scan": ("pub", "sensor_msgs/msg/LaserScan"),
    "cmd_vel": ("sub", "geometry_msgs/msg/Twist"),
    "beep": ("sub", "std_msgs/msg/UInt16"),
    "servo_s1": ("sub", "std_msgs/msg/Int32"),
    "servo_s2": ("sub", "std_msgs/msg/Int32"),
}
DIGESTS = ("buildSha256", "firmwareSha256", "webSha256", "configSha256",
           "loadSha256", "rollbackSha256", "wiringSha256")
SAFETY = ("TcmdMs", "ToutMs", "TstopMs", "DstopMm", "feedbackMethod",
          "isolationSha256", "driverTruthTableSha256")
MAX_INPUT = 32 * 1024 * 1024
ROS_NAME = re.compile(r"(?:/[a-zA-Z_][a-zA-Z0-9_]*)+")


class Blocked(ValueError):
    """Fixed codes only. Never echo untrusted fields."""


def require(ok, code):
    if not ok:
        raise Blocked(code)


def fields(obj, names):
    require(type(obj) is dict and obj.keys() == set(names), "SCHEMA")


def uint(value, low=0, high=2**53 - 1):
    return type(value) is int and low <= value <= high


def digest(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value) and value != "0" * 64


def label(value):
    return (isinstance(value, str) and re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9_.-]{0,95}", value)
            and value.lower() not in ("unknown", "unverified", "todo", "none", "null", "not_run", "tbd"))


def now_ms():
    return time.time_ns() // 1_000_000


def blank(names):
    return dict.fromkeys(names)


def _object(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "DUPLICATE_KEY")
    return result


def _reject_number(_):
    raise Blocked("INTEGER_REQUIRED")


def read_json(path, expected=None, limit=MAX_INPUT, *, measurements=False):
    require(not re.match(r"^(?:[\\/]{2}|[a-z]+://)", str(path), re.I), "LOCAL_JSON")
    path = Path(path)
    metadata = path.lstat()
    require(path.suffix.lower() == ".json" and stat.S_ISREG(metadata.st_mode)
            and metadata.st_size <= limit, "LOCAL_JSON")
    with path.open("rb") as source:
        data = source.read(metadata.st_size + 1)
    require(len(data) == metadata.st_size, "INPUT_CHANGED")
    if expected is not None:
        require(digest(expected) and hashlib.sha256(data).hexdigest() == expected, "DIGEST")
    return json.loads(data.decode("utf-8-sig"), object_pairs_hook=_object,
                      parse_constant=_reject_number, parse_float=float if measurements else _reject_number)


def verdict(code=None, **details):
    # This standalone tool cannot grant an inventory receipt, a PCB allowlist
    # entry, an image, a release or permission to move, even on consistent data.
    return dict(preflight="BLOCKED" if code else "CONSISTENT", reason=code,
                physicalConfirmed="NOT_RUN", business="NOT_RUN", longTerm="NOT_RUN",
                release="HOLD", **details)


def scope_template(environment, mode):
    flash, ram, wheels = BOARDS[environment]
    original = environment == YAHBOOM
    if mode == "scalar":
        wheels = 0
    pins = {f"m{i+1}": [None] * 4 for i in range(wheels)}
    if mode == "whole":
        pins.update({k: [None] * len(FOUR_WHEEL[k]) for k in ("servo", "imu", "lidar", "beep", "battery")})
    graph = None
    if mode != "local":
        graph = {"node": "/YB_Car_Node" if original else None, "domain": None,
                 "topics": [{"topic": "/" + name if name else None, "direction": direction,
                             "type": msg, "reliability": None, "durability": "VOLATILE"}
                            for name, (direction, msg) in (TOPICS.items() if mode == "whole"
                                                          else [("", ("pub", "std_msgs/msg/Float32"))])]}
    return {
        "schema": 1, "mode": mode, "custom": None, "frozenAtMs": None, "expiresAtMs": None,
        **blank(DIGESTS), "maxAgeMs": None, "maxIdleMs": None, "maxRecoveryMs": None,
        "queueLimit": None, "queueTimeoutMs": None,
        "transport": "none" if not graph else None, "graph": graph,
        "safety": blank(SAFETY) if wheels else None,
        "board": {
            "target": None, "pcbRevision": None, "chip": "esp32s3", "environment": environment,
            "profile": "yahboom-microros-robot" if original else "generic-s3",
            "module": "ESP32-S3-WROOM-1U-N4R2" if original else None,
            "flashMiB": flash, "psramMiB": ram,
            "psramBus": ("octal" if environment == REFERENCE else "quad") if ram else "none",
            "usbMode": None if original else ("native-cdc" if environment == REFERENCE else "serial-jtag"),
            "imu": "ICM42670P" if original or mode == "whole" else None, "wheels": wheels,
            "pins": {k: list(v) for k, v in FOUR_WHEEL.items()} if original else pins,
            "pcnt": [None] * wheels, "mcpwm": [None] * wheels,
            "ledc": [None] * (2 if mode == "whole" else 0),
            "lidarUart": 1 if original else None, "agentUart": None,
            "reserved": blank(("pins", "pcnt", "mcpwm", "ledc", "uart")),
        },
    }


def _claims(used, reserved, size):
    require(type(used) is list and type(reserved) is list and len(used) + len(reserved) <= size,
            "RESOURCE_LIMIT")
    claims = used + reserved
    require(all(uint(i, 0, size - 1) for i in claims) and len(set(claims)) == len(claims),
            "RESOURCE_CONFLICT")


def _target(scope):
    board, mode = scope["board"], scope["mode"]
    require(type(board) is dict and isinstance(board.get("environment"), str)
            and board["environment"] in BOARDS, "TARGET")
    env = board["environment"]
    require(mode in ("local", "scalar", "whole") and
            (mode == "local" or env == REFERENCE or (env == YAHBOOM and mode == "whole")), "PROFILE")
    template = scope_template(env, mode)["board"]
    fields(board, template)
    for key in ("chip", "profile", "flashMiB", "psramMiB", "psramBus", "imu"):
        require(type(board[key]) is type(template[key]) and board[key] == template[key], "BOARD")
    wheel_count = board["wheels"]
    require(uint(wheel_count) and (wheel_count == template["wheels"] or
            (mode == "local" and env != YAHBOOM and wheel_count == 2)), "WHEELS")
    if env == YAHBOOM:
        require(board["module"] == template["module"] and board["pins"] == FOUR_WHEEL
                and uint(board["lidarUart"], 1, 1), "YAHBOOM_REFERENCE")
    else:
        require(board["usbMode"] == template["usbMode"], "USB_MODE")
    return template


def check_board(scope, template):
    board, mode = scope["board"], scope["mode"]
    env, pins, wheel_count = board["environment"], board["pins"], board["wheels"]
    require(all(label(board[k]) for k in ("pcbRevision", "module", "target", "usbMode")), "IDENTITY")
    if env != YAHBOOM:
        require(not board["module"].upper().endswith("N4R2"), "MODULE")
        required = {k: v for k, v in template["pins"].items()
                    if not re.fullmatch("m[1-4]", k) or int(k[1]) <= wheel_count}
        if scope["transport"] == "serial":
            required["agent"] = [None, None]
        fields(pins, required)
        require(all(type(pins[k]) is list and len(pins[k]) == len(v) for k, v in required.items()), "PIN_MAP")
        require((board["lidarUart"] is not None) == (mode == "whole"), "LIDAR_UART")
    reserved = board["reserved"]
    fields(reserved, template["reserved"])
    assigned = [number for group in pins.values() for number in group]
    _claims(assigned, reserved["pins"], 49)
    # Conservative review subset. USB, flash and OPI lines are not robot IO.
    forbidden = {19, 20, *range(22, 33)}
    if env != YAHBOOM:
        forbidden.update((0, 3, 45, 46))
    if board["psramBus"] == "octal":
        forbidden.update(range(33, 38))
    require(not forbidden.intersection(assigned), "PROTECTED_PIN")
    for key, capacity in (("pcnt", 4), ("mcpwm", 6), ("ledc", 8)):
        _claims(board[key], reserved[key], capacity)
        require(len(board[key]) == (len(template[key]) if key == "ledc" else wheel_count), "RESOURCE_COUNT")
    serial = scope["transport"] == "serial"
    require((board["agentUart"] is not None) == serial and
            (not serial or env != YAHBOOM or board["agentUart"] == 2), "AGENT_UART")
    ports = [board[k] for k in ("lidarUart", "agentUart") if board[k] is not None]
    _claims(ports, reserved["uart"], 3)
    require(0 not in ports, "CONSOLE")
    require(not (serial and env == YAHBOOM and 0 in reserved["uart"]), "CONSOLE")


def check_graph_contract(scope):
    graph = scope["graph"]
    if scope["mode"] == "local":
        require(scope["transport"] == "none" and graph is None, "LOCAL_ROS")
        return
    fields(graph, ("node", "domain", "topics"))
    node = graph["node"]
    require(isinstance(node, str) and len(node) <= 63 and ROS_NAME.fullmatch(node)
            and uint(graph["domain"], 0, 101), "ROS_NODE")
    namespace, _, basename = node.rpartition("/")
    require(len(namespace) <= 31 and len(basename) <= 31, "ROS_NODE")
    scalar = scope["mode"] == "scalar"
    expected = {namespace + "/" + name: pair for name, pair in TOPICS.items()}
    topics = graph["topics"]
    require(type(topics) is list and len(topics) == (1 if scalar else len(expected)), "TOPIC_COUNT")
    for entry in topics:
        fields(entry, ("topic", "direction", "type", "reliability", "durability"))
        name = entry["topic"]
        require(isinstance(name, str) and len(name) <= 63 and ROS_NAME.fullmatch(name), "TOPIC")
        if scalar:
            require(name.rpartition("/")[0] == namespace and name not in expected and
                    name.rpartition("/")[2] not in ("tf", "tf_static", "odom", "rosout", "parameter_events"),
                    "SCALAR_TOPIC")
        pair = ("pub", "std_msgs/msg/Float32") if scalar else expected.pop(name, None)
        require(pair == (entry["direction"], entry["type"]), "MAPPING")
        require(entry["reliability"] in ("BEST_EFFORT", "RELIABLE")
                and entry["durability"] == "VOLATILE", "QOS")


def check_reference_scope(scope, now):
    fields(scope, scope_template(REFERENCE, "local"))
    require(uint(scope["schema"], 1, 1) and scope["mode"] in ("scalar", "whole", "local"), "SCHEMA")
    require(uint(scope["frozenAtMs"], 1) and uint(scope["expiresAtMs"], 1)
            and scope["frozenAtMs"] <= now < scope["expiresAtMs"], "STALE_SCOPE")
    require(scope["transport"] in (("none",) if scope["mode"] == "local" else ("udp", "serial")), "TRANSPORT")
    return _target(scope)


def check_graph_scope(scope, now):
    # A reference observation of factory firmware does not require a new image,
    # drive parameters, a wiring recipe or authority to operate any actuator.
    template = check_reference_scope(scope, now)
    check_graph_contract(scope)
    return template


def check_observed_board(scope, sha, record, now):
    check_board(scope, check_reference_scope(scope, now))
    fields(record, ("scopeSha256", "observedAtMs", "sourceSha256", "board"))
    require(record["scopeSha256"] == sha and digest(record["sourceSha256"])
            and uint(record["observedAtMs"], scope["frozenAtMs"], now), "BOARD_BINDING")
    # Python equality alone would treat True and 1 as equivalent GPIO numbers.
    require(json.dumps(scope["board"], sort_keys=True) == json.dumps(record["board"], sort_keys=True),
            "WRONG_BOARD")


def check_scope(scope, now):
    template = check_graph_scope(scope, now)
    require(scope["custom"] is True, "CUSTOM_ONLY")
    require(all(digest(scope[k]) for k in DIGESTS), "SCOPE_DIGEST")
    require(all(uint(scope[k], 1) for k in ("queueLimit", "queueTimeoutMs", "maxAgeMs", "maxRecoveryMs"))
            and uint(scope["maxIdleMs"], 1, 8 * 3600000), "LIMITS")
    check_board(scope, template)
    if scope["mode"] == "scalar":
        require(scope["safety"] is None, "SCALAR_MOTION")
    else:
        safety = scope["safety"]
        fields(safety, SAFETY)
        methods = ("optical", "tachometer", "motionCapture", "externalEncoder", "instrumentedBench")
        require(all(uint(safety[k], 1) for k in SAFETY[:4]) and safety["feedbackMethod"] in methods
                and digest(safety["isolationSha256"]) and digest(safety["driverTruthTableSha256"]), "SAFETY")


def check_snapshot(scope, sha, snapshot, now):
    fields(snapshot, ("scopeSha256", "observedAtMs", "node", "domain", "nodeCount", "endpoints",
                      "observerDistro", "observerRmw"))
    require(snapshot["observerDistro"] == ROS_DISTRO and snapshot["observerRmw"] == ROS_RMW,
            "GRAPH_OBSERVER_STACK")
    graph = scope["graph"]
    require(graph is not None and snapshot["scopeSha256"] == sha
            and uint(snapshot["observedAtMs"], scope["frozenAtMs"], min(now, scope["expiresAtMs"] - 1)),
            "GRAPH_BINDING")
    require(snapshot["node"] == graph["node"] and uint(snapshot["nodeCount"], 1, 1)
            and uint(snapshot["domain"]) and snapshot["domain"] == graph["domain"], "GRAPH_NODE")
    expected = {row["topic"]: row for row in graph["topics"]}
    endpoints = snapshot["endpoints"]
    require(type(endpoints) is list and len(endpoints) == len(expected), "GRAPH_SIZE")
    for row in endpoints:
        fields(row, ("topic", "direction", "type", "reliability", "durability", "publishers", "incompatiblePeers"))
        require(isinstance(row["topic"], str) and row["topic"] in expected, "GRAPH_TOPIC")
        rule = expected.pop(row["topic"])
        require(all(row[key] == value for key, value in rule.items()), "GRAPH_ENDPOINT")
        require(uint(row["publishers"], int(row["direction"] == "pub"), 1)
                and uint(row["incompatiblePeers"], 0, 0), "GRAPH_PEERS")
