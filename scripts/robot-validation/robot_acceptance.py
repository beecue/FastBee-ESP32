"""Offline S7/S8 preflight. Print JSON only, never write an image or contact a device."""

import argparse
from copy import deepcopy
import csv
import json
from pathlib import Path

from robot_contract import (BOARDS, DIGESTS, REFERENCE, YAHBOOM, Blocked, blank, check_graph_scope, check_observed_board,
                            check_scope, check_snapshot, digest, fields, label, now_ms,
                            read_json, require, scope_template, uint, verdict)
from robot_soak import business, check_business, check_window, window_template

HOURS = (8, 24, 72)
EXCLUDED = ("esp32-F4R0", "esp32-F8R0", "esp32-F8R8", "esp32c3-F4R0", "esp32c6-F4R0", "esp32c6-F8R0")
REGULAR = EXCLUDED + tuple(env for env in BOARDS if env != YAHBOOM)
RECEIPT = ("runId", "scopeSha256", "sourceSha256", "finishedAtMs", "status", "observations", "failures")
STOP = ("lastCommandMs", "safeOutputMs", "stoppedMs", "distanceMm", "feedbackMethod",
        "independentStop", "outputSafe", "physicallyStopped")
OBSERVATION = ("sampleMs", "sampleWallMs", "sourceSha256", "valueValid", "counts", "observedAt")
FAULT = ("runId", "scopeSha256", "sourceSha256", "clearedMs", "clearedWallMs", "replayed")


def cases(mode):
    names = [group + "-" + env for group in ("A", "D") for env in REGULAR]
    names += ["B-" + env for env in ("esp32-F8R0", "esp32s3-F8R8", REFERENCE)]
    names += ["C-" + env for env in EXCLUDED]
    names += ["interactionG", "peakH", "rollbackI", "identity", "protection",
              "peripheralFeedback", "physicalBusiness"]
    if mode != "scalar":
        names += ["independentE", "unpowered", "singleWheel", "wheelGroup", "loadedStop"]
    if mode != "local":
        names += ["rosF", "agentRecovery", "transportIsolation"]
    if mode == "whole":
        names += ["gimbal", "imu", "odometry", "fullScan", "tfFusion", "videoNavigationPeak"]
    return names


def faults(mode):
    names = ["allocation", "queueFull", "sensorLoss", "reconfigure"]
    if mode != "scalar":
        names += ["estop", "commandExpiry", "feedbackLoss", "brownout", "webLoss", "contention"]
    if mode != "local":
        names += ["transportLoss", "agentRestart", "latePacket"]
    return names


def evidence_template(scope, sha):
    mode = scope["mode"]
    fault = {**blank(FAULT), "stop": blank(STOP) if mode != "scalar" else None}
    for key in ("before", "fault", "after"):
        fault[key] = {**blank(OBSERVATION), "counts": blank(business(mode)),
                      "observedAt": None if key == "fault" else blank(business(mode))}
    return {
        "scopeSha256": sha,
        "observedBoard": dict(scopeSha256=sha, sourceSha256=None, observedAtMs=None, board=blank(scope["board"])),
        "observedInputs": blank(DIGESTS), "appBytes": None, "filesystemBytes": None,
        "graph": None, "minOwnerCycles": None, "agentRestarts": None,
        "baselineP95Ms": [], "candidateP95Ms": [],
        "checks": {name: {**blank(RECEIPT), "status": "NOT_RUN"} for name in cases(mode)},
        "windows": [window_template(hours, mode) for hours in HOURS],
        "faults": {name: deepcopy(fault) for name in faults(mode)},
    }


def partition_usage(scope, data):
    flash = scope["board"]["flashMiB"]
    path = Path(__file__).resolve().parents[2] / "partitions" / f"{flash}MB.csv"
    with path.open(encoding="utf-8-sig") as source:
        rows = csv.reader(line for line in source if line.strip() and not line.lstrip().startswith("#"))
        sizes = {row[0].strip(): int(row[4].strip(), 0) for row in rows}
    slot = sizes["app0"]
    require(uint(data["appBytes"], 1, slot) and uint(data["filesystemBytes"], 1, sizes["spiffs"]), "CAPACITY")
    # Rounded hundredths of one percent of the application slot, not merged BIN.
    used = (data["appBytes"] * 10000 + slot // 2) // slot
    require(used < 9800, "APP_98_PERCENT")
    return used


def _stop(case, row, scope):
    stop, limits = row["stop"], scope["safety"]
    if limits is None:
        require(stop is None, "SCALAR_MOTION")
        return
    fields(stop, STOP)
    # Motion deadlines use the independent instrument's monotonic timebase.
    fault, clear = row["fault"]["sampleMs"], row["clearedMs"]
    require(all(stop[key] is True for key in ("independentStop", "outputSafe", "physicallyStopped"))
            and stop["feedbackMethod"] == limits["feedbackMethod"], "PHYSICAL_STOP")
    require(uint(stop["lastCommandMs"], 0, fault)
            and fault - stop["lastCommandMs"] <= limits["TcmdMs"], "COMMAND_AGE")
    if case == "commandExpiry":
        require(fault - stop["lastCommandMs"] == limits["TcmdMs"], "EXPIRY")
    require(uint(stop["safeOutputMs"], fault, clear - 1) and stop["safeOutputMs"] - fault <= limits["ToutMs"],
            "OUTPUT_TIMEOUT")
    require(uint(stop["stoppedMs"], fault, clear - 1) and stop["stoppedMs"] - fault <= limits["TstopMs"]
            and uint(stop["distanceMm"], 0, limits["DstopMm"]), "STOP_BOUND")


def check_fault(case, row, scope, now, register_source):
    fields(row, FAULT + ("before", "fault", "after", "stop"))
    before, fault, after = row["before"], row["fault"], row["after"]
    for item in (before, fault, after):
        fields(item, OBSERVATION)
        register_source(item["sourceSha256"])
        require(uint(item["sampleWallMs"], scope["frozenAtMs"], now) and uint(item["sampleMs"]), "FAULT_TIME")
        require(item["valueValid"] is (item is not fault), "FAULT_VALIDITY")
        if item is not fault:
            check_business(item, None, scope, None)
            require(all(item["counts"].values()), "FAULT_BASELINE")
    start, lost = before["sampleWallMs"], fault["sampleWallMs"]
    clear, end = row["clearedWallMs"], after["sampleWallMs"]
    require(start < lost and uint(clear, lost + 1, end - 1) and end - clear <= scope["maxRecoveryMs"],
            "RECOVERY_TIME")
    require(before["sampleMs"] < fault["sampleMs"]
            and uint(row["clearedMs"], fault["sampleMs"] + 1, after["sampleMs"] - 1)
            and after["sampleMs"] - row["clearedMs"] <= scope["maxRecoveryMs"], "RECOVERY_CLOCK")
    require(lost - before["observedAt"]["driverUpdates"] < scope["maxAgeMs"]
            and all(lost - t <= scope["maxIdleMs"] for t in before["observedAt"].values()), "STALE_BASELINE")
    fields(fault["counts"], business(scope["mode"]))
    require(fault["observedAt"] is None and row["replayed"] is False and
            all(uint(n, 1) and n == before["counts"][key] < after["counts"][key]
                and after["observedAt"][key] > clear for key, n in fault["counts"].items()), "FALSE_RECOVERY")
    _stop(case, row, scope)
    return start, end


def review(scope, sha, data, now):
    check_scope(scope, now)
    fields(data, evidence_template(scope, sha))
    mode = scope["mode"]
    require(data["scopeSha256"] == sha, "SCOPE_MISMATCH")
    check_observed_board(scope, sha, data["observedBoard"], now)
    require(data["observedInputs"] == {k: scope[k] for k in DIGESTS}, "INPUT_DRIFT")
    used = partition_usage(scope, data)
    if mode != "local":
        check_snapshot(scope, sha, data["graph"], now)
        require(uint(data["agentRestarts"], 100), "RECONNECTS")
    else:
        require(data["graph"] is None and data["agentRestarts"] is None, "LOCAL_ROS")
    require(uint(data["minOwnerCycles"], 100), "LIFECYCLE")
    for key in ("baselineP95Ms", "candidateP95Ms"):
        values = data[key]
        require(type(values) is list and 3 <= len(values) <= 100 and all(uint(v, 1, 7000) for v in values), "P95")
    base = sorted(data["baselineP95Ms"])
    middle = len(base) // 2
    twice_median = base[middle] + base[(len(base) - 1) // 2]
    peak = max(data["candidateP95Ms"])
    require(peak * 20 <= twice_median * 11 or peak * 2 <= twice_median + 40, "P95_REGRESSION")

    runs, sources = set(), {data["observedBoard"]["sourceSha256"]}

    def register_source(source):
        require(digest(source) and source not in sources, "SOURCE")
        sources.add(source)

    def register_run(entry):
        require(type(entry) is dict and entry.get("scopeSha256") == sha and label(entry.get("runId"))
                and entry["runId"] not in runs, "RUN_BINDING")
        runs.add(entry["runId"])
        register_source(entry.get("sourceSha256"))

    fields(data["checks"], cases(mode))
    for receipt in data["checks"].values():
        fields(receipt, RECEIPT)
        require(receipt["status"] == "PASS" and uint(receipt["observations"], 1)
                and uint(receipt["failures"], 0, 0)
                and uint(receipt["finishedAtMs"], scope["frozenAtMs"], now), "MISSING_CHECK")
        register_run(receipt)
    if mode != "scalar":
        steps = ("identity", "protection", "unpowered", "singleWheel", "wheelGroup", "loadedStop")
        times = [data["checks"][name]["finishedAtMs"] for name in steps]
        require(all(a < b for a, b in zip(times, times[1:])), "BENCH_ORDER")
    windows = data["windows"]
    require(type(windows) is list and len(windows) == len(HOURS), "WINDOWS")
    spans = []
    for hours, window in zip(HOURS, windows):
        register_run(window)
        start, end = check_window(window, hours, scope, sha, now)
        require(not spans or start > spans[-1][1], "WINDOW_ORDER")
        spans.append((start, end))
    fields(data["faults"], faults(mode))
    for case, row in data["faults"].items():
        register_run(row)
        start, end = check_fault(case, row, scope, now, register_source)
        require(all(end < a or start > b for a, b in spans), "OVERLAP")
        spans.append((start, end))
    return verdict(slotBasisPoints=used, capacityWarning=used >= 9000, blockers=blockers(scope))


def blockers(scope):
    reasons = ["INDEPENDENT_REVIEW_REQUIRED", "ROBOT_L5_NOT_REGISTERED"]
    if scope["board"]["environment"] == YAHBOOM:
        reasons.append("PCB_REVISION_UNVERIFIED")
    if scope["mode"] == "whole":
        reasons.append("FULL_GRAPH_REFERENCE_ONLY")
    return reasons


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    actions = parser.add_subparsers(dest="action", required=True)
    template = actions.add_parser("template")
    template.add_argument("--environment", choices=BOARDS, default=REFERENCE)
    template.add_argument("--mode", choices=("local", "scalar", "whole"), default="local")
    for name in ("scope", "evidence-template", "board", "graph", "review"):
        command = actions.add_parser(name, allow_abbrev=False)
        command.add_argument("scope")
        command.add_argument("--sha256", required=True, help="independently frozen scope file SHA-256")
        if name in ("board", "graph", "review"):
            command.add_argument("evidence")
            command.add_argument("--evidence-sha256", required=True)
    args = parser.parse_args()
    try:
        if args.action == "template":
            result = scope_template(args.environment, args.mode)
        else:
            scope = read_json(args.scope, args.sha256, 65536)
            if args.action in ("scope", "evidence-template"):
                check_scope(scope, now_ms())
                result = (verdict(blockers=blockers(scope)) if args.action == "scope"
                          else evidence_template(scope, args.sha256))
            else:
                data = read_json(args.evidence, args.evidence_sha256)
                now = now_ms()
                if args.action == "board":
                    check_observed_board(scope, args.sha256, data, now)
                    result = verdict(boardOnly=True, blockers=blockers(scope))
                elif args.action == "graph":
                    check_graph_scope(scope, now)
                    check_snapshot(scope, args.sha256, data, now)
                    result = verdict(graphOnly=True)
                else:
                    result = review(scope, args.sha256, data, now)
        print(json.dumps(result, indent=2))
        return 0
    except Blocked as exc:
        reason = str(exc)
    except (OSError, ValueError, RecursionError, KeyError, TypeError, IndexError, OverflowError):
        reason = "INVALID_INPUT"
    print(json.dumps(verdict(reason)))
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
