"""Validate the isolated T03 build and rehearse recovery against private same-board reads."""
from hashlib import md5, sha256
import struct
import sys
import unittest

from elftools.elf.elffile import ELFFile

from offline import HERE, PROJECT, ROOT, directory, entry, inputs
from preservation import check_identity, image_info, jc, rehearse, require
from compare_images import sdk_revision
from compare_sdk import header, require as require_sdk


def baseline(name):
    logs = entry.local(directory(name) / "ram")
    private = entry.local(ROOT / ".device-config-backups" / (name + "-ram"))
    verified = entry.read(entry.local(logs / "verified.json"))
    for file in ("result.json", "exit.json", "partitions.json", "events.jsonl", "read1.json", "read2.json"):
        require(entry.sha(entry.local(logs / file)) == verified["sources"][file], "Stale source " + file)
    check_identity(entry.read(logs / "result.json"))
    preflight = entry.read(logs / "partitions.json")
    require(preflight["offset"] == jc.TABLE and preflight["sectorReads"] == 2 and
            preflight["tableMD5"] is True and preflight["secondTable"] is False and
            preflight["sectorMD5Verified"] is True, "Missing partition preflight")
    require(entry.read(logs / "exit.json")["exit"] == 0 and verified["written"] is False and
            verified["verifiedReads"] == 2 and verified["bootConfirmed"] is True and
            verified["comparedBytes"] == jc.CAPACITY and verified["image"]["doubleRead"] is True,
            "Incomplete double read")
    paths = [entry.local(private / f"read{i}.bin") for i in (1, 2)]
    require(not paths[0].samefile(paths[1]), "Two independent read files required")
    reads = []
    for i, path in enumerate(paths, 1):
        receipt = entry.read(logs / f"read{i}.json")
        require(path.stat().st_size == receipt["bytes"] == jc.CAPACITY and
                receipt["deviceMD5Verified"] is True and receipt["diskVerified"] is True and
                receipt["step"] == 65536 and receipt["verifiedBlocks"] == 256, "Incomplete read")
        data = path.read_bytes()
        require(sha256(data).hexdigest() == receipt["sha256"] == verified["image"]["sha256"]
                and md5(data, usedforsecurity=False).hexdigest() == receipt["deviceMD5"],
                "Backup digest mismatch")
        require(sha256(data[jc.TABLE:jc.TABLE+4096]).hexdigest() == preflight["sectorSha256"]
                and jc.partition_map(data) == preflight["partitions"], "Preflight table mismatch")
        reads.append(data)
    return reads


def settings(path, info):
    sdk = header(path)
    require_sdk(sdk, {
        "CONFIG_IDF_TARGET": '"esp32p4"', "CONFIG_ESPTOOLPY_FLASHMODE": '"dio"',
        "CONFIG_ESPTOOLPY_FLASHFREQ": '"80m"', "CONFIG_ESPTOOLPY_FLASHSIZE": '"16MB"',
        "CONFIG_BOOTLOADER_OFFSET_IN_FLASH": "0x2000", "CONFIG_PARTITION_TABLE_OFFSET": "0x10000",
        "CONFIG_PARTITION_TABLE_CUSTOM": "1", "CONFIG_PARTITION_TABLE_MD5": "1",
        "CONFIG_SPIRAM_MODE_HEX": "1", "CONFIG_SPIRAM_SPEED_200M": "1",
        "CONFIG_SPIRAM_USE_MALLOC": "1", "CONFIG_SPIRAM_MEMTEST": "1", "CONFIG_SPIRAM_BOOT_INIT": "1",
        "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG": "1", "CONFIG_ESP_SYSTEM_PANIC_PRINT_HALT": "1",
        **{"CONFIG_" + k: None for k in ("SPIRAM_ECC_ENABLE", "SPIRAM_IGNORE_NOTFOUND",
                                         "SPIRAM_FLASH_LOAD_TO_PSRAM", "ESP_COREDUMP_ENABLE_TO_FLASH",
                                         "AUTOSTART_ARDUINO", "BOOTLOADER_APP_ROLLBACK_ENABLE",
                                         "BOOTLOADER_APP_ANTI_ROLLBACK", "SECURE_BOOT", "SECURE_FLASH_ENC_ENABLED")}
    }, "JC T03")
    require(sdk_revision(sdk, "ESP") == sdk_revision(sdk, "ESP32P4") == dict(minFull=301, maxFull=399)
            and sdk_revision(sdk, "ESP_EFUSE_BLOCK") == info["efuseBlockRevision"], "SDK bounds mismatch")


def symbols(path, external=False):
    with path.open("rb") as stream:
        elf = ELFFile(stream)
        require(elf["e_machine"] == "EM_RISCV" and elf.elfclass == 32, "Unexpected object target")
        table = elf.get_section_by_name(".symtab")
        if external:
            return {s.name for s in table.iter_symbols() if s.name and s["st_shndx"] == "SHN_UNDEF"}
        return {s.name: s["st_value"] for s in table.iter_symbols()
                if s.name and isinstance(s["st_shndx"], int)}


def inspect_objects(out, blob):
    linked = symbols(out / (PROJECT + ".elf"))
    external = symbols(out / "startup.cpp.obj", True) | symbols(out / "BoardProfile.cpp.obj", True)
    require("app_main" in linked and linked.get("esp_app_desc") == struct.unpack_from("<I", blob, 24)[0]
            and any("getCompiledBoardProfile" in s for s in linked)
            and any("findBoardPin" in s for s in linked), "Missing FastBee startup or app descriptor")
    require({"spi_flash_cache2phys", "esp_chip_info", "esp_partition_find", "esp_flash_get_physical_size",
             "esp_psram_get_size", "heap_caps_get_free_size", "heap_caps_get_largest_free_block"} <= external,
            "Missing board checks")
    forbidden = ("nvs_flash_", "nvs_set_", "nvs_commit", "nvs_erase_", "esp_partition_write",
                 "esp_partition_erase", "esp_vfs_spiffs_register", "esp_vfs_littlefs_register",
                 "esp_ota_", "esp_wifi_init", "esp_hosted_init", "initArduino")
    # The SDK's flash bounds check may look up the current partition through app_update.
    require(not any(s.startswith(forbidden) for s in
                    ((linked.keys() | external) - {"esp_ota_get_running_partition"})),
            "Unexpected persistent storage or networking code")
    require(not any(s.startswith(("esp_flash_write", "esp_flash_erase", "spi_flash_write",
                                  "spi_flash_erase", "esp_rom_spiflash_", "gpio_", "esp_efuse_"))
                    for s in external), "Unsafe FastBee application dependency")
    return dict(applicationImports=sorted(external), descriptorAddress=hex(linked["esp_app_desc"]),
                sdkFlashSymbols=sorted(s for s in linked if s.startswith(
                    ("esp_flash_write", "esp_flash_erase", "esp_ota_"))))


def inventory(out):
    expected = {"startup.cpp", "BoardProfile.cpp"}
    objects = []
    for row in entry.read(out / "compile_commands.json"):
        source = row["file"].replace("\\", "/")
        if "CMakeFiles/__idf_main.dir/" not in row["command"].replace("\\", "/"):
            continue
        flags = set(row["command"].split())
        require({"-DFASTBEE_BOARD_JC1060P470C=1", "-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=0",
                 "-DFASTBEE_ENABLE_CAMERA=0", "-DFASTBEE_ENABLE_AUDIO=0",
                 "-DFASTBEE_JC_P4_DISPLAY=0", "-DFASTBEE_ENABLE_SCREEN_PANEL=0",
                 "-DFASTBEE_ENABLE_SCREEN_UI=0"} <= flags, "Unverified JC build flags")
        objects.append(source.rsplit("/", 1)[-1])
    require(sorted(objects) == sorted(expected), "Unexpected application source inventory")
    return sorted(objects)


def audit(run, source):
    entry.require_lock()
    entry.check_python()
    out = directory(run)
    receipt = entry.read(out / "build.json")
    before = inputs()
    entry.validate_inputs(entry.read(out / "inputs.json"), before)
    require(receipt["inputs"] == entry.digest(before) and receipt["idf"] == "5.5.4" and
            receipt["written"] is False and receipt["release"] is False, "Build receipt mismatch")
    entry.verify_files(out, receipt["files"])
    audit_files = [HERE / "audit.py", HERE / "preservation.py", HERE / "test_preservation.py",
                   *(entry.HERE / n for n in ("jc1060_layout.py", "compare_images.py",
                                              "compare_sdk.py", "p4_firmware.py"))]
    sources = {p.relative_to(ROOT).as_posix(): entry.sha(p) for p in audit_files}
    dest = out / ("audit-" + entry.stamp())
    dest.mkdir()
    entry.save(dest / "inputs.json", sources)
    blob = (out / (PROJECT + ".bin")).read_bytes()
    table = (out / "partition-table.bin").read_bytes()
    elf_sha = receipt["files"][PROJECT + ".elf"]
    info = image_info(blob, elf_sha)
    settings(out / "sdkconfig.h", info)
    checks = inspect_objects(out, blob)
    checks["applicationSources"] = inventory(out)
    first, second = baseline(source)
    result = rehearse(first, second, table, blob, elf_sha)
    import test_preservation
    suite = test_preservation.cases(first, second, table, blob, elf_sha,
                                    entry.read(directory(source) / "ram/result.json"))
    with (dest / "tests.log").open("x", encoding="utf-8") as log:
        tests = unittest.TextTestRunner(stream=log, verbosity=2).run(suite)
    require(tests.wasSuccessful() and tests.testsRun and not tests.skipped, "Failed offline checks")
    entry.validate_inputs(before, inputs())
    entry.verify_files(ROOT, sources)
    entry.verify_files(out, receipt["files"])
    entry.require_lock()
    entry.save(dest / "report.json", dict(**result, **checks, buildInputs=receipt["inputs"],
               auditInputs=entry.digest(sources), baseline=source, tests=tests.testsRun,
               elfSha256=elf_sha, verifiedSourceSha256=entry.sha(directory(source) / "ram/verified.json")))
    print("JC T03 offline audit OK", dest.relative_to(ROOT), "tests", tests.testsRun)


if __name__ == "__main__":
    audit(*sys.argv[1:])
