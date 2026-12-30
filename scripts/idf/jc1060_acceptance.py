"""JC1060 V3 C6 startup checks on a single, filtered reset observation."""
import json
from pathlib import Path
import re
import sys


MODES = {"2.3.2": "legacy232", "2.12.3": "native2123"}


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


if __name__ == "__main__":
    result = hosted(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8-sig"))["boot"])
    print(json.dumps(result))
    sys.exit(0 if result["ready"] else 2)
