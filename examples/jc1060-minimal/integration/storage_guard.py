"""Read-only JC1060 audit of an offline source freeze. Never authorizes a write.

Run from the project root: storage_guard.py jc1060-YYYYMMDD-HHMM
Optional --sdk-work tmp/fastbee-jc-... inspects a retained IDF working copy.
Optional --link artifacts/<run>/link-... checks a completed link-only receipt.
Zero means that the evidence is consistent with BLOCKED, not deployable.
"""
import argparse
import csv
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
T08 = ROOT / "artifacts/jc1060-20261227-2043/audit-20261227T131836763057Z/report.json"
FLASH_END = 0x1000000
# Independent of the candidate app size. None of the four partitions, gaps,
# boot area or erased tail may serve as an implicit FastBee data volume.
FACTORY = (
    ("nvs", "data", "nvs", 0x11000, 0x6000),
    ("phy_init", "data", "phy", 0x17000, 0x1000),
    ("factory", "app", "factory", 0x20000, 0x700000),
    ("storage", "data", "spiffs", 0x720000, 0x800000),
)


class AuditError(ValueError):
    pass


def require(condition, reason):
    if not condition:
        raise AuditError(reason)


def local(path):
    require(path.resolve(strict=True) == path.absolute() and ROOT in path.parents,
            "Non-local evidence")
    return path


def digest(path):
    return sha256(local(path).read_bytes()).hexdigest()


def text(path):
    return local(path).read_text(encoding="utf-8-sig")


def unique(items):
    result = dict(items)
    require(len(result) == len(items), "Duplicate field")
    return result


def read(path):
    return json.loads(text(path), object_pairs_hook=unique)


def factory_map():
    lines = text(HERE.parent / "partitions.csv").splitlines()
    parts = []
    for row in csv.reader(line for line in lines if line.strip() and not line.lstrip().startswith("#")):
        require(len(row) == 6 and not row[-1].strip(), "Unexpected partition flags")
        name, kind, subtype, start, size, _ = map(str.strip, row)
        parts.append((name, kind, subtype, int(start, 0), int(size, 0)))
    require(tuple(parts) == FACTORY, "Layout has changed, including label, subtype, order or bounds")
    return {name: [offset, offset + size] for name, _, _, offset, size in parts}


def t08_protection(parts):
    # Read the public audit only. Do not open flash dumps or replay T08.
    record = read(T08)
    require(record["stage"] == "T08" and record["mode"] == "memory-only" and
            record["factoryRevision"] == 302 and record["tableSectorMatches"] is True and
            record["comparedBytes"] == FLASH_END and record["storage"] == "PSRAM" and
            record["hardware"] == "NOT_RUN" and record["tests"] == 15, "T08 scope mismatch")
    for key in ("persisted", "physicalRestore", "writeAllowed", "written", "c6Modified"):
        require(record[key] is False, "Unexpected T08 flag")
    app = record["firmware"]
    start, end = parts["factory"]
    require(app["sha256"] == "02c40280c7775bfcd9ff6a79107bfea2b401c1f6c342d1d5e45fc218aba77b6e"
            and app["bytes"] == 1258880 and int(app["offset"], 0) == start and
            int(record["factoryStart"], 0) == start and int(record["slotEndExclusive"], 0) == end,
            "T08 application mismatch")
    payload = start + app["bytes"]
    erase_end = (payload + 4095) & ~4095
    require(erase_end <= end and int(record["payloadEndExclusive"], 0) == payload and
            int(record["eraseEndExclusive"], 0) == erase_end, "T08 bounds mismatch")
    regions = {name: span for name, span in parts.items() if name != "factory"}
    regions.update(bootAndTable=[0, parts["nvs"][0]], gap=[parts["phy_init"][1], start],
                   unusedFactory=[erase_end, end], tail=[parts["storage"][1], FLASH_END])
    require(set(record["protected"]) == set(regions), "Missing protected range")
    for name, (lo, hi) in regions.items():
        region = record["protected"][name]
        require(region["unchanged"] is True and region["bytesCompared"] == hi - lo and
                int(region["start"], 0) == lo and int(region["endExclusive"], 0) == hi,
                "T08 protected range mismatch")
    for key in ("midErase", "allErased", "partialApp"):
        require(record["interruptedRollback"][key] is True, "Missing interruption evidence")
    return {"reportSha256": digest(T08), "scope": "T08_MEMORY_ONLY", "protectedRegions": len(regions)}


def freeze(source, archive):
    stamp = read(archive / "snapshot.json")
    files = {}
    for kind in ("src", "include"):
        for folder, dirs, names in os.walk(local(source / kind), onerror=io_failure):
            dirs[:] = [d for d in dirs if d not in ("__pycache__", ".pio", ".git", "node_modules")]
            for d in dirs:
                local(Path(folder) / d)
            for name in names:
                p = Path(folder) / name
                files[p.relative_to(source).as_posix()] = digest(p)
    require(files == read(archive / "source.json") and
            sha256(json.dumps(files, sort_keys=True).encode()).hexdigest() == stamp["source"],
            "Frozen source mismatch")
    patch = archive / "original-jc-panel.patch"
    if not patch.exists():
        patch = HERE / "jc-panel.patch"
    require(digest(patch) == stamp["patch"], "Missing matching JC patch")
    return stamp, len(files)


def io_failure(error):
    raise error


def code_risks(source):
    # Textual call sites supplement the layout audit. They do not demonstrate
    # reachability at runtime and cannot make an unknown storage medium safe.
    s = source / "src"
    panel = text(s / "core/ScreenPanelManager.cpp")
    config = text(s / "systems/ConfigStorage.cpp")
    framework = text(s / "core/FastBeeFramework.cpp")
    require("JC_BOARD_UNVERIFIED" in text(s / "core/PeripheralManagerValidation.cpp"),
            "Board admission changed")
    for func, operation in (("loadInitialLayout", "loadConfigFile("), ("writeEnvelope", "LittleFS.")):
        pos = panel.index("bool ScreenPanelManager::" + func + "(")
        body = panel[pos:panel.index("\n}", pos)]
        require(body.index("if (!jcPanelStorageAvailable()) return false;") < body.index(operation),
                "Panel veto missing before filesystem use")
    require(config.index("prefs.begin(Storage::PREFERENCES_NAMESPACE, false)") <
            config.index("LittleFS.begin(false)") < config.index("ConfigMigration::recoverAtBoot()")
            and framework.index("ConfigStorage::getInstance().initialize()") <
            framework.index("FileUtils::initialize()"), "Review changed boot order")
    return {"panelGates": 2, "preferencesBeforeFs": True, "configMountFormatOnFail": False,
            "fileUtilsDefaultsToFormat": "formatIfFailed = true" in text(source / "include/utils/FileUtils.h"),
            "explicitFormatterPresent": "LittleFS.format()" in config,
            "webDependsOnLittleFS": "LittleFS.open(gzipPath" in text(s / "network/WebHandlerContext.cpp")}


def sdk_config(path):
    raw = text(path)
    flags = unique([line.split("=", 1) for line in raw.splitlines() if line.startswith("CONFIG_") and "=" in line])
    require(flags["CONFIG_IDF_TARGET"] == '"esp32p4"' and
            flags["CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6"] == "y", "Not the JC SDK target")
    offset = int(flags["CONFIG_PARTITION_TABLE_OFFSET"], 0)
    return {"sha256": digest(path), "partitionTableOffset": hex(offset),
            "matchesFactoryOffset": offset == 0x10000,
            "arduinoAutostart": flags.get("CONFIG_AUTOSTART_ARDUINO") == "y",
            "wifiNvs": flags.get("CONFIG_ESP_WIFI_NVS_ENABLED") == "y"}


def working_sdk(directory):
    fw = directory / "components/framework-arduinoespressif32"
    paths = [fw / "cores/esp32/main.cpp", fw / "cores/esp32/esp32-hal-misc.c",
             fw / "libraries/LittleFS/src/LittleFS.h", fw / "libraries/LittleFS/src/LittleFS.cpp"]
    main, misc, header, fs = map(text, paths)
    require(main.index("initArduino();") < main.index("xTaskCreateUniversal(loopTask") and
            misc.index("nvs_flash_init();", misc.index("void initArduino()")) <
            misc.index("esp_partition_erase_range(partition, 0, partition->size)") and
            all(k in misc for k in ("ESP_ERR_NVS_NO_FREE_PAGES", "ESP_ERR_NVS_NEW_VERSION_FOUND")),
            "Changed Arduino startup requires review")
    require('partitionLabel = "spiffs"' in header and ".grow_on_mount = true" in fs,
            "Changed filesystem policy requires review")
    return {"config": sdk_config(directory / "sdkconfig"), "startupEraseRisk": True,
            "componentSha256": {p.name: digest(p) for p in paths}}


def review_link(directory, stamp):
    receipt = read(directory / "receipt.json")
    require(receipt["snapshot"] == stamp and receipt["revision"] == 302 and
            receipt["temporaryElfOnly"] is True and receipt["partitionLayout"] == "SDK_LINK_ONLY" and
            receipt["hardware"] == "NOT_RUN" and receipt["physicalPersistence"] == "NOT_RUN",
            "Not the requested provisional ELF")
    for key in ("release", "written", "c6Modified", "factoryStorageAllowed"):
        require(receipt[key] is False, "Unexpected link receipt permission")
    return {"receiptSha256": digest(directory / "receipt.json"), "config": sdk_config(directory / "sdkconfig")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", nargs="?", default="jc1060-20261227-2106")
    parser.add_argument("--sdk-work", type=Path)
    parser.add_argument("--link", type=Path)
    args = parser.parse_args()
    require(re.fullmatch(r"jc1060-[0-9]{8}-[0-9]{4}", args.run), "Invalid run")
    source = local(ROOT / "tmp" / ("fastbee-jc-" + args.run[7:]))
    archive = local(ROOT / "artifacts" / args.run)
    parts = factory_map()
    record = t08_protection(parts)
    stamp, count = freeze(source, archive)
    risks = code_risks(source)
    work = link = "NOT_RUN"
    if args.sdk_work:
        path = ROOT / args.sdk_work
        require(path.parent == ROOT / "tmp" and path.name.startswith("fastbee-jc-"), "Invalid SDK directory")
        work = working_sdk(local(path))
    if args.link:
        path = ROOT / args.link
        require(path.parent == archive and path.name.startswith("link-"), "Invalid link directory")
        link = review_link(local(path), stamp)
    print(json.dumps(dict(guard="PASS", deployment="BLOCKED", writeAllowed=False, written=False,
                          hardware="NOT_RUN", physicalPersistence="NOT_RUN", release=False,
                          run=args.run, sourceSha256=stamp["source"], sources=count, patchSha256=stamp["patch"],
                          allowedStorageRanges=[], factoryTableOffset="0x10000", rangesEndExclusive=parts,
                          reason="NO_DEDICATED_FASTBEE_STORAGE", t08=record, callSites=risks,
                          sdkWorkingCopy=work, link=link), sort_keys=True, indent=2))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, TypeError, OSError, KeyError, AttributeError, OverflowError, csv.Error) as exc:
        print(json.dumps(dict(guard="FAILED", deployment="BLOCKED", writeAllowed=False,
                              reason=str(exc) if isinstance(exc, AuditError) else "MISSING_OR_CHANGED_EVIDENCE")), file=sys.stderr)
        sys.exit(1)
