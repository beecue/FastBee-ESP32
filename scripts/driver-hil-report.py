"""Validate a bounded, sanitized stream of existing HIL observations. No device I/O."""
import json
import math
from pathlib import Path
import re
import sys

IDENTITY = ("target", "chip", "firmwareSha256", "webSha256", "revision", "driver", "instance", "channel")
STATE = ("compiled", "enabled", "present", "initialized")
MEMORY = ("heapFree", "largestBlock")
MAX_RECORDS = 4096
ROOT = Path(__file__).resolve().parents[1]
FIELDS = ("count", "minIntervalMs", "maxGapMs", "minHeap", "minBlock", "maxAgeMs")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def number(value):
    return type(value) in (float, int) and math.isfinite(value)


def field_profile(plan):
    """Only an application with the matching chip and driver may supply a field trace."""
    ledger = json.loads((ROOT / "docs/driver-reliability/inventory-evidence.json").read_text(encoding="utf-8"))
    matches = [r["target"] for r in ledger if r["stage"] == "compiled" and r["exitCode"] == 0
               and r["appSha256"] == plan["firmwareSha256"] and plan["driver"] in r["drivers"]]
    require(len(matches) == 1 and matches[0].split("-")[0] == plan["chip"].replace("-", "").lower(), "APPLICATION")
    presets = json.loads((ROOT / "scripts/device-stability-thresholds.json").read_text(encoding="utf-8"))
    profile = "thresholds" if matches[0].endswith("R0") else "psramThresholds"
    limits = presets["presets"]["release"][profile]
    require(plan["minHeap"] >= limits["minHeapFreeBytes"] and
            plan["minBlock"] >= limits["minHeapMaxAllocBytes"], "RESOURCE_LIMIT")


def evaluate(plan, records):
    require(isinstance(plan, dict) and isinstance(records, list), "SCHEMA")
    require(plan.get("mode") in ("A", "B", "E"), "MODE")
    field = plan["mode"] != "A"
    fault = plan["mode"] == "E"
    if not field and "maxAgeMs" not in plan and records and isinstance(records[0], dict):
        # Earlier offline fixtures only carried the fixed age limit on each sample.
        plan = dict(plan, maxAgeMs=records[0].get("maxAgeMs"))
    keys = IDENTITY + (("scopeSha256", "bootId") if field else ())
    limits = FIELDS + (("maxRecoveryMs", "recoverySamples") if fault else ())
    require(set(plan) == set((*keys, *limits, "mode", "min", "max", "minChange")), "PLAN_FIELDS")
    require(all(isinstance(plan.get(k), str) and re.fullmatch(r"[A-Za-z0-9_.-]{1,96}", plan[k])
                for k in keys), "IDENTITY")
    for key in keys:
        if key.endswith("Sha256"):
            require(re.fullmatch(r"[0-9a-f]{64}", plan[key]) and plan[key] != "0"*64, "HASH")
    for key in limits:
        require(type(plan.get(key)) is int and plan[key] > 0, "LIMIT")
    require(2 <= plan["count"] <= MAX_RECORDS and len(records) == plan["count"], "COUNT")
    require(plan["minIntervalMs"] <= plan["maxGapMs"], "GAP")
    if field:
        field_profile(plan)
    require(all(number(plan.get(k)) for k in ("min", "max", "minChange"))
            and plan["min"] < plan["max"] and 0 <= plan["minChange"] <= plan["max"] - plan["min"], "RANGE")
    previous = last_sample = None
    values = []
    outages = recovered = remaining = worst_recovery = 0
    last_fault = None
    heap = block = None
    fields = set((*keys, *STATE, *MEMORY, "uptimeMs", "value", "valueValid", "sampledAtMs", "maxAgeMs"))
    for row in records:
        require(isinstance(row, dict) and all(row.get(k) == plan[k] for k in keys), "TARGET_CHANGED")
        require(fields <= row.keys() <= fields | {"expectedFault", "clearedAtMs"}, "ROW_FIELDS")
        require(type(row["maxAgeMs"]) is int and row["maxAgeMs"] == plan["maxAgeMs"], "AGE_LIMIT")
        require(row["compiled"] is True and row["enabled"] is True and
                type(row["present"]) is bool and type(row["initialized"]) is bool, "NOT_READY")
        require(all(type(row.get(k)) is int and row[k] >= 0 for k in (*MEMORY, "uptimeMs")), "METRICS")
        require(row["heapFree"] >= plan["minHeap"] and plan["minBlock"] <= row["largestBlock"] <= row["heapFree"],
                "RESOURCE")
        heap = min(heap, row["heapFree"]) if heap is not None else row["heapFree"]
        block = min(block, row["largestBlock"]) if block is not None else row["largestBlock"]
        now = row["uptimeMs"]
        if previous is not None:
            require(plan["minIntervalMs"] <= now - previous <= plan["maxGapMs"], "RESTART_OR_GAP")
        previous = now
        if row.get("valueValid") is False:
            require(fault and values and row["value"] is None and row.get("expectedFault") is True
                    and "clearedAtMs" not in row, "INVALID_SAMPLE")
            require(row["sampledAtMs"] is None or
                    (type(row["sampledAtMs"]) is int and 0 <= row["sampledAtMs"] <= now), "STALE")
            require(not remaining, "RECOVERY_UNSTABLE")
            if last_fault is None:
                outages += 1
            last_fault = now
            continue
        require(row.get("expectedFault", False) is False and row["present"] and row["initialized"], "NOT_READY")
        require(row.get("valueValid") is True and number(row.get("value"))
                and plan["min"] <= row["value"] <= plan["max"], "VALUE")
        stamp = row.get("sampledAtMs")
        require(type(stamp) is int and type(row.get("maxAgeMs")) is int
                and 0 <= stamp <= now and now - stamp < row["maxAgeMs"]
                and (last_sample is None or stamp > last_sample), "STALE")
        if last_fault is not None:
            cleared = row.get("clearedAtMs")
            require(type(cleared) is int and last_fault < cleared < stamp, "STALE_RECOVERY")
            require(now - cleared <= plan["maxRecoveryMs"], "RECOVERY_TIMEOUT")
            worst_recovery = max(worst_recovery, now - cleared)
            last_fault = None
            remaining = plan["recoverySamples"]
        else:
            require("clearedAtMs" not in row, "UNEXPECTED_RECOVERY")
        if remaining:
            remaining -= 1
            if not remaining:
                recovered += 1
        last_sample = stamp
        values.append(row["value"])
    require(last_fault is None and not remaining and (not fault or recovered == outages > 0), "RECOVERY_MISSING")
    require(len(values) >= 2 and max(values) - min(values) >= plan["minChange"], "CHANGE_MISSING")
    return {"mode": plan["mode"], "trace": "PASS", "validSamples": len(values), "outages": outages,
            "recoveries": recovered, "worstRecoveryMs": worst_recovery,
            "minHeap": heap, "minBlock": block, "physicalConfirmed": "NOT_RUN",
            "longTerm": "NOT_RUN"}


def unique(pairs):
    obj = {}
    for key, value in pairs:
        require(key not in obj, "DUPLICATE_FIELD")
        obj[key] = value
    return obj


def main():
    try:
        require(len(sys.argv) == 2, "USAGE")
        file = Path(sys.argv[1])
        require(not re.match(r"^[\\/]{2}", sys.argv[1]) and not file.is_symlink() and file.is_file(), "LOCAL_FILE")
        with file.open("rb") as stream:
            data = stream.read(4 * 1024 * 1024 + 1)
        require(len(data) <= 4 * 1024 * 1024, "LIMIT")
        report = json.loads(data, object_pairs_hook=unique)
        require(isinstance(report, dict) and set(report) == {"plan", "records"}, "SCHEMA")
        print(json.dumps(evaluate(report["plan"], report["records"])))
    except (ValueError, TypeError, KeyError, OSError, OverflowError, RecursionError) as exc:
        reason = str(exc) if type(exc) is ValueError and str(exc).replace("_", "").isalpha() and str(exc).isupper() else "INVALID_INPUT"
        print(json.dumps({"trace": "FAILED", "reason": reason}))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
