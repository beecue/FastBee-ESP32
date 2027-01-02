"""Explicit ROS 2 Jazzy integration test. No middleware initialization or DDS traffic."""
import os
from pathlib import Path
import sys
import unittest

from rclpy.serialization import deserialize_message, serialize_message
from rosidl_runtime_py.set_message import set_message_fields
from rosidl_runtime_py.utilities import get_message

sys.path.insert(0, str(Path(__file__).resolve().parent / "unit"))
from test_robot_observations import obs, recording


class JazzyObservations(unittest.TestCase):
    def test_jazzy_cdr_roundtrip(self):
        self.assertEqual(os.environ["ROS_DISTRO"], "jazzy")
        for simulated in (True, False):
            data = recording(simulated)
            port = obs.ObservationPort(**data["scope"])
            for sample in data["samples"]:
                fields = sample.pop("message")
                if "ranges" in fields:
                    fields["ranges"][0] = float("inf")
                    if not simulated:
                        fields["intensities"] = [0.0] * 360
                msg = get_message(sample.pop("typeName"))()
                set_message_fields(msg, fields)
                wire = serialize_message(msg)
                decoded = deserialize_message(wire, type(msg))
                result = port.receive_ros(decoded, **sample)
                key = result["channel"]
                self.assertEqual(result["stampNs"], 10 * obs.NANO)
                self.assertEqual(result["source"], data["scope"]["source"])
                self.assertLessEqual(len(wire), {"scan": 3072, "imu": 352, "odom_raw": 800}[key])
                print(result["source"], key, len(wire), "CDR bytes")
                if key == "scan":
                    self.assertIsNone(result["payload"]["rangesM"][0])
            self.assertEqual(set(port.stats), set(obs.CHANNELS))


if __name__ == "__main__":
    unittest.main()
