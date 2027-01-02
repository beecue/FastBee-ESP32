"""Synthetic S7/S8 inputs only. No ROS install, network, hardware or real receipts."""

import hashlib
import io
import json
import os
import sys
import tempfile
import unittest
from copy import deepcopy
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(ROOT / "scripts" / "robot-validation"), *sys.path]):
    import robot_acceptance as gate
    import robot_contract as contract
    import robot_soak as soak
    import ros_graph

START = 1800000000000
NOW = START + 120 * soak.HOUR
STEP = 600000


def sha(value):
    return hashlib.sha256(str(value).encode()).hexdigest()


SCOPE = sha("test-only")


def make_scope(env=contract.YAHBOOM, mode="whole"):
    scope = contract.scope_template(env, mode)
    scope.update(custom=True, frozenAtMs=START, expiresAtMs=NOW + 1, maxIdleMs=STEP + 1,
                 maxAgeMs=2500, maxRecoveryMs=1000, queueLimit=8, queueTimeoutMs=1000)
    scope.update({k: sha(k) for k in contract.DIGESTS})
    board = scope["board"]
    board.update(target="fake-target", pcbRevision="fixture", pcnt=list(range(board["wheels"])),
                 mcpwm=list(range(board["wheels"])), ledc=list(range(len(board["ledc"]))),
                 reserved={key: [] for key in board["reserved"]})
    if env == contract.YAHBOOM:
        board["usbMode"] = "fixture"
    else:
        board["module"] = "test-module"
        pins = iter([*range(4, 19), 21, *range(38, 45), 47, 48, 1, 2])
        board["pins"] = {key: [next(pins) for _ in group] for key, group in board["pins"].items()}
        if mode == "whole":
            board["lidarUart"] = 1
    if scope["safety"] is not None:
        scope["safety"].update(TcmdMs=100, ToutMs=20, TstopMs=200, DstopMm=35,
                               feedbackMethod="optical", isolationSha256=sha("isolation"),
                               driverTruthTableSha256=sha("table"))
    if scope["graph"]:
        scope["transport"] = "udp"
        graph = scope["graph"]
        graph.update(node="/test/board", domain=20)
        for row in graph["topics"]:
            row.update(topic="/test" + (row["topic"] or "/temperature"), reliability="RELIABLE")
    return scope


def make_snapshot(scope):
    graph = scope["graph"]
    return dict(scopeSha256=SCOPE, observedAtMs=START + 100, node=graph["node"], nodeCount=1,
                observerDistro="jazzy", observerRmw="rmw_fastrtps_cpp",
                domain=graph["domain"], endpoints=[dict(topic, publishers=int(topic["direction"] == "pub"),
                                                        incompatiblePeers=0) for topic in graph["topics"]])


def make_window(scope, window, start):
    hours = window["hours"]
    run = "run" + str(hours)
    count = hours * soak.HOUR // STEP + 1
    window.update(runId=run, scopeSha256=SCOPE, sourceSha256=sha(run), startedAtMs=start,
                  finishedAtMs=start + hours * soak.HOUR, intervalSeconds=STEP // 1000,
                  durationMs=hours * soak.HOUR, cycles=count, exitCode=0, resumeCount=0,
                  status="PASS" if hours == 8 else "completed", finalReport=True,
                  incidents=dict.fromkeys(soak.INCIDENTS, 0))
    if hours == 8:
        window.update(cycleTimeoutMs=420000, snapshot=False)
    else:
        window.update(readOnly=True, coverageComplete=True)
    if window["motion"] is not None:
        window["motion"].update(maxCommandAgeMs=99, maxExecutionUs=5000, wakeP99Us=1000)
    for key, hz in soak.frequencies(scope["mode"]).items():
        window["rates"][key].update(windows=hours * 3600 - 59, minCount=hz * 57, maxCount=hz * 63,
                                    maxSilenceMs=1000, received=hours * 3600 * hz, maxLatencyMs=25)
    window.update(samples=[], stack=[])
    names = soak.business(scope["mode"])
    for index in range(count):
        wall = start + index * STEP
        row = dict(runId=run, scopeSha256=SCOPE, bootId="boot", cycle=index + 1,
                   sampleMs=index * STEP, sampleWallMs=wall)
        window["stack"].append(dict(row, minimumBytes=1024, d6Flags=0, complete=True))
        item = dict(row, uptimeMs=index * STEP + 42, dram8Free=56000, dram8Largest=22000,
                    psramFree=500000 if scope["board"]["psramMiB"] else None,
                    latencyMs=100, queueIn=index, queueOut=index, queueDepth=0, oldestQueuedAtMs=None,
                    faultInjected=False, counts=dict.fromkeys(names, 1 + index),
                    observedAt=dict.fromkeys(names, wall - 1))
        if "agentTx" in names:
            item["counts"]["agentTx"] = 1 + index * STEP // 1000 * sum(soak.frequencies(scope["mode"]).values())
        if hours == 8:
            item.update(menusComplete=True, activeFree=20480, activeLargest=4096, menuLatencyMs=7000)
        window["samples"].append(item)
    return window["finishedAtMs"] + STEP


def make_evidence(scope):
    data = gate.evidence_template(scope, SCOPE)
    data["observedBoard"].update(board=deepcopy(scope["board"]), sourceSha256=sha("readback"), observedAtMs=START)
    data.update(observedInputs={k: scope[k] for k in contract.DIGESTS},
                appBytes=3000000, filesystemBytes=600000, minOwnerCycles=100,
                baselineP95Ms=[180, 200, 210], candidateP95Ms=[210, 220, 200])
    if scope["graph"]:
        data.update(graph=make_snapshot(scope), agentRestarts=100)
    for index, (key, receipt) in enumerate(data["checks"].items()):
        receipt.update(runId=key, scopeSha256=SCOPE, sourceSha256=sha(key), finishedAtMs=START + index,
                       status="PASS", observations=1, failures=0)
    when = START + soak.HOUR
    for window in data["windows"]:
        when = make_window(scope, window, when)
    for key, event in data["faults"].items():
        mono = 2000
        event.update(runId=key, scopeSha256=SCOPE, sourceSha256=sha(key),
                     clearedWallMs=when + 500, clearedMs=mono + 500, replayed=False)
        if event["stop"] is not None:
            event["stop"].update(lastCommandMs=mono - 100, safeOutputMs=mono + 20, stoppedMs=mono + 200,
                                 distanceMm=35, feedbackMethod="optical", independentStop=True,
                                 outputSafe=True, physicallyStopped=True)
        for stage, offset in (("before", -50), ("fault", 0), ("after", 1500)):
            names = soak.business(scope["mode"])
            event[stage].update(sourceSha256=sha(key + stage), sampleWallMs=when + offset, sampleMs=mono + offset,
                                valueValid=stage != "fault", counts=dict.fromkeys(names, 2 if stage == "after" else 1),
                                observedAt=None if stage == "fault" else dict.fromkeys(names, when + offset - 1))
        when += 10000
    return data


class RobotAcceptanceTests(unittest.TestCase):
    def test_offline_never_approves_a_board_motion_or_long_term(self):
        for env, mode in [(contract.YAHBOOM, "whole"), (contract.REFERENCE, "scalar"),
                          ("esp32s3-F8R0", "local"), (contract.REFERENCE, "whole")]:
            with self.subTest(env=env, mode=mode):
                scope = make_scope(env, mode)
                result = gate.review(scope, SCOPE, make_evidence(scope), NOW)
                self.assertEqual(result["preflight"], "CONSISTENT")
                self.assertEqual(result["release"], "HOLD")
                for k in ("business", "longTerm", "physicalConfirmed"):
                    self.assertEqual(result[k], "NOT_RUN")
                if env == contract.YAHBOOM:
                    self.assertIn("PCB_REVISION_UNVERIFIED", result["blockers"])

    def test_templates_require_actual_observations_and_frozen_limits(self):
        scope = make_scope()
        data = gate.evidence_template(scope, SCOPE)
        self.assertEqual(len(gate.REGULAR), 10)
        self.assertEqual(len(gate.EXCLUDED), 6)
        self.assertTrue(all(row["status"] == "NOT_RUN" for row in data["checks"].values()))
        with self.assertRaises(contract.Blocked):
            gate.review(scope, SCOPE, data, NOW)
        for key in contract.SAFETY:
            with self.subTest(key=key), self.assertRaises(contract.Blocked):
                contract.check_scope(dict(scope, safety=dict(scope["safety"], **{key: None})), NOW)
        for change in ({"expiresAtMs": NOW}, {"frozenAtMs": NOW + 1}, {"custom": 1},
                       {"loadSha256": "0" * 64}, {"release": "PASS"}, {"maxIdleMs": 0}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                contract.check_scope(dict(scope, **change), NOW)

    def test_same_module_other_revision_bus_or_pins_do_not_match(self):
        scope = make_scope()
        for change in ({"imu": "QMI8658B"}, {"wheels": 2}, {"profile": "MicroROS-V2"},
                       {"chip": "esp32c6"}, {"environment": "esp32p4-F16R32"}, {"psramBus": "octal"},
                       {"pins": dict(contract.FOUR_WHEEL, m1=[5, 4, 6, 7])}, {"module": "N16R8"},
                       {"pcbRevision": "unknown"}, {"flashMiB": 16}, {"psramMiB": 8}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                contract.check_scope(dict(scope, board=dict(scope["board"], **change)), NOW)
        self.assertEqual(contract.FOUR_WHEEL["m1"], [4, 5, 6, 7])
        data = make_evidence(scope)
        data["observedBoard"]["board"]["pcbRevision"] = "fixture2"
        with self.assertRaisesRegex(contract.Blocked, "WRONG_BOARD"):
            gate.review(scope, SCOPE, data, NOW)

    def test_generic_capacity_and_disabled_families(self):
        for target in gate.EXCLUDED + ("esp32p4-F32R32", "esp32s3-F4R0", "esp32s3-F16R8-other"):
            scope = make_scope(contract.REFERENCE, "local")
            scope["board"]["environment"] = target
            with self.subTest(target=target), self.assertRaises(contract.Blocked):
                contract.check_scope(scope, NOW)
        for env in ("esp32s3-F8R0", "esp32s3-F8R8", "esp32s3-F16R0"):
            contract.check_scope(make_scope(env, "local"), NOW)
            with self.assertRaisesRegex(contract.Blocked, "PROFILE"):
                contract.check_scope(make_scope(env, "scalar"), NOW)
        scope = make_scope(contract.REFERENCE, "local")
        scope["board"]["psramBus"] = "quad"
        with self.assertRaises(contract.Blocked):
            contract.check_scope(scope, NOW)

    def test_resource_claims_are_exclusive(self):
        for kind, taken in (("pins", 8), ("pcnt", 0), ("mcpwm", 3), ("ledc", 1), ("uart", 1)):
            scope = make_scope()
            scope["board"]["reserved"][kind] = [taken]
            with self.subTest(kind=kind), self.assertRaises(contract.Blocked):
                contract.check_scope(scope, NOW)
        scope = make_scope()
        scope["transport"] = "serial"
        scope["board"]["agentUart"] = 2
        contract.check_scope(scope, NOW)
        scope["board"]["reserved"]["uart"] = [0]
        with self.assertRaisesRegex(contract.Blocked, "CONSOLE"):
            contract.check_scope(scope, NOW)
        for pin in (19, 28, 35, 46, True, 4):
            scope = make_scope(contract.REFERENCE, "local")
            scope["board"]["pins"]["m2"][0] = pin
            with self.subTest(pin=pin), self.assertRaises(contract.Blocked):
                contract.check_scope(scope, NOW)

    def test_graph_contract_and_snapshot_do_not_merge_aliases_or_duplicate_nodes(self):
        scope = make_scope()
        for change in ({"topic": "/test/odom"}, {"topic": "/test/tf"}, {"topic": "/imu"},
                       {"direction": "sub"}, {"type": "nav_msgs/msg/Odometry"},
                       {"durability": "TRANSIENT_LOCAL"}, {"reliability": "UNKNOWN"}):
            bad = deepcopy(scope)
            bad["graph"]["topics"][0].update(change)
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                contract.check_graph_scope(bad, NOW)
        for change in ({"observerDistro": "humble"}, {"observerRmw": "rmw_cyclonedds_cpp"},
                       {"nodeCount": 2}, {"observedAtMs": START - 1}, {"observedAtMs": NOW + 1},
                       {"domain": 21}, {"scopeSha256": sha("other")}, {"endpoints": []}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                contract.check_snapshot(scope, SCOPE, dict(make_snapshot(scope), **change), NOW)
        for change in ({"publishers": 2}, {"publishers": 0}, {"type": "bad"},
                       {"incompatiblePeers": 1}, {"reliability": "BEST_EFFORT"}):
            bad = make_snapshot(scope)
            bad["endpoints"][0].update(change)
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                contract.check_snapshot(scope, SCOPE, bad, NOW)

    def test_observer_rejects_wrong_ros_or_rmw_before_joining_any_domain(self):
        scope = make_scope(contract.REFERENCE, "scalar")
        env = {"ROS_VERSION": "2", "ROS_DISTRO": "jazzy"}
        calls = []
        client = SimpleNamespace(init=lambda **kw: calls.append(kw),
                                 get_rmw_implementation_identifier=lambda: "rmw_cyclonedds_cpp")
        for settings, reason in (
            ({}, "ROS_JAZZY_REQUIRED"),
            (dict(env, ROS_DISTRO="humble"), "ROS_JAZZY_REQUIRED"),
            (dict(env, ROS_VERSION="1"), "ROS_JAZZY_REQUIRED"),
            (dict(env, RMW_IMPLEMENTATION="rmw_cyclonedds_cpp"), "ROS_FAST_DDS_REQUIRED"),
            (env, "ROS_FAST_DDS_REQUIRED"),
        ):
            with self.subTest(settings=settings), patch.dict(os.environ, settings, clear=True), \
                    patch.dict(sys.modules, {"rclpy": client}), self.assertRaisesRegex(contract.Blocked, reason):
                ros_graph.observe(scope, SCOPE, 1)
        self.assertEqual(calls, [])

    def test_read_only_observer_uses_graph_methods_and_checks_qos(self):
        scope = make_scope(contract.REFERENCE, "scalar")
        topic = scope["graph"]["topics"][0]
        qos = SimpleNamespace(reliability=SimpleNamespace(name="RELIABLE"), durability=SimpleNamespace(name="VOLATILE"))
        endpoint = SimpleNamespace(node_name="board", node_namespace="/test", topic_type=topic["type"], qos_profile=qos)
        node = SimpleNamespace(
            context=SimpleNamespace(get_domain_id=lambda: 20),
            get_node_names_and_namespaces=lambda: [("board", "/test")],
            get_publisher_names_and_types_by_node=lambda *_: [(topic["topic"], [topic["type"]])],
            get_subscriber_names_and_types_by_node=lambda *_: [],
            get_publishers_info_by_topic=lambda _: [endpoint],
            get_subscriptions_info_by_topic=lambda _: [SimpleNamespace(topic_type=topic["type"], qos_profile=qos)],
        )
        with patch.object(ros_graph, "now_ms", return_value=NOW):
            snap = ros_graph.snapshot(node, scope["graph"], SCOPE, lambda *_: True, "jazzy", "rmw_fastrtps_cpp")
            contract.check_snapshot(scope, SCOPE, snap, NOW)
            bad = ros_graph.snapshot(node, scope["graph"], SCOPE, lambda *_: False, "jazzy", "rmw_fastrtps_cpp")
            with self.assertRaisesRegex(contract.Blocked, "GRAPH_PEERS"):
                contract.check_snapshot(scope, SCOPE, bad, NOW)
            node.get_subscriber_names_and_types_by_node = lambda *_: [("/cmd_vel", ["geometry_msgs/msg/Twist"])]
            with self.assertRaisesRegex(contract.Blocked, "GRAPH_TOPIC"):
                ros_graph.snapshot(node, scope["graph"], SCOPE, lambda *_: True, "jazzy", "rmw_fastrtps_cpp")

    def test_partition_rounding_uses_single_slot(self):
        scope = make_scope()
        limit = (0x340000 * 97995 + 99999) // 100000
        self.assertEqual(gate.partition_usage(scope, dict(appBytes=limit - 1, filesystemBytes=1)), 9799)
        for app, fs in ((limit, 100), (3000000, 0xB0001), (0, 100), (True, 1)):
            with self.assertRaises(contract.Blocked):
                gate.partition_usage(scope, dict(appBytes=app, filesystemBytes=fs))

    def test_no_pass_by_status_or_shared_record(self):
        scope = make_scope()
        data = make_evidence(scope)
        for change in ({"status": "NOT_RUN"}, {"observations": 0}, {"failures": False},
                       {"sourceSha256": sha("identity")}, {"scopeSha256": sha("other")}, {"finishedAtMs": NOW + 1}):
            name = "physicalBusiness"
            checks = dict(data["checks"], **{name: dict(data["checks"][name], **change)})
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                gate.review(scope, SCOPE, dict(data, checks=checks), NOW)
        for change in ({"windows": []}, {"physicalConfirmed": True}, {"candidateP95Ms": [221] * 3},
                       {"minOwnerCycles": 99}, {"agentRestarts": 99}, {"scopeSha256": "wrong"}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                gate.review(scope, SCOPE, dict(data, **change), NOW)

    def test_normal_windows_cannot_be_resumed_short_or_patched(self):
        scope = make_scope()
        data = make_evidence(scope)
        for change in ({"exitCode": 1}, {"durationMs": soak.HOUR * 8 - 1}, {"cycles": 1},
                       {"finalReport": False}, {"snapshot": True}, {"resumeCount": 1}, {"mode": "fault"}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                soak.check_window(dict(data["windows"][0], **change), 8, scope, SCOPE, NOW)
        for kind, change in (("stack", {"minimumBytes": 511}), ("stack", {"complete": False}),
                             ("stack", {"sampleMs": 599999}), ("samples", {"sampleMs": 855001}),
                             ("samples", {"bootId": "different"}), ("samples", {"cycle": 3}),
                             ("samples", {"dram8Largest": 11999}), ("samples", {"activeFree": 20479}),
                             ("samples", {"psramFree": None}), ("samples", {"queueDepth": 1}),
                             ("samples", {"faultInjected": True})):
            window = deepcopy(data["windows"][0])
            window[kind][1].update(change)
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                soak.check_window(window, 8, scope, SCOPE, NOW)
        data["windows"][1]["runId"] = data["windows"][0]["runId"]
        with self.assertRaisesRegex(contract.Blocked, "RUN_BINDING"):
            gate.review(scope, SCOPE, data, NOW)

    def test_stale_business_incidents_realtime_and_rates(self):
        scope = make_scope()
        original = make_evidence(scope)["windows"][0]
        for path, key, value in ((("incidents",), "webGuard503", 1), (("incidents",), "missedCycles", 1),
                                 (("motion",), "maxCommandAgeMs", 100), (("motion",), "wakeP99Us", 1001),
                                 (("motion",), "maxExecutionUs", 5001), (("rates", "imu"), "minCount", 1139),
                                 (("rates", "imu"), "received", 8 * 3600 * 20 - 1),
                                 (("rates", "scan"), "maxSilenceMs", 2500),
                                 (("samples", 1, "counts"), "physicalFeedback", 1),
                                 (("samples", 1, "observedAt"), "driverUpdates",
                                  original["samples"][1]["sampleWallMs"] - scope["maxAgeMs"])):
            window = deepcopy(original)
            obj = window
            for k in path:
                obj = obj[k]
            obj[key] = value
            with self.subTest(key=key), self.assertRaises(contract.Blocked):
                soak.check_window(window, 8, scope, SCOPE, NOW)

    def test_distinct_sources_do_not_allow_overlapping_windows(self):
        scope = make_scope()
        data = make_evidence(scope)
        fault = data["faults"]["estop"]
        anchor = data["windows"][1]["startedAtMs"] + STEP
        delta = anchor - fault["fault"]["sampleWallMs"]
        fault["clearedWallMs"] += delta
        for stage in ("before", "fault", "after"):
            row = fault[stage]
            row["sampleWallMs"] += delta
            if row["observedAt"]:
                row["observedAt"] = {k: t + delta for k, t in row["observedAt"].items()}
        with self.assertRaisesRegex(contract.Blocked, "OVERLAP"):
            gate.review(scope, SCOPE, data, NOW)
        data["windows"].reverse()
        with self.assertRaises(contract.Blocked):
            gate.review(scope, SCOPE, data, NOW)

    def test_cli_rejects_wrong_digest_or_unmeasured_board_without_ros(self):
        tmp = ROOT / "tmp"
        tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp) as directory:
            scope = make_scope()
            path = Path(directory, "scope.json")
            path.write_bytes(json.dumps(scope).encode())
            pinned = hashlib.sha256(path.read_bytes()).hexdigest()
            readback = Path(directory, "board.json")
            record = dict(scopeSha256=pinned, observedAtMs=START, sourceSha256=sha("bench"), board=scope["board"])
            for expected, digest, revision in ((0, pinned, "fixture"), (1, sha("wrong"), "fixture"),
                                                (1, pinned, "other"), (1, pinned, None)):
                record["board"]["pcbRevision"] = revision
                readback.write_bytes(json.dumps(record).encode())
                argv = ["robot_acceptance.py", "board", str(path), str(readback), "--sha256", digest,
                        "--evidence-sha256", hashlib.sha256(readback.read_bytes()).hexdigest()]
                with self.subTest(revision=revision), patch.object(sys, "argv", argv), patch.object(
                        gate, "now_ms", return_value=NOW), patch.object(sys, "stdout", new_callable=io.StringIO) as output:
                    self.assertEqual(gate.main(), expected)
                    result = json.loads(output.getvalue())
                    self.assertEqual(result["release"], "HOLD")
                    self.assertEqual(result["physicalConfirmed"], "NOT_RUN")
                    self.assertNotIn("fake-target", output.getvalue())

    def test_fault_requires_independent_stop_and_strictly_new_feedback(self):
        scope = make_scope()
        event = make_evidence(scope)["faults"]["commandExpiry"]
        when = event["fault"]["sampleMs"]
        for change in ({"distanceMm": 36}, {"stoppedMs": when + 201}, {"safeOutputMs": when + 21},
                       {"lastCommandMs": when - 99}, {"lastCommandMs": when + 1},
                       {"feedbackMethod": "ack"}, {"physicallyStopped": 1}, {"independentStop": False}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                gate.check_fault("commandExpiry", dict(event, stop=dict(event["stop"], **change)), scope, NOW, sha)
        wall = event["fault"]["sampleWallMs"]
        for change in ({"clearedWallMs": wall + 499}, {"clearedMs": when + 499}, {"replayed": True},
                       {"fault": dict(event["fault"], valueValid=True)},
                       {"after": dict(event["after"], observedAt=dict(event["after"]["observedAt"],
                                                                     physicalFeedback=wall + 500))}):
            with self.subTest(change=change), self.assertRaises(contract.Blocked):
                gate.check_fault("commandExpiry", dict(event, **change), scope, NOW, sha)

    def test_bounded_json_rejects_duplicate_escaped_keys_and_changed_input(self):
        tmp = ROOT / "tmp"
        tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp) as directory:
            source = Path(directory, "report.json")
            for content in (b'{"a":1,"\\u0061":0}', b'{"age":NaN}', b'{"x":1e300}'):
                source.write_bytes(content)
                with self.assertRaises(contract.Blocked):
                    contract.read_json(source)
            source.write_text(json.dumps({"ok": True}), encoding="utf-8")
            with self.assertRaisesRegex(contract.Blocked, "DIGEST"):
                contract.read_json(source, sha("mismatch"))
            with self.assertRaisesRegex(contract.Blocked, "LOCAL_JSON"):
                contract.read_json(source, limit=1)


if __name__ == "__main__":
    unittest.main()
