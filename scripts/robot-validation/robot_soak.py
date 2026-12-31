"""Robot-specific supplemental evidence. Does not issue L5 receipts."""

from pathlib import Path

from robot_contract import blank, digest, fields, label, read_json, require, uint

HOUR = 3600000
CLOCK = ("runId", "scopeSha256", "bootId", "cycle", "sampleMs", "sampleWallMs")
STACK = CLOCK + ("minimumBytes", "d6Flags", "complete")
SAMPLE = CLOCK + ("uptimeMs", "dram8Free", "dram8Largest", "psramFree", "latencyMs",
                  "queueIn", "queueOut", "queueDepth", "oldestQueuedAtMs", "faultInjected")
WEB = ("activeFree", "activeLargest", "menuLatencyMs", "menusComplete")
INCIDENTS = ("errors", "retries", "skipped", "resets", "watchdog", "oom", "leak", "noMemory",
             "webGuard503", "truncated", "queueDrops", "missingFeedback", "missedCycles",
             "staleCommands", "unexpectedMotion", "replayed", "invalidFrames")
REPORT = ("runId", "scopeSha256", "sourceSha256", "startedAtMs", "finishedAtMs", "durationMs",
          "intervalSeconds", "cycles", "exitCode", "resumeCount", "status", "finalReport")
MOTION = ("maxCommandAgeMs", "maxExecutionUs", "wakeP99Us")
RATE = ("minCount", "maxCount", "windows", "received", "maxSilenceMs", "maxLatencyMs")


def business(mode):
    names = ["driverUpdates", "rulesExecuted", "physicalFeedback"]
    if mode != "scalar":
        names.append("actuatorFeedback")
    if mode != "local":
        names.append("agentTx")
    if mode == "whole":
        names.append("agentRx")
    return names


def frequencies(mode):
    if mode == "whole":
        return {"imu": 20, "odom_raw": 20, "scan": 10}
    return {"scalar": 1} if mode == "scalar" else {}


def window_template(hours, mode):
    extra = ("cycleTimeoutMs", "snapshot") if hours == 8 else ("readOnly", "coverageComplete")
    sample = blank(SAMPLE + (WEB if hours == 8 else ()))
    return {
        "hours": hours, "mode": "normal", **blank(REPORT + extra),
        "incidents": blank(INCIDENTS), "motion": blank(MOTION) if mode != "scalar" else None,
        "rates": {key: blank(RATE) for key in frequencies(mode)},
        "samples": [dict(sample, counts=blank(business(mode)), observedAt=blank(business(mode)))],
        "stack": [blank(STACK)],
    }


def check_business(row, prev, scope, advanced):
    names = business(scope["mode"])
    counts, at = row["counts"], row["observedAt"]
    fields(counts, names)
    fields(at, names)
    wall = row["sampleWallMs"]
    for key in names:
        count, stamp = counts[key], at[key]
        require(uint(count) and (not prev or count >= prev["counts"][key]), "COUNTERS")
        if count:
            require(uint(stamp, scope["frozenAtMs"], wall) and wall - stamp <= scope["maxIdleMs"]
                    and (key != "driverUpdates" or wall - stamp < scope["maxAgeMs"]), "STALE")
        else:
            require(stamp is None, "FALSE_SUCCESS")
        if prev:
            changed = count > prev["counts"][key]
            require(stamp > prev["sampleWallMs"] if changed else stamp == prev["observedAt"][key],
                    "COUNTER_TIME")
            require(all(row[k] - advanced[key][k] <= scope["maxIdleMs"]
                        for k in ("sampleMs", "sampleWallMs")), "NO_BUSINESS")
            if changed:
                advanced[key] = row


def _clocks(rows, window, sha, boot, interval, min_gap, max_gap, scope, now):
    require(type(rows) is list and 2 <= len(rows) <= 25000, "SAMPLE_COUNT")
    prev = None
    for index, row in enumerate(rows, 1):
        require(type(row) is dict and row.get("scopeSha256") == sha and row.get("runId") == window["runId"]
                and row.get("bootId") == boot and uint(row.get("cycle"), index, index), "ROW_BINDING")
        require(uint(row.get("sampleMs")) and uint(row.get("sampleWallMs"), scope["frozenAtMs"], now), "TIME")
        if prev:
            for k in ("sampleMs", "sampleWallMs"):
                require(min_gap <= row[k] - prev[k] <= max_gap, "GAP")
        require(abs((row["sampleMs"] - rows[0]["sampleMs"]) -
                    (row["sampleWallMs"] - rows[0]["sampleWallMs"])) < interval, "CLOCK_SKEW")
        prev = row
    require(all(rows[-1][k] - rows[0][k] >= window["hours"] * HOUR
                for k in ("sampleMs", "sampleWallMs")), "SHORT_WINDOW")


def _percentile(values, percent):
    return sorted(values)[len(values) * percent // 100]


def _memory(rows, key, floor, drop, trend):
    values = [row[key] for row in rows]
    require(all(uint(value, floor) for value in values), "RESOURCE")
    size = max(1, len(values) // 5)
    require(values[0] - values[-1] <= drop and
            _percentile(values[:size], 50) - _percentile(values[-size:], 50) <= trend, "RESOURCE_DROP")


def _samples(rows, scope, interval, web):
    prev, first, last = None, rows[0], rows[-1]
    advanced = dict.fromkeys(business(scope["mode"]), first)
    for row in rows:
        fields(row, SAMPLE + ("counts", "observedAt") + (WEB if web else ()))
        require(row["faultInjected"] is False and uint(row["latencyMs"]), "NORMAL_LOAD")
        require(uint(row["uptimeMs"], 1) and (not prev or row["uptimeMs"] > prev["uptimeMs"])
                and abs(row["uptimeMs"] - first["uptimeMs"] - row["sampleMs"] + first["sampleMs"]) < interval,
                "RESTART")
        require(all(uint(row[k]) and (not prev or row[k] >= prev[k]) for k in ("queueIn", "queueOut"))
                and uint(row["queueDepth"], 0, scope["queueLimit"])
                and row["queueDepth"] == row["queueIn"] - row["queueOut"], "QUEUE")
        oldest = row["oldestQueuedAtMs"]
        if row["queueDepth"]:
            require(uint(oldest, scope["frozenAtMs"], row["sampleWallMs"])
                    and row["sampleWallMs"] - oldest < scope["queueTimeoutMs"], "QUEUE_TIME")
            if prev:
                if row["queueOut"] >= prev["queueIn"]:
                    require(oldest > prev["sampleWallMs"], "QUEUE_TIME")
                else:
                    require(prev["oldestQueuedAtMs"] <= oldest <= prev["sampleWallMs"] and
                            (row["queueOut"] > prev["queueOut"] or oldest == prev["oldestQueuedAtMs"]), "QUEUE_TIME")
        else:
            require(oldest is None, "QUEUE_TIME")
        if web:
            require(row["menusComplete"] is True and uint(row["menuLatencyMs"])
                    and uint(row["activeFree"], 20480) and uint(row["activeLargest"], 4096, row["activeFree"]), "WEB")
        check_business(row, prev, scope, advanced)
        prev = row
    require(last["queueDepth"] <= first["queueDepth"] and last["queueOut"] >= first["queueIn"], "QUEUE_GROWTH")
    require(all(last["counts"][k] > first["counts"][k] for k in advanced), "NO_BUSINESS")

    ram = scope["board"]["psramMiB"]
    release = read_json(Path(__file__).resolve().parents[1] / "device-stability-thresholds.json")["presets"]["release"]
    caps = release["psramThresholds" if ram else "thresholds"]
    _memory(rows, "dram8Free", caps["minHeapFreeBytes"], caps["maxHeapFreeDropBytes"],
            20000 if web else caps["maxHeapFreeDropBytes"])
    _memory(rows, "dram8Largest", caps["minHeapMaxAllocBytes"], caps["maxHeapMaxAllocDropBytes"],
            12000 if web else caps["maxHeapMaxAllocDropBytes"])
    require(all(row["dram8Largest"] <= row["dram8Free"] for row in rows), "RESOURCE")
    if ram:
        drop = caps["maxPsramFreeDropBytes"]
        _memory(rows, "psramFree", caps["minPsramFreeBytes"], drop, drop)
        require(all(row["psramFree"] <= ram * 1024 * 1024 for row in rows), "PSRAM")
    else:
        require(all(row["psramFree"] is None for row in rows), "PSRAM")
    p95 = _percentile([row["latencyMs"] for row in rows], 95)
    require(p95 <= caps["maxP95LatencyMs"] and (not web or
            (p95 <= 5000 and _percentile([row["menuLatencyMs"] for row in rows], 95) <= 7000)), "P95")


def _robot_metrics(window, scope):
    motion = window["motion"]
    if scope["mode"] != "scalar":
        fields(motion, MOTION)
        require(uint(motion["maxCommandAgeMs"], 0, scope["safety"]["TcmdMs"] - 1)
                and uint(motion["maxExecutionUs"], 1, 5000) and uint(motion["wakeP99Us"], 0, 1000), "REALTIME")
    else:
        require(motion is None, "SCALAR_MOTION")
    rates = frequencies(scope["mode"])
    fields(window["rates"], rates)
    first, last = window["samples"][0], window["samples"][-1]
    span = last["sampleMs"] - first["sampleMs"]
    windows = span // 1000 - 59
    minutes, tail = divmod(span, 60000)
    received = 0
    for name, hz in rates.items():
        row = window["rates"][name]
        fields(row, RATE)
        require(uint(row["windows"], windows, windows)
                and uint(row["minCount"], 57 * hz, 63 * hz) and uint(row["maxCount"], row["minCount"], 63 * hz)
                and uint(row["received"], minutes * row["minCount"], (minutes + int(bool(tail))) * row["maxCount"])
                and uint(row["maxLatencyMs"], 0, scope["maxAgeMs"] - 1)
                and uint(row["maxSilenceMs"], 1, scope["maxAgeMs"] - 1), "RATE")
        received += row["received"]
    if rates:
        require(last["counts"]["agentTx"] - first["counts"]["agentTx"] == received, "RATE_TOTAL")


def check_window(window, hours, scope, sha, now):
    fields(window, window_template(hours, scope["mode"]))
    web = hours == 8
    require(window["hours"] == hours and window["mode"] == "normal" and window["scopeSha256"] == sha
            and label(window["runId"]) and digest(window["sourceSha256"]), "WINDOW")
    require(uint(window["exitCode"], 0, 0) and uint(window["resumeCount"], 0, 0)
            and window["finalReport"] is True and window["status"] == ("PASS" if web else "completed"), "VERDICT")
    fields(window["incidents"], INCIDENTS)
    require(all(uint(n, 0, 0) for n in window["incidents"].values()), "INCIDENTS")
    require(uint(window["intervalSeconds"], 15 if web else 5, 855 if web else 600), "INTERVAL")
    interval = window["intervalSeconds"] * 1000
    gap = min(600000, max(90000, 3 * interval))
    if web:
        timeout = window["cycleTimeoutMs"]
        require(window["snapshot"] is False and uint(timeout, 30000), "WEB_VERDICT")
        gap = min(855000, max(interval, timeout + 15000) + timeout, max(90000, 3 * interval))
    else:
        require(window["coverageComplete"] is True and window["readOnly"] is True, "MONITOR")
    start, end, duration = window["startedAtMs"], window["finishedAtMs"], window["durationMs"]
    require(uint(start, scope["frozenAtMs"], now) and uint(end, start + hours * HOUR, now)
            and uint(duration, hours * HOUR) and abs(end - start - duration) < interval, "DURATION")
    rows, stack = window["samples"], window["stack"]
    require(type(rows) is list and uint(window["cycles"], 2, 25000) and len(rows) == window["cycles"]
            and len(rows) * interval * 10 >= max(end - start, duration) * 9, "COVERAGE")
    require(type(rows[0]) is dict and label(rows[0].get("bootId")), "BOOT")
    boot = rows[0]["bootId"]
    _clocks(rows, window, sha, boot, interval, 1, gap, scope, now)
    _clocks(stack, window, sha, boot, interval, 300000, 600000, scope, now)
    require(0 <= rows[0]["sampleWallMs"] - start <= gap and 0 <= end - rows[-1]["sampleWallMs"] <= gap
            and rows[-1]["sampleMs"] - rows[0]["sampleMs"] <= duration, "SPAN")
    require(all(abs(stack[i]["sampleWallMs"] - rows[i]["sampleWallMs"]) <= 600000 for i in (0, -1)), "D6_TIME")
    for row in stack:
        fields(row, STACK)
        require(row["complete"] is True and uint(row["minimumBytes"], 512) and uint(row["d6Flags"], 0, 0), "D6")
    _samples(rows, scope, interval, web)
    _robot_metrics(window, scope)
    return min(start, stack[0]["sampleWallMs"]), max(end, stack[-1]["sampleWallMs"])
