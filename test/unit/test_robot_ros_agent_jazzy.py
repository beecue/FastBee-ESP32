"""Host-only guards. Real Jazzy loopbacks are separate, explicitly invoked WSL jobs."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
AGENT = ROOT / "scripts/robot-ros/agent"


def load(name):
    spec = importlib.util.spec_from_file_location("robot_agent_" + name, AGENT / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


jazzy = load("jazzy")
isolated = load("isolated")


class AgentJazzyTests(unittest.TestCase):
    def test_jazzy_sources_match_firmware_client(self):
        sdk = json.loads((AGENT.parent / "jazzy.lock.json").read_text("utf-8"))
        lock = jazzy.read_lock()
        self.assertEqual(lock["ros"], sdk["component"]["distribution"])
        sources = {item["repository"]: item for item in lock["sources"]}
        self.assertEqual(sources["micro-ROS/micro-ROS-Agent"]["version"], "5.0.2")
        self.assertEqual(sources["eProsima/Micro-XRCE-DDS-Agent"]["version"], "2.4.3")
        for repo in ("eProsima/Micro-XRCE-DDS-Client", "eProsima/micro-CDR", "micro-ROS/micro_ros_msgs"):
            self.assertEqual(sources[repo]["commit"], sdk["sources"]["https://github.com/" + repo])
        cdr = sources["eProsima/micro-CDR"]
        self.assertEqual(jazzy.archive_root(cdr), "Micro-CDR-" + cdr["commit"])

    def test_archive_digest_and_member_boundaries(self):
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-agent-", dir=scratch) as tmp:
            with patch.object(jazzy, "SOURCES", Path(tmp)):
                item = dict(jazzy.read_lock()["sources"][0])
                item["sha256"] = hashlib.sha256(b"sample").hexdigest()
                path = jazzy.archive(item)
                path.write_bytes(b"sample")
                self.assertEqual(jazzy.verify(item), path)
                path.write_bytes(b"other")
                with self.assertRaises(ValueError):
                    jazzy.verify(item)
        self.assertTrue(jazzy.member_ok(tarfile.TarInfo("root/src/file.cpp"), "root"))
        for name in ("/root/file", "root/../file", "other/file", "root\\file"):
            self.assertFalse(jazzy.member_ok(tarfile.TarInfo(name), "root"))
        link = tarfile.TarInfo("root/link")
        for kind in (tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.CHRTYPE, tarfile.FIFOTYPE):
            link.type = kind
            self.assertFalse(jazzy.member_ok(link, "root"))

    def test_reject_shared_namespace_before_any_operation(self):
        with patch.object(isolated.subprocess, "run") as run, patch.object(isolated.os, "getpid") as pid:
            pid.return_value = 42
            with self.assertRaises(RuntimeError):
                isolated.isolate(["net", "ipc", "mnt"])
            pid.return_value = 1
            with patch.object(isolated.os, "readlink", return_value="host"):
                for namespace in range(3):
                    outer = ["other"] * 3
                    outer[namespace] = "host"
                    with self.assertRaises(RuntimeError):
                        isolated.isolate(outer)
                with patch.object(isolated.socket, "if_nameindex", return_value=[(1, "lo"), (2, "eth0")]):
                    with self.assertRaises(RuntimeError):
                        isolated.isolate(["other"] * 3)
            run.assert_not_called()

    def test_reject_changed_build_or_toolchain(self):
        inputs = {"scripts": "a", "tools": "b", "sources": "c"}
        build = dict(action="build", state="PASS", inputs=inputs, outputs={"agent": "a"})
        with patch.object(jazzy, "outputs", return_value=build["outputs"]) as outputs:
            jazzy.validate_build(build, inputs, None)
            for name in inputs:
                with self.assertRaises(ValueError):
                    jazzy.validate_build(build, {**inputs, name: "changed"}, None)
            with self.assertRaises(ValueError):
                jazzy.validate_build(dict(build, state="FAIL"), inputs, None)
            outputs.return_value = {"agent": "changed"}
            with self.assertRaises(ValueError):
                jazzy.validate_build(build, inputs, None)

    def test_require_independent_subscription_and_recovery(self):
        values = [-1001, -1002, -1003, 2001, 2002, 2003]
        for mode in ("udp", "serial"):
            data = dict(mode=mode, domain=20, topic=isolated.TOPIC, observed=values, acknowledged=values,
                        sessions=[1, 2], publishers=[0, 1, 0, 1, 0], agentExit=[-2, -2], clientExit=0,
                        lost=True, cleanup=True)
            jazzy.validate_observation(mode, data)
            for key, bad in (("mode", "external"), ("topic", "/other"), ("domain", 0), ("acknowledged", []),
                             ("observed", []), ("observed", values + values[:1]), ("observed", values[::-1]),
                             ("observed", values[:3] * 2), ("sessions", [1]), ("publishers", [0, 1, 1, 1, 0]),
                             ("lost", False), ("cleanup", False), ("agentExit", [-2, -9]), ("clientExit", 1)):
                with self.subTest(mode=mode, key=key, bad=bad), self.assertRaises(ValueError):
                    jazzy.validate_observation(mode, dict(data, **{key: bad}))


if __name__ == "__main__":
    unittest.main()
