"""Check a single JC1060 V3 display observation, C6 startup or GT911 configuration."""
import hashlib
import json
from pathlib import Path
import re
import sys


MODES = {"2.3.2": "legacy232", "2.12.3": "native2123"}


def display_window(receipt, edges="unknown", center="unknown"):
    """Evaluate a steady, awake desktop interval, separately from its visual inspection.

    Each scan or light row starts with the receive time in milliseconds, followed
    by the fields of JC_V3_SCAN or JC_V3_LIGHT in serial order. Do not splice
    intervals or mix observations from before and after a brightness change.
    """
    if not isinstance(receipt, dict):
        receipt = {}

    def rows(name, width):
        data = receipt.get(name)
        if not isinstance(data, list) or not 3 <= len(data) <= 400:
            return []
        if any(not isinstance(r, list) or len(r) != width
               or any(type(n) is not int or n < 0 for n in r) for r in data):
            return []
        if any(not 12000 <= b[0] - a[0] <= 18000 for a, b in zip(data, data[1:])):
            return []
        return data

    failures = []
    scan, light = rows("scan", 5), rows("light", 8)
    if receipt.get("alerts") != []:
        failures.append("ALERTS")
    if not scan or any(not 15000 <= ms <= 17000 or sleep or not 59 * ms <= 1000 * frames <= 63 * ms
                       for _, ms, frames, sleep, _ in scan):
        failures.append("SCAN")
    elif not any(row[4] == 0 for row in scan):
        failures.append("NO_IDLE_WINDOW")
    level = light[0][2] if light else None
    if light:
        # JC V3 has a 10% floor and LEDC maps 1023 to constant high.
        expected = (1023 * (1000 + 90 * level) + 5000) // 10000
        expected = 1024 if expected == 1023 else expected
    if not light or level > 100 or any(row[1:] != [19531, level, expected, expected, light[0][5], 0, 1]
                                       for row in light):
        failures.append("BACKLIGHT")
    if scan and light and (abs(scan[0][0] - light[0][0]) > 17000 or
                           abs(scan[-1][0] - light[-1][0]) > 17000):
        failures.append("WINDOW_MISMATCH")
    telemetry_ok = not failures
    if edges == "flicker":
        failures.append("VISIBLE_FLICKER")
    if center == "flicker":
        failures.append("CENTER_FLICKER")
    if edges not in ("steady", "flicker") or center not in ("steady", "flicker"):
        failures.append("VISUAL_PENDING")
    return dict(ready=not failures, telemetryOk=telemetry_ok, failed=failures,
                brightness=level, scanSamples=len(scan), lightSamples=len(light))


def voice_window(serial, station):
    """One physical push-to-talk turn. Never infer audible speech from PCM submission.

    The last boot reason can predate this observation. A fresh brownout is
    identified by the serial listener or a boot within the measured interval.
    Missing console messages, interrupted HTTP and a stale successful turn
    must not pass, even if the device has since come back online.
    """
    serial = serial if isinstance(serial, dict) else {}
    station = station if isinstance(station, dict) else {}
    failed = []
    alerts = serial.get("alerts")
    if alerts != []:
        failed.append("ALERTS")
        if isinstance(alerts, list) and any(isinstance(a, list) and a and a[-1] == "brownout" for a in alerts):
            failed.append("BROWNOUT")
    times = station.get("time")
    if (not isinstance(times, list) or len(times) != 2 or any(
            not isinstance(r, dict) or any(type(r.get(k)) is not int or r[k] < 0 for k in ("at", "uptime"))
            for r in times)):
        failed.append("MISSING_UPTIME")
    else:
        wall = times[1]["at"] - times[0]["at"]
        elapsed = (times[1]["uptime"] - times[0]["uptime"]) & 0xffffffff
        if (not 0 < wall <= 720000 or not elapsed or abs(elapsed - wall) > 2000
                or any(r["uptime"] > 0xffffffff for r in times)):
            failed.append("UPTIME_DISCONTINUITY")
    if (station.get("error") or station.get("problems") != [] or not isinstance(station.get("pages"), list)
            or "voice" not in station["pages"]):
        failed.append("FIELD")
    stages = serial.get("stages")
    complete = ["begin", "rx", "send", "reply", "pa", "done"]
    if (not isinstance(stages, list) or not 6 <= len(stages) <= 10 or
            any(not isinstance(s, list) or len(s) != 2 or type(s[0]) is not int or
                not isinstance(s[1], str) for s in stages) or
            any(b[0] < a[0] for a, b in zip(stages, stages[1:])) or
            "MISSING_UPTIME" in failed or stages[0][0] < times[0]["at"] or stages[-1][0] > times[1]["at"] or
            [s[1] for s in stages if s[1] != "warm"] not in (complete, ["renew"] + complete)):
        failed.append("VOICE_SEQUENCE")
    voice = station.get("voice")
    if (not isinstance(voice, list) or len(voice) < 2 or
            any(not isinstance(s, dict) or any(type(s.get(k)) is not int or s[k] < 0
                for k in ("at", "cloud", "turns", "degraded")) for s in voice) or
            any(a["at"] > b["at"] for a, b in zip(voice, voice[1:]))):
        failed.append("MISSING_COUNTERS")
    else:
        start, end = voice[0], voice[-1]
        if ("VOICE_SEQUENCE" not in failed and
                (start["at"] > stages[0][0] or end["at"] < stages[-1][0])):
            failed.append("COUNTER_WINDOW")
        if (any(end[k] != start[k] + 1 for k in ("turns", "cloud")) or end["degraded"] != start["degraded"]
                or end.get("playback") != "CLOUD" or end.get("reason") != "OK"
                or type(end.get("playbackMs")) is not int or end["playbackMs"] <= 0
                or any(s.get("bound") is not True or s.get("released") is not True
                       or s.get("pending") is not False or s.get("failed") is not False for s in (start, end))):
            failed.append("CLOUD_PLAYBACK")
    return dict(telemetryOk=not failed, failed=failed, physicalConfirmed=False)


def link_samples(text):
    return [list(map(int, row)) for row in re.findall(
        r"JC_V3_C6_LINK ms=(\d{1,10}) tx=([01]) peer=([01]) ram=([01])(?=\s|$)", text
    )[:8]]


def hosted(boot):
    """The SDK's one-off transport log is diagnostic only. Demand live proof."""
    sig = boot.get("signals", {})
    startup = boot.get("startup", [])
    events = boot.get("hostedEvents", [])
    links = boot.get("linkSamples", [])
    failures = []
    if (not 135 <= boot.get("seconds", 0) < 180 or boot.get("panic", True)
            or len(boot.get("resetReason", [])) != 1 or any(sig.get(name) != 1 for name in (
                "Loaded app from partition at offset 0x20000", "JC_V3_SLOT_READY", "JC_V3_BOOT_DRAWN",
                "ESP-ROM:esp32p4", "[STEP3]", "[Hosted] RPC ready"))
            or sig.get("[STEP13]") != 2):
        failures.append("BOOT")
    if (any(sig.get(name) for name in ("JC_V3_LOCAL_ONLY", "[Hosted] RPC unavailable",
                                      "Failed to get ESP_Hosted slave transport up", "Rebooting"))
            or boot.get("rpcFailures") != [] or boot.get("transportDetails") != []
            or any(name in startup for name in (
                "JC_V3_C6_VERSION_REJECTED", "JC_V3_C6_START_FAILED", "sdmmc_card_init failed",
                "esp_hosted_connect_to_slave failed", "failed to init event", "esp_hosted_init failed",
                "Transport TX not ready", "SDIO mode mismatch", "esp_hosted_sdio_set_config failed",
                "failed to read registers", "Failed to connect to slave", "Host is resetting itself",
                "failed to read data", "Failed to read data", "Failed to push data to rx queue",
                "Dropping packet(s) from stream"))
            or any(name in events for name in (
                "No response from slave", "Invalid slave version", "Failed to get slave version",
                "Failed to read slave registers", "Failed to write slave registers", "Slave unresponsive",
                "slave unresponsive", "Transport setup failed", "transport setup failed"))):
        failures.append("TRANSPORT")
    first = [re.fullmatch(r"JC_V3_SDIO_FIRST base=(\d+) count=(\d+) poll=(\d+)", s)
             for s in startup if s.startswith("JC_V3_SDIO_FIRST")]
    if (startup.count("JC_V3_C6_EN_RELEASED") != 1 or len(first) != 1 or not first[0]
            or int(first[0][1]) == int(first[0][2]) or not 0 <= int(first[0][3]) < 100):
        failures.append("SDIO")
    versions = [re.fullmatch(r"\[Hosted\] RPC ready, slave=(\d+\.\d+\.\d+) elapsed=(\d+) ms", s)
                for s in events if s.startswith("[Hosted] RPC ready")]
    version = versions[0][1] if len(versions) == 1 and versions[0] else None
    mode = MODES.get(version)
    if not mode or [s for s in startup if s.startswith("JC_V3_C6_PROFILE")] != [
            f"JC_V3_C6_PROFILE host=2.12.3 mode={mode}"]:
        failures.append("VERSION")
    # At least two separate in-window 30 s samples, including one late in
    # startup. Reject stale, reordered or contradictory samples.
    if (not 2 <= len(links) <= 5
            or any(not isinstance(row, list) or len(row) != 4 or
                   any(type(v) is not int for v in row) or row[1:] != [1, 1, 1] or
                   not 30000 <= row[0] <= boot.get("seconds", 0) * 1000 for row in links)
            or links[-1][0] < 90000
            or any(b[0] - a[0] < 30000 for a, b in zip(links, links[1:]))):
        failures.append("LINK")
    return dict(ready=not failures, failed=failures, version=version, mode=mode,
                transportText="Transport active" in events, ramText="JC_V3_WIFI_RAM_READY" in startup)


# This is the observed JC V3 report-only profile, not a factory parameter table.
V3_PARAMS = "077654285c48afaeaa0bed4f0a450e08074f425d865ed32250033f28c6c1c4a5"
V3_BLOCKS = [
    ["8047", "112", "3436", "3770d93e70d8f63e219ccb8a134311e7d986d2765207fab538e7a2474d1efe97"],
    ["80B7", "30", "210", "2014cb48cd047c6d9f7f9a932d3e9b3eaac66337a4b2a13b0a459ec7022afbcf"],
    ["80D5", "42", "1017", "31cfd1c93c05f9e5c72454421ca35b6cbea8a3e1e2962d1274dfd4311737d120"],
]


def gt911(boot):
    """Reconcile one filtered JC V3 boot receipt without trusting its summary flags."""
    missing = dict(ready=False, failed=["CONFIG_EVIDENCE"], chipValid=None, ramValid=None)
    if not isinstance(boot, dict):
        return missing
    checks = boot.get("configCheck")
    if (not isinstance(checks, list) or len(checks) != 1 or not isinstance(checks[0], list)
            or len(checks[0]) != 6 or not all(isinstance(s, str) for s in checks[0])):
        return missing
    chip, pair, tail, ram, fresh, tag = checks[0]
    if (chip not in ("EB", "C9") or chip != pair or chip != tail or fresh != "0"
            or not re.fullmatch("[0-9A-F]{8}", tag) or boot.get("blocks") != V3_BLOCKS
            or boot.get("paramsSha") != [V3_PARAMS] or boot.get("vendorVersion") != [["63", "63"]]):
        return missing
    # Fingerprint of the measured 186-byte EB/Fresh=0 snapshot. A corrected
    # checksum would change that fingerprint. No such chip read is on file.
    if chip == "EB" and tag != "D0E6CD35":
        return missing
    # Sum 0x8047..0x80FE only. Neither the checksum nor Fresh is a parameter.
    total = sum(int(row[2]) for row in boot["blocks"])
    expected = f"{(-total) & 255:02X}"
    residue = (total + int(chip, 16)) & 255
    valid = int(residue == 0)
    # Older captures predate these two independent flags. When present they
    # must describe exactly one profile and agree with the observed bytes.
    if "chipRam" in boot and boot["chipRam"] != [[str(valid), "1"]]:
        return missing
    if (boot.get("source") != [["00", f"{residue:02X}", str(valid)]]
            or boot.get("sourceFailures") != 0 or boot.get("profileFaults") != 0
            or boot.get("profiles") != [["00", str(total), chip, ram, "1"]]
            or boot.get("linear") != [["185", "1", chip, ram, "1"]]
            or boot.get("linearCount") != 1 or boot.get("linearBeforeReady") is not True
            or boot.get("configAudit") != [f"JC_V3_GT911_AUDIT matched=1 bytes=184 checksum={chip} fresh=0 retries=0"]):
        return missing

    def lines(key, prefix):
        rows = boot.get(key)
        if not isinstance(rows, list) or not all(isinstance(s, str) for s in rows):
            return []
        return [s for s in rows if s.startswith(prefix)]

    if (lines("gt911", "GT911: device ") != [
            "GT911: device product=39313100 fw=0x1060 reported=1085x600 config=1024x600"]
            or lines("gt911", "GT911: config ") != [
                f"GT911: config attempt={i} version=0x63 maxPoints=5 switch1=0x0D refresh=20ms "
                f"checksum=0x{chip} fresh=0x00 valid={valid}" for i in (1, 2, 3)]):
        return missing
    failed = [] if valid else ["CHIP_CHECKSUM"]
    io = boot.get("io")
    ram_ok = (ram == expected and boot.get("cache") == [
        f"JC_V3_GT911_CACHE device={chip} local={ram} verified=1"]
        and isinstance(io, list) and len(io) >= 2 and all(
            isinstance(row, list) and len(row) == 5 and all(type(v) is int and v >= 0 for v in row)
            and row[-1] == 1 for row in io))
    if not ram_ok:
        failed.append("RAM_COPY")
    if (lines("startup", "JC_V3_GT911_REPORT_ONLY") != [
            f"JC_V3_GT911_REPORT_ONLY width=1085 height=600 configRejected={1-valid} reads=3 live=1"]
            or boot.get("gtArms") != 0 or boot.get("gtResult") != [] or boot.get("gtUnverified") != 0):
        failed.append("REPORT_ONLY")
    signals = boot.get("signals")
    if (boot.get("panic") is not False or not isinstance(signals, dict)
            or signals.get("JC_V3_TOUCH_READY") != 1 or signals.get("ESP-ROM:esp32p4") != 1
            or any(k.startswith("SCREEN_TOUCH_GT911_") for k in signals)):
        failed.append("TOUCH_STARTUP")
    return dict(ready=not failed, failed=failed, chip=chip, expected=expected, residue=f"{residue:02X}",
                chipValid=bool(valid), ramValid=ram_ok, reportOnly="REPORT_ONLY" not in failed,
                touchReady="TOUCH_STARTUP" not in failed)


def _check_table_length_and_fresh(data):
    if len(data) not in (184, 185, 186) or (len(data) == 186 and data[185] > 1):
        raise ValueError("invalid GT911 length or Fresh")


def read_gt911_table(content, form):
    """Decode a vendor export only. Do not execute code or fill missing bytes."""
    if len(content) > 8192:
        raise ValueError("GT911 export exceeds 8 KiB")
    if form == "hex":
        text = content.decode("utf-8-sig").strip()
        if text.startswith("{") and text.endswith("}"):
            text = text[1:-1].strip().removesuffix(",").rstrip()
        tokens = re.split(r"\s*,\s*|\s+", text)
        if not all(re.fullmatch(r"(?:0[xX])?[0-9a-fA-F]{2}", t) for t in tokens):
            raise ValueError("expected hexadecimal bytes")
        content = bytes(int(t, 16) for t in tokens)
    elif form != "bin":
        raise ValueError("unknown GT911 format")
    if content.startswith(b"\x80\x47"):
        content = content[2:]
    _check_table_length_and_fresh(content)
    return content


def compare_gt911_table(data, module):
    """Compare with the observed V3 profile. Even a match cannot establish provenance."""
    if type(module) is not int or not 0 <= module <= 5:
        raise ValueError("invalid GT911 sensor ID")
    _check_table_length_and_fresh(data)
    params = data[:184]
    calculated = (-sum(params)) & 0xff
    checksum = data[184] if len(data) > 184 else None
    differences = []
    for address, length, subtotal, digest in V3_BLOCKS:
        start = int(address, 16)
        offset = start - 0x8047
        part = params[offset:offset + int(length)]
        if sum(part) != int(subtotal) or hashlib.sha256(part).hexdigest() != digest:
            differences.append(f"{address}-{start + int(length) - 1:04X}")
    match = not differences and hashlib.sha256(params).hexdigest() == V3_PARAMS
    return dict(moduleMatches=module == 0, parametersMatch=match, differentRanges=differences,
                calculatedChecksum=f"{calculated:02X}", checksum=None if checksum is None else f"{checksum:02X}",
                checksumValid=None if checksum is None else checksum == calculated,
                fresh=data[185] if len(data) == 186 else None,
                sameParametersValidChecksum=module == 0 and match and checksum == calculated,
                provenance="NOT_VERIFIED", deviceWrite=False)


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receipt", type=Path)
    parser.add_argument("--display", action="store_true", help="check one stationary desktop interval")
    parser.add_argument("--edges", choices=("unknown", "steady", "flicker"),
                        help="on-site edge brightness observation during this interval")
    parser.add_argument("--center", choices=("unknown", "steady", "flicker"),
                        help="on-site center brightness observation during this interval")
    parser.add_argument("--gt911", action="store_true", help="check GT911 instead of the C6 link")
    parser.add_argument("--table", type=Path, help="compare a JC V3 GT911 export offline, without changing the verdict")
    parser.add_argument("--format", choices=("bin", "hex"))
    parser.add_argument("--module", type=lambda s: int(s, 0), choices=range(6), help="sensor ID supplied by vendor")
    args = parser.parse_args()
    options = (args.table, args.format, args.module)
    if args.display:
        if args.gt911 or any(v is not None for v in options):
            parser.error("display and GT911 checks require separate observations")
        result = display_window(json.loads(args.receipt.read_text(encoding="utf-8-sig")),
                                args.edges or "unknown", args.center or "unknown")
        print(json.dumps(result))
        sys.exit(0 if result["ready"] else 2)
    if args.edges or args.center:
        parser.error("--edges and --center require --display")
    if any(v is not None for v in options) and (not args.gt911 or None in options):
        parser.error("table comparison requires --gt911, --table, --format and --module")
    boot = json.loads(args.receipt.read_text(encoding="utf-8-sig"))["boot"]
    result = gt911(boot) if args.gt911 else hosted(boot)
    if args.table is not None:
        if result["failed"] not in ([], ["CHIP_CHECKSUM"]):
            parser.error("missing or inconsistent GT911 profile evidence")
        try:
            with args.table.open("rb") as stream:
                data = read_gt911_table(stream.read(8193), args.format)
            result["candidate"] = compare_gt911_table(data, args.module)
        except (OSError, ValueError):
            parser.error("unreadable or invalid GT911 table")
    print(json.dumps(result))
    table_ok = args.table is None or result["candidate"]["sameParametersValidChecksum"]
    sys.exit(0 if result["ready"] and table_ok else 2)
