"""Receive-only Jazzy observation port and deterministic FastBee-Robot replay.

There is no ROS publisher, graph join, TF authority, clock injection or command
path. Each port belongs to one source, robot, domain and continuous clock run.
"""
import argparse
import json
import math
import re

from robot_contract import (Blocked, ROS_DISTRO, ROS_RMW, TOPICS, fields, read_json,
                            require, uint, verdict)

NANO = 1_000_000_000
CHANNELS = ("imu", "scan", "odom_raw")


def number(value):
    require(type(value) in (int, float) and math.isfinite(value) and abs(value) <= 3.4028235e38,
            "INVALID_MEASUREMENT")
    return value


def vector(obj, rotation=False):
    keys = "xyzw" if rotation else "xyz"
    fields(obj, keys)
    values = [number(obj[k]) for k in keys]
    if rotation:
        require(abs(sum(x*x for x in values) - 1) < 1e-3, "QUATERNION")
    return values


def covariance(values, size):
    require(type(values) is list and len(values) == size*size, "COVARIANCE")
    result = [number(v) for v in values]
    require(all(x >= 0 for x in result[::size+1]), "COVARIANCE")
    return result


def inertial(msg):
    fields(msg, ("header", "orientation", "orientation_covariance", "angular_velocity",
                 "angular_velocity_covariance", "linear_acceleration", "linear_acceleration_covariance"))
    angles = msg["orientation_covariance"]
    require(type(angles) is list and len(angles) == 9, "COVARIANCE")
    result = dict(radPerSec=vector(msg["angular_velocity"]), mPerSec2=vector(msg["linear_acceleration"]),
                  angularCov=covariance(msg["angular_velocity_covariance"], 3),
                  accelerationCov=covariance(msg["linear_acceleration_covariance"], 3))
    if number(angles[0]) == -1:
        result.update(orientation=None, orientationCov=None)
    else:
        result.update(orientation=vector(msg["orientation"], True), orientationCov=covariance(angles, 3))
    return result


def odometry(msg, child):
    fields(msg, ("header", "child_frame_id", "pose", "twist"))
    require(msg["child_frame_id"] == child, "ODOM_CHILD")
    pose, twist = msg["pose"], msg["twist"]
    fields(pose, ("pose", "covariance"))
    fields(twist, ("twist", "covariance"))
    fields(pose["pose"], ("position", "orientation"))
    fields(twist["twist"], ("linear", "angular"))
    return dict(child=child, positionM=vector(pose["pose"]["position"]),
                orientation=vector(pose["pose"]["orientation"], True),
                mPerSec=vector(twist["twist"]["linear"]), radPerSec=vector(twist["twist"]["angular"]),
                poseCov=covariance(pose["covariance"], 6), twistCov=covariance(twist["covariance"], 6))


def laser(msg):
    fields(msg, ("header", "angle_min", "angle_max", "angle_increment", "time_increment",
                 "scan_time", "range_min", "range_max", "ranges", "intensities"))
    low, high = map(number, (msg["range_min"], msg["range_max"]))
    start, end, step = map(number, (msg["angle_min"], msg["angle_max"], msg["angle_increment"]))
    require(0 < low < high and abs(abs(step)*360 - math.tau) < 1e-4 and
            abs(end - (start + 359*step)) < 1e-4 and abs(start) <= math.tau, "SCAN_GEOMETRY")
    values, strengths = msg["ranges"], msg["intensities"]
    require(type(values) is list and len(values) == 360 and
            type(strengths) is list and len(strengths) in (0, 360), "SCAN_LENGTH")
    # Preserve acquisition order. Positive infinity (JSON null) is a missing
    # return, never zero metres or evidence of a clear path.
    ranges = [None if v is None or v == math.inf else number(v) for v in values]
    require(all(v is None or low <= v <= high for v in ranges), "SCAN_RANGE")
    interval, duration = number(msg["time_increment"]), number(msg["scan_time"])
    require(interval >= 0 and duration >= 0, "SCAN_TIME")
    return dict(startRad=start, stepRad=step, rangesM=ranges, intensities=[number(v) for v in strengths],
                rayIntervalSec=interval, durationSec=duration, minM=low, maxM=high)


def ns(value):
    return type(value) is int and 0 < value < 2**63


class ObservationPort:
    """An external, separately authorized observer supplies original ROS messages.

    Frames are source identities, never an implicit transform. The caller must
    discard a failed run rather than feeding a different clock into this port.
    """
    def __init__(self, source, robot, domain, distro, rmw, namespace, publishers):
        require(source in ("simulation", "hardware") and type(robot) is str and
                re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,23}", robot), "IDENTITY")
        require(distro == ROS_DISTRO and rmw == ROS_RMW and uint(domain, 0, 101), "ROS_STACK")
        self.sim = source == "simulation"
        prefix = "/" + robot
        require(namespace == prefix or (not self.sim and namespace == "/"), "NAMESPACE")
        self.robot, self.domain, self.source = robot, domain, source
        self.routes = {}
        for key in CHANNELS:
            suffix = "diff_drive_controller/odom" if self.sim and key == "odom_raw" else key
            self.routes[namespace.rstrip("/") + "/" + suffix] = key
        fields(publishers, CHANNELS)
        require(all(type(s) is str and re.fullmatch(r"[a-f0-9]{32}", s) and int(s, 16)
                    for s in publishers.values()), "SOURCE_ID")
        self.publishers = publishers.copy()
        self.frames = (dict(imu=robot+"/imu", scan=robot+"/laser", odom_raw=robot+"/odom") if self.sim
                       else dict(imu="imu_link", scan="laser", odom_raw="odom"))
        self.wall = self.clock = self.progress = 0
        self.stats = {}
        self.failed = False

    def receive(self, *, topic, typeName, gid, domain, clock, nowNs, monotonicNs, message):
        require(not self.failed, "RUN_INVALIDATED")
        self.failed = True
        require(uint(domain) and domain == self.domain and topic in self.routes, "OBSERVATION_ONLY")
        key = self.routes[topic]
        require(self.publishers[key] == gid and typeName == TOPICS[key][1], "ENDPOINT_CHANGED")
        require(clock == ("gazebo" if self.sim else "unix") and ns(nowNs) and ns(monotonicNs) and
                nowNs >= self.clock and monotonicNs >= self.wall, "CLOCK_RESET")
        if nowNs > self.clock:
            self.progress = monotonicNs
        require(monotonicNs - self.progress < NANO, "CLOCK_STALLED")
        require(type(message) is dict and "header" in message, "HEADER")
        header = message["header"]
        fields(header, ("stamp", "frame_id"))
        require(header["frame_id"] == self.frames[key], "FRAME")
        stamp = header["stamp"]
        fields(stamp, ("sec", "nanosec"))
        require(uint(stamp["sec"], 0, 2**31-1) and uint(stamp["nanosec"], 0, NANO-1), "STAMP")
        t = stamp["sec"] * NANO + stamp["nanosec"]
        age = nowNs - t
        require(t > 0 and (-50_000_000 if self.sim else 0) <= age <= 350_000_000, "STALE_SAMPLE")
        stat = self.stats.setdefault(key, dict(count=0, firstNs=t, lastNs=0, maxAgeNs=0, maxGapNs=0))
        require(t > stat["lastNs"], "REPLAY")
        if key == "imu":
            payload = inertial(message)
        elif key == "odom_raw":
            payload = odometry(message, self.robot + "/base_link" if self.sim else "base_link")
        else:
            payload = laser(message)
        if stat["count"]:
            stat["maxGapNs"] = max(stat["maxGapNs"], t-stat["lastNs"])
        stat.update(count=stat["count"]+1, lastNs=t, maxAgeNs=max(age, stat["maxAgeNs"]))
        self.clock, self.wall = nowNs, monotonicNs
        self.failed = False
        return dict(source=self.source, robot=self.robot, channel=key, frame=header["frame_id"],
                    stampNs=t, clock=clock, ageNs=age, payload=payload)

    def receive_ros(self, msg, **metadata):
        # Conversion only. No rclpy init, subscriptions or network effects.
        from rosidl_runtime_py.convert import message_to_ordereddict
        from rosidl_runtime_py.utilities import get_message
        key = self.routes.get(metadata.get("topic"))
        require(key and type(msg) is get_message(TOPICS[key][1]), "OBSERVATION_ONLY")
        raw = message_to_ordereddict(msg)
        def plain(obj):
            if isinstance(obj, dict):
                return {k: plain(v) for k, v in obj.items()}
            if isinstance(obj, (list, tuple)):
                return [plain(v) for v in obj]
            return obj
        return self.receive(message=plain(raw), typeName=TOPICS[key][1], **metadata)


def replay(recording, consume=None):
    fields(recording, ("scope", "samples"))
    scope, samples = recording["scope"], recording["samples"]
    fields(scope, ("source", "robot", "domain", "distro", "rmw", "namespace", "publishers"))
    require(type(samples) is list and 0 < len(samples) <= 8192, "REPLAY_SIZE")
    port = ObservationPort(**scope)
    for sample in samples:
        fields(sample, ("topic", "typeName", "gid", "domain", "clock", "nowNs", "monotonicNs", "message"))
        observation = port.receive(**sample)
        if consume:
            consume(observation)
    require(set(port.stats) == set(CHANNELS), "INCOMPLETE")
    for stats in port.stats.values():
        delta = stats["lastNs"] - stats["firstNs"]
        stats["hz"] = (stats["count"]-1)*NANO/delta if delta else None
    return verdict(source=port.source, robot=port.robot, channels=port.stats,
                   commandAuthorized=False, tfPublished=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("recording")
    parser.add_argument("--sha256", required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(replay(read_json(args.recording, args.sha256, measurements=True))))
        return 0
    except Blocked as exc:
        reason = str(exc)
    except (KeyError, TypeError, ValueError, OSError, OverflowError, RecursionError):
        reason = "RECORDING_INVALID"
    print(json.dumps(verdict(reason)))
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
