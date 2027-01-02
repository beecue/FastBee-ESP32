"""Offline review of one diagnostic capture. Never follow paths embedded in evidence.

Usage: python -B scripts/review-d6-window.py DIRECTORY [--result-sha256 HEX]
Writes one redacted JSON object to stdout. Exit 0 requires a complete, healthy
diagnostic window with an independent result digest. This tool cannot certify
a field identity or release run.
"""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import re
import stat
import sys

FILES = ("inputs.json", "pre.json", "serial.jsonl", "beats.jsonl", "http.jsonl",
         "serial-load.json", "pre-http.jsonl", "serial-inputs.json", "window.json", "result.json")
OWNERS = ("idle-core0", "idle-core1", "ipc-core0", "ipc-core1", "timer-daemon")
SUMMARIES = ("d6Low", "d6OK")
EVENTS = ("network", "sta", "boot", "badFrame", "d6Skip", "d6Task", "offline", "fatal", "memory", *SUMMARIES)
DAY = 86400
MAX_FILE = 32 * 1024 * 1024
MAX_ROWS = 50000
ROW_FIELDS = {
    "serial.jsonl": "at monotonic frame event task owner priority state hwm count lowCount us matched "
                    "d6Kind hasPrefix hasEnd d6Markers",
    "beats.jsonl": "at monotonic slot usb sta d6",
    "http.jsonl": "at monotonic slot usb ok request complete http length bytes ms failure match gzip exact",
    "pre-http.jsonl": "complete http match exact bytes length ms",
}


def number(value):
    return type(value) in (int, float) and 0 <= value <= 10**12 and math.isfinite(value)


def uint(value, ceiling=0xffffffff):
    return type(value) is int and 0 <= value <= ceiling


def sha(value):
    return isinstance(value, str) and re.fullmatch("[a-f0-9]{64}", value) is not None


def unique(pairs):
    doc = dict(pairs)
    if len(doc) != len(pairs):
        raise ValueError
    return doc


def decode(raw):
    doc = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique)
    if not isinstance(doc, dict):
        raise ValueError
    return doc


def read_files(folder, issues, hashes_only=False):
    """Only fixed basenames, only regular files. Never open anything from result.files."""
    hashes, docs = {}, {}
    for name in FILES:
        path = folder / name
        try:
            attrs = path.lstat()
        except FileNotFoundError:
            continue
        if (not stat.S_ISREG(attrs.st_mode) or getattr(attrs, "st_file_attributes", 0) & 0x400
                or attrs.st_size > MAX_FILE):
            issues.add("unsafeOrOversizeFile")
            continue
        with path.open("rb") as stream:
            raw = stream.read(MAX_FILE + 1)
        if len(raw) != attrs.st_size:
            issues.add("fileChanged")
            continue
        hashes[name] = hashlib.sha256(raw).hexdigest()
        if hashes_only or name == "serial-inputs.json":
            continue  # Hash only. These receipts may reference private paths.
        if name.endswith(".jsonl"):
            rows = docs[name] = []
            fields = ROW_FIELDS[name].split()
            if raw and not raw.endswith(b"\n"):
                issues.add("unterminatedRecord")
                raw = raw[:raw.rfind(b"\n") + 1]
            for line in raw.split(b"\n", MAX_ROWS + 1)[:-1]:
                if len(rows) == MAX_ROWS:
                    issues.add("tooManyRows")
                    break
                try:
                    if len(line) > 16384:
                        raise ValueError
                    event = decode(line)
                    rows.append({k: event[k] for k in fields if k in event})
                except (ValueError, RecursionError):
                    issues.add("malformedRecord")
                    rows.append({})  # Explicit grouping barrier, never an inferred sample.
        else:
            try:
                docs[name] = decode(raw)
            except (ValueError, RecursionError):
                issues.add("malformedReceipt")
    return hashes, docs


def clock(row):
    value, mono = row.get("at"), row.get("monotonic")
    if isinstance(value, str) and number(mono):
        try:
            wall = datetime.fromisoformat(value.replace("Z", "+00:00"))
            if wall.tzinfo is not None:
                return wall.astimezone(timezone.utc).timestamp(), mono
        except (ValueError, OverflowError, OSError):
            pass
    return None


def timing(times, lower, upper):
    result = {"count": len(times)}
    for index, label in enumerate(("wall", "monotonic")):
        points = [stamp[index] for stamp in times]
        gaps = [b - a for a, b in zip(points, points[1:])]
        result[label] = dict(span=points[-1] - points[0] if gaps else None,
                             minGap=min(gaps, default=None), maxGap=max(gaps, default=None),
                             shortGaps=sum(g < lower for g in gaps), longGaps=sum(g > upper for g in gaps))
    return result


def enough(stats, required_count):
    return stats["count"] >= required_count and all(
        stats[k]["span"] >= DAY and not stats[k]["shortGaps"] and not stats[k]["longGaps"]
        and stats[k]["minGap"] > 0 for k in ("wall", "monotonic"))


def near(left, right, limit):
    return all(abs(a - b) <= limit for a, b in zip(left, right))


def epoch(rows):
    pending, valid, owners = [], [], {}
    invalid = skips = unknown = absent = orphan = low_rows = 0
    frames, observed, confirmed = [], [], []
    for row in rows:
        kind, stamp, hwm = row.get("event"), clock(row), row.get("hwm")
        if kind in ("d6Task", *SUMMARIES) and uint(hwm):
            observed.append(hwm)
        if kind == "d6Task":
            owner = row.get("owner", "unknown")
            absent += int("owner" not in row)
            unknown += int(owner not in OWNERS)
            low_rows += int(uint(hwm, 511))
            if len(pending) < 49:
                pending.append(row)
            else:
                orphan += 1
            continue
        if kind in SUMMARIES:
            count, low = row.get("count"), row.get("lowCount", 0)
            details = [r.get("hwm") for r in pending]
            known = [r["owner"] for r in pending if r.get("owner") in OWNERS]
            ok = (stamp and uint(count, 48) and count and uint(low, count) and uint(hwm)
                  and uint(row.get("us")) and low == len(pending) and len(set(known)) == len(known)
                  and all(uint(r.get("task")) and uint(r.get("priority")) and uint(r.get("state"))
                          and uint(r.get("hwm"), 1023) and r.get("owner", "unknown") in (*OWNERS, "unknown")
                          and clock(r) and all(0 <= b - a <= 5 for a, b in zip(clock(r), stamp))
                          for r in pending)
                  and len({r["task"] for r in pending}) == low
                  and ((kind == "d6Low" and low and hwm == min(details))
                       or (kind == "d6OK" and not low and hwm >= 1024)))
            if ok:
                valid.append(stamp)
                frames.append(row["frame"])
                confirmed.append(hwm)
                for task in pending:
                    owner = task.get("owner", "unknown")
                    point = owners.setdefault(owner, {"rows": 0, "minimum": task["hwm"]})
                    point["rows"] += 1
                    point["minimum"] = min(task["hwm"], point["minimum"])
            else:
                invalid += 1
                orphan += len(pending)
            pending.clear()
        elif kind not in ("network", "sta"):
            skips += int(kind == "d6Skip")
            invalid += int(bool(pending))
            orphan += len(pending)
            pending.clear()
    gaps = []
    for index, (a, b) in enumerate(zip(valid, valid[1:])):
        wall, mono = b[0] - a[0], b[1] - a[1]
        if not (300 <= wall <= 600 and 300 <= mono <= 600):
            gaps.append(dict(startFrame=frames[index], endFrame=frames[index + 1],
                             wallSeconds=wall, monotonicSeconds=mono))
    return dict(incompleteGroups=invalid + int(bool(pending)), unmatchedTaskRows=orphan + len(pending),
                skipped=skips, unknownOwnerRows=unknown, missingOwnerRows=absent,
                validGroups=len(valid), validMinimum=min(confirmed, default=None),
                observedMinimum=min(observed, default=None), lowGroups=sum(h < 512 for h in confirmed),
                lowTaskRows=low_rows, invalidIntervals=gaps[:100], intervalsOmitted=max(0, len(gaps) - 100),
                ownersInValidGroups=owners, timing=timing(valid, 300, 600)), valid


def serial_review(rows, issues):
    epochs, counts, damage, sta = [[]], Counter(), Counter(), []
    last_frame, last_time = 0, None
    for row in rows:
        kind, frame, stamp = row.get("event"), row.get("frame"), clock(row)
        if kind not in EVENTS:
            issues.add("unknownSerialEvent")
            kind = "unclassified"
        counts[kind] += 1
        if kind == "boot" and epochs[-1]:
            epochs.append([])
        if not uint(frame) or frame <= last_frame or not stamp or (
                last_time and any(a > b for a, b in zip(last_time, stamp))):
            issues.add("invalidFrameOrClock")
            epochs[-1].append({})
            continue
        last_frame, last_time = frame, stamp
        epochs[-1].append(row)
        if kind == "sta":
            if row.get("matched") is not True:
                issues.add("staMismatch")
            else:
                sta.append(stamp)
        elif kind == "badFrame":
            damage["missingPrefix"] += int(row.get("hasPrefix") is False)
            damage["missingEnd"] += int(row.get("hasEnd") is False)
            damage["multipleMarkers"] += int(uint(row.get("d6Markers")) and row["d6Markers"] > 1)
            if row.get("d6Kind") in ("summary", "detail", "skip", "ok"):
                damage[row["d6Kind"]] += 1
    for kind in ("boot", "badFrame", "offline", "fatal", "memory"):
        if counts[kind]:
            issues.add(kind)
    groups, times = [], []
    for items in epochs:
        summary, points = epoch(items)
        groups.append(summary)
        times.extend(points)
        if summary["incompleteGroups"]:
            issues.add("incompleteGroup")
        if summary["skipped"]:
            issues.add("skipped")
    if len(groups) != 1 or not enough(groups[0]["timing"], 145):
        issues.add("insufficientD6Coverage")
    return dict(counts=counts, damaged=damage, boots=groups, lostFrames=None), sta, times


def http_review(rows, result, issues):
    timely = gzip_ok = 0
    for row in rows:
        success = (row.get("ok") is True and row.get("request") is True and row.get("complete") is True
                   and row.get("http") == 200 and uint(row.get("length")) and row["length"] > 0
                   and uint(row.get("bytes")) and row["length"] == row["bytes"]
                   and number(row.get("ms")) and row["ms"] <= 7000 and not row.get("failure")
                   and row.get("match", True) is True and row.get("exact", True) is True
                   and (row.get("gzip") is False or row.get("gzip") is True and row.get("exact") is True))
        timely += int(success)
        gzip_ok += int(bool(success and row.get("gzip")))
    if not rows or rows[0].get("match") is not True or any(r.get("match") is False for r in rows):
        issues.add("httpIdentity")
    if any(r.get("usb") is not True for r in rows):
        issues.add("missingUsbHeartbeat")
    if not all(uint(result.get(k)) and result[k] == v for k, v in
               (("scheduled", len(rows)), ("timely", timely), ("matchedGzip", gzip_ok))):
        issues.add("httpReceiptMismatch")
    return dict(scheduled=len(rows), timely=timely, matchedGzip=gzip_ok)


def check_counts(rows, beats, serial, issues):
    # A counter can race its event at the instant of a beat. Require it to
    # lie between the counts at the two surrounding beats on both clocks.
    for key, kinds in (("sta", ("sta",)), ("d6", SUMMARIES)):
        stamps = [clock(item) for item in serial if item.get("event") in kinds]
        for axis in (0, 1):
            times = sorted(t[axis] for t in stamps if t)
            previous = 0
            for index, row in enumerate(rows):
                low = bisect_left(times, beats[index - 1][axis]) if index else 0
                high = bisect_right(times, beats[index + 1][axis]) if index + 1 < len(beats) else len(times)
                value = row.get(key)
                if key == "sta" and key in row and value is None and not previous and not low:
                    continue  # Initial heartbeat can precede the first STA report.
                if not uint(value, high) or value < max(previous, low):
                    issues.add("heartbeatCountMismatch")
                    return
                previous = value


def review_gates(window, issues):
    gates = window.get("gates")
    if not isinstance(gates, list) or not 1 <= len(gates) <= 1024:
        issues.add("invalidGateLog")
        return None
    previous = initial = None
    intervals = []
    failures = short_writes = 0
    for item in gates:
        if not isinstance(item, dict) or not uint(item.get("gate")) or not uint(item.get("flags"), 31):
            issues.add("invalidGateLog")
            return None
        gate, flags = item["gate"], item["flags"]
        if previous is None:
            initial = flags  # May predate this capture. Never a D6 group.
        else:
            elapsed = (gate - previous) & 0xffffffff
            intervals.append(elapsed)
            if not 300000 <= elapsed <= 600000:
                issues.add("invalidGateInterval")
        failures += int(bool(flags))
        short_writes += int(bool(flags & 4))
        previous = gate
    if failures:
        issues.add("gateOutputFailure")
    return dict(initialFlags=initial, changes=len(intervals), failures=failures, shortWrites=short_writes,
                minGapMs=min(intervals, default=None), maxGapMs=max(intervals, default=None))


def review(folder, result_sha256=None):
    issues = set()
    hashes, docs = read_files(folder, issues)
    result, inputs = docs.get("result.json", {}), docs.get("inputs.json", {})
    recorded = result.get("files")
    actual = {k: v for k, v in hashes.items() if k != "result.json"}
    if not isinstance(recorded, dict) or not recorded:
        issues.add("missingFileReceipt")
        file_match = None
    else:
        file_match = actual == recorded
        if not file_match:
            issues.add("fileDigestMismatch")
    anchor = None
    if result_sha256 is not None:
        result_sha256 = result_sha256.lower()
        anchor = sha(result_sha256) and hashes.get("result.json") == result_sha256
        if not anchor:
            issues.add("resultDigestMismatch")
    else:
        issues.add("missingResultAnchor")
    pinned = inputs.get("inputs")
    if (result.get("inputUnchanged") is not True or not isinstance(pinned, dict) or not pinned
            or not all(sha(v) for v in pinned.values()) or not sha(inputs.get("readback"))
            or inputs.get("readback") != result.get("readbackApp") or not sha(inputs.get("web"))
            or not sha(result.get("source", result.get("scriptSHA")))):
        issues.add("inputEvidenceMissingOrChanged")
    if (result.get("formalAcceptance") is not False or inputs.get("formalAcceptance") is not False
            or inputs.get("diagnostic") is not True or inputs.get("intervalSec") != 60):
        issues.add("unknownCaptureContract")
    if (not isinstance(result.get("port"), str) or not re.fullmatch(r"COM[1-9]\d*", result["port"])
            or inputs.get("port") != result["port"]):
        issues.add("unknownIdentity")
    completed = result.get("completed")
    if completed is not True:
        issues.add("missingEndReceipt" if not result else "incompleteCapture")
    if not number(result.get("seconds")) or result["seconds"] < DAY:
        issues.add("insufficientDuration")
    serial, sta, samples = serial_review(docs.get("serial.jsonl", []), issues)
    gates = review_gates(docs["window.json"], issues) if "gates" in docs.get("window.json", {}) else None
    if result.get("outputObserved") is False or ("outputObserved" in result and gates is None):
        issues.add("unconfirmedGateOutput")
    if result.get("error"):
        issues.add("sourceException")
    counts = serial["counts"]
    stats = result.get("serial")
    if not isinstance(stats, dict):
        stats = {}
    minimum = min((g["validMinimum"] for g in serial["boots"] if g["validGroups"]), default=None)
    observed = min((g["observedMinimum"] for g in serial["boots"] if g["observedMinimum"] is not None), default=None)
    if (stats.get("open") is not True or not uint(stats.get("bytes")) or not stats["bytes"]
            or any(stats.get(k) for k in ("interruption", "error", "badFrame", "fatal", "memory",
                                          "boot", "offline", "unmatchedD6", "overflows", "decodeErrors"))):
        issues.add("serialUnhealthyOrMissing")
    if (not uint(result.get("d6Valid")) or result["d6Valid"] != len(samples)
            or not uint(minimum) or stats.get("minD6") != minimum or result.get("d6Minimum") != minimum
            or any(stats.get(k, 0) != counts[k] for k in ("sta", "d6Task", "d6Low", "d6OK", "d6Skip"))
            or result.get("skipped") != counts["d6Skip"]):
        issues.add("serialReceiptMismatch")
    if result.get("continuousD6") is not True:
        issues.add("sourceCoverageUnconfirmed")

    uart = "beats.jsonl" in hashes or "serial-load.json" in hashes or "beats" in result
    has_http = "http.jsonl" in hashes
    if uart and has_http:
        issues.add("ambiguousCapture")
    http = None
    if uart:
        rows = docs.get("beats.jsonl", [])
        if not uint(result.get("beats")) or result["beats"] != len(rows):
            issues.add("beatCountMismatch")
        if any(result.get(k) is not True for k in ("bound", "verifiedSpan", "serialHealthy")):
            issues.add("uartIdentityUnconfirmed")
        if docs.get("pre.json", {}).get("matched") is not True:
            issues.add("missingPreflight")
        if result.get("passiveOnly") is not True:
            if docs.get("serial-load.json", {}).get("activeHttpDuringCapture") is not False:
                issues.add("unknownSerialLoad")
            pre = docs.get("pre-http.jsonl", [])
            if (len(pre) != 3 or pre[0].get("match") is not True or pre[1].get("exact") is not True
                    or not all(x.get("complete") is True and x.get("http") == 200
                               and uint(x.get("length")) and x["length"] > 0 and x.get("bytes") == x["length"]
                               and number(x.get("ms")) and x["ms"] <= 7000 for x in pre)):
                issues.add("missingPreflight")
    elif has_http:
        rows = docs.get("http.jsonl", [])
        http = http_review(rows, result, issues)
        if result.get("validIdentity") is not True:
            issues.add("httpIdentity")
    else:
        rows = []
        issues.add("missingCaptureRows")

    beats = []
    for index, row in enumerate(rows, 1):
        stamp = clock(row)
        if not uint(row.get("slot")) or row["slot"] != index or not stamp:
            issues.add("invalidHeartbeat")
        if stamp:
            beats.append(stamp)
        if uart and row.get("usb") is not True:
            issues.add("usbMismatch")
    if uart and len(beats) == len(rows):
        check_counts(rows, beats, docs.get("serial.jsonl", []), issues)
    beat_stats, sta_stats = timing(beats, 0, 90), timing(sta, 0, 90)
    if not enough(beat_stats, 1441):
        issues.add("insufficientHeartbeats")
    if (len(sta) < 2 or not beats or not near(sta[0], beats[0], 90) or not near(sta[-1], beats[-1], 90)
            or any(sta_stats[k]["minGap"] <= 0 or sta_stats[k]["longGaps"] for k in ("wall", "monotonic"))):
        issues.add("insufficientStaCoverage")
    if (not samples or not beats or not near(samples[0], beats[0], 600)
            or not near(samples[-1], beats[-1], 600)):
        issues.add("sampleBoundaryGap")
    # Check for append, replacement and disappearance, including a result
    # arriving during inspection. Never merge an in-flight and a final view.
    if read_files(folder, issues, hashes_only=True)[0] != hashes:
        issues.add("fileChanged")
    coverage = not issues
    if observed is not None and observed < 512:
        issues.add("below512")
    if not uint(result.get("exit")) or result["exit"] != 0:
        issues.add("sourceExitNotSuccessful")
    if http and http["timely"] != http["scheduled"]:
        issues.add("httpIncompleteOrLate")
    return dict(mode="uart" if uart else "http" if has_http else "unknown", formalAcceptance=False,
                sourceCompleted=completed if type(completed) is bool else None,
                sourceDurationSeconds=result["seconds"] if number(result.get("seconds")) else None,
                fileSHA256=hashes, fileReceiptMatch=file_match, resultAnchorMatch=anchor,
                frozenSourceFilesRehashed=False, serial=serial, sta=sta_stats, heartbeat=beat_stats,
                http=http, gateObservations=gates, observedMinimum=observed, continuousD6=coverage,
                issues=sorted(issues), exit=int(bool(issues)))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--result-sha256")
    args = parser.parse_args(argv)
    try:
        folder = args.directory
        if folder.resolve(strict=True) != folder.absolute() or not folder.is_dir():
            raise ValueError
        report = review(folder, args.result_sha256)
    except (ValueError, OSError, RecursionError, OverflowError):
        report = dict(formalAcceptance=False, continuousD6=False, issues=["invalidEvidence"], exit=1)
    print(json.dumps(report, allow_nan=False, sort_keys=True))
    return report["exit"]


if __name__ == "__main__":
    sys.exit(main())
