"""Observation replay and ROS 2 adapter, strictly without a ROS graph."""
from copy import deepcopy
import hashlib
import json
import math
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(ROOT / "scripts/robot-validation"), *sys.path]):
    import robot_observations as obs


def recording(sim=True):
    source = "simulation" if sim else "hardware"
    names = ("imu", "laser", "odom") if sim else ("imu_link", "laser", "odom")
    frames = ["rb1/" + name if sim else name for name in names]
    scope = dict(source=source, robot="rb1", domain=20, rmw=obs.ROS_RMW, distro="jazzy",
                 namespace="/rb1" if sim else "/",
                 publishers={key: f"{i:032x}" for i, key in enumerate(obs.CHANNELS, 1)})
    zero = dict(x=0., y=0., z=0.)
    rotation = dict(**zero, w=1.)
    step = math.pi / 180 * (1 if sim else -1)
    start = -math.pi if sim else 0.
    data = [
        dict(orientation=rotation, orientation_covariance=[-1.] + [0.]*8, angular_velocity=zero,
             angular_velocity_covariance=[0.]*9, linear_acceleration=dict(x=0., y=0., z=9.81),
             linear_acceleration_covariance=[0.]*9),
        dict(angle_min=start, angle_increment=step, angle_max=start + 359*step, time_increment=0.,
             scan_time=0.1, range_min=0.03, range_max=12., ranges=[None] + [2.]*359, intensities=[]),
        dict(child_frame_id="rb1/base_link" if sim else "base_link",
             pose=dict(pose=dict(position=zero, orientation=rotation), covariance=[0.]*36),
             twist=dict(twist=dict(linear=zero, angular=zero), covariance=[0.]*36))]
    rows = []
    for i, key in enumerate(obs.CHANNELS):
        topic = "/" + key
        if sim:
            topic = "/rb1" + ("/diff_drive_controller/odom" if key == "odom_raw" else topic)
        msg = data[i]
        msg["header"] = dict(stamp=dict(sec=10, nanosec=0), frame_id=frames[i])
        rows.append(dict(topic=topic, typeName=obs.TOPICS[key][1], gid=scope["publishers"][key], domain=20,
                         clock="gazebo" if sim else "unix", nowNs=10*obs.NANO, monotonicNs=100+i, message=msg))
    return dict(scope=scope, samples=rows)


class Observations(unittest.TestCase):
    def test_separate_clocks_frames_and_units(self):
        for sim in (True, False):
            data = recording(sim)
            more = deepcopy(data["samples"])
            for msg in more:
                msg["nowNs"] += obs.NANO // 10
                msg["monotonicNs"] += obs.NANO // 10
                msg["message"]["header"]["stamp"]["nanosec"] += obs.NANO // 10
            data["samples"].extend(more)
            out = []
            verdict = obs.replay(data, out.append)
            self.assertEqual(verdict["channels"]["imu"]["hz"], 10)
            self.assertEqual(verdict["physicalConfirmed"], "NOT_RUN")
            self.assertFalse(verdict["commandAuthorized"] or verdict["tfPublished"])
            self.assertIsNone(out[0]["payload"]["orientation"])
            self.assertEqual(out[0]["payload"]["mPerSec2"][2], 9.81)
            self.assertIsNone(out[1]["payload"]["rangesM"][0])
            self.assertEqual(out[1]["payload"]["stepRad"] > 0, sim)
            self.assertEqual(out[2]["channel"], "odom_raw")

    def test_no_forwarding_or_source_switch(self):
        for key, bad in (("topic", "/rb1/permit"), ("topic", "/rb1/nav_cmd_vel"), ("topic", "/cmd_vel"),
                         ("topic", "/tf"), ("topic", "/rb1/odometry/filtered"), ("topic", "/rb2/scan"),
                         ("domain", 0), ("clock", "unix"), ("gid", "f"*32), ("nowNs", 11*obs.NANO),
                         ("typeName", "geometry_msgs/msg/TwistStamped")):
            data = recording()
            data["samples"][0][key] = bad
            with self.subTest(key=key, bad=bad), self.assertRaises(obs.Blocked):
                obs.replay(data)
        for key, value in (("namespace", "/"), ("rmw", "other"), ("distro", "humble")):
            data = recording()
            data["scope"][key] = value
            with self.assertRaises(obs.Blocked):
                obs.replay(data)

    def test_clock_and_source_fail_closed(self):
        for key, value in (("nowNs", 10*obs.NANO-1), ("monotonicNs", 100+obs.NANO),
                           ("monotonicNs", 99)):
            data = recording()
            port = obs.ObservationPort(**data["scope"])
            port.receive(**data["samples"][0])
            with self.assertRaises(obs.Blocked):
                port.receive(**{**data["samples"][1], key: value})
            with self.assertRaisesRegex(obs.Blocked, "INVALIDATED"):
                port.receive(**data["samples"][1])
        data = recording(False)
        duplicate = deepcopy(data["samples"][0])
        duplicate["monotonicNs"] += 10
        data["samples"].append(duplicate)
        with self.assertRaisesRegex(obs.Blocked, "REPLAY"):
            obs.replay(data)

    def test_invalid_samples(self):
        for pos, key, bad in ((1, "ranges", [1.]*359), (1, "ranges", [0.]*360), (1, "angle_increment", 0),
                              (0, "angular_velocity", dict(x=math.nan, y=0, z=0)),
                              (0, "angular_velocity_covariance", [-1]*9), (2, "child_frame_id", "base_link")):
            data = recording()
            data["samples"][pos]["message"][key] = bad
            with self.assertRaises(obs.Blocked):
                obs.replay(data)
        data = recording()
        data["samples"][1]["message"]["header"]["frame_id"] = "laser"
        with self.assertRaisesRegex(obs.Blocked, "FRAME"):
            obs.replay(data)

    def test_recording_file_digest_keeps_strict_integer_default(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-observe-") as folder:
            path = Path(folder) / "samples.json"
            path.write_text(json.dumps(recording()), encoding="utf8")
            pin = hashlib.sha256(path.read_bytes()).hexdigest()
            with self.assertRaisesRegex(obs.Blocked, "INTEGER_REQUIRED"):
                obs.read_json(path, pin)
            with self.assertRaisesRegex(obs.Blocked, "DIGEST"):
                obs.read_json(path, "a"*64, measurements=True)
            self.assertEqual(obs.replay(obs.read_json(path, pin, measurements=True))["release"], "HOLD")
