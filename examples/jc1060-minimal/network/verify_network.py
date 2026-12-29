"""JC offline host tests, component admission and independent per-image R6 rehearsals."""
from pathlib import Path
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from elftools.elf.elffile import ELFFile
from build_network import ROOT, HERE, STAGES, T05, inputs, entry, directory, hosted, panel
from audit import baseline, settings, symbols
from compare_sdk import header, require as require_sdk
from compare_images import image_header
from preservation import image_info, rehearse, require
from test_preservation import cases
from verify import check as check_panel

PINS = dict(CLK=18, CMD=19, D0=14, D1=15, D2=16, D3=17, RESET=54)
VENDOR = "f9ec1205c5fa1e497032dedcee33d2ab9560bd2768fc1ea06acb6d8e2773f80c"
REQUIRED = {"esp_chip_info", "esp_flash_get_physical_size", "esp_psram_get_size", "esp_partition_find",
            "spi_flash_cache2phys", "esp_lcd_new_dsi_bus", "esp_lcd_new_panel_dpi", "esp_cache_msync",
            "esp_lcd_dpi_panel_register_event_callbacks", "i2c_new_master_bus", "i2c_master_transmit_receive",
            "esp_hosted_init", "esp_hosted_connect_to_slave", "esp_hosted_get_coprocessor_fwversion",
            "esp_wifi_init", "esp_wifi_set_storage", "esp_wifi_set_mode", "esp_wifi_set_config", "esp_wifi_start",
            "esp_wifi_stop", "esp_wifi_deinit", "esp_hosted_deinit", "esp_wifi_connect", "esp_wifi_disconnect",
            "esp_netif_get_ip_info", "httpd_start", "httpd_stop", "httpd_register_uri_handler", "httpd_req_recv"}
MQTT = {"esp_mqtt_client_init", "esp_mqtt_client_start", "esp_mqtt_client_subscribe_single",
        "esp_mqtt_client_enqueue", "esp_mqtt_client_stop", "esp_mqtt_client_destroy"}


def reference(tools):
    path = tools["arduino"] / "variants/esp32p4/pins_arduino.h"
    pins = {k: int(v) for k, v in re.findall(r"^#define BOARD_SDIO_ESP_HOSTED_(\w+)\s+(\d+)",
                                             path.read_text(encoding="utf8"), re.M)}
    require(pins == PINS, "Different Arduino mapping")
    result = dict(variant=entry.sha(path), sdio=pins, slot=1, width=4, kHz=40000, resetDriven=False,
                  hosted="2.12.3", remote="1.4.2", physical="NOT_RUN", installedC6="UNKNOWN")
    if not os.environ.get("JC1060_C6_REFERENCE"):
        result["vendor"] = "NOT_PROVIDED"
        return result
    # Only the known public distribution. No arbitrary image or device reads.
    file = Path(os.environ["JC1060_C6_REFERENCE"])
    require(file.name == "JC-C6-slave_v2.3.2.bin" and file.is_file() and file.stat().st_size == 1196480
            and entry.sha(file) == VENDOR, "Expected the original vendor reference")
    app = file.read_bytes()[0x10000:]
    meta = image_header(app, "esp32c6", 1 << (app[3] >> 4))
    markers = ["WifiSetStorage", "GetCoprocessorFwVersion", "WifiSetConfig", "nvs_enable", "SDIO"]
    require(all(s.encode() in app for s in markers), "Vendor markers differ")
    require(app[48:80].split(b'\0')[0] == b'f0a63f7-dirty' and app[80:112].split(b'\0')[0] ==
            b'network_adapter' and app[144:176].split(b'\0')[0] == b'v5.5', "Different vendor descriptor")
    result["vendor"] = dict(name=file.name, sha256=VENDOR, appOffset="0x10000", header=meta,
                            descriptor="network_adapter f0a63f7-dirty v5.5", markers=markers,
                            provesCompatibility=False)
    return result


def test_inputs():
    files = [HERE / "verify_network.py", *entry.files(HERE / "test"), panel.PANEL / "verify.py",
             *(panel.base.HERE / name for name in ("audit.py", "preservation.py", "test_preservation.py")),
             *(entry.HERE / name for name in ("jc1060_layout.py", "p4_firmware.py", "compare_images.py",
                                               "compare_sdk.py")), ROOT / "test/browser/package-lock.json"]
    return {**inputs(), **{p.relative_to(ROOT).as_posix(): entry.sha(p) for p in files}}


def host(dest, tools):
    cc = shutil.which("g++") or shutil.which("clang++")
    node = shutil.which("node")
    require(cc and node, "C++17 and Node are required")
    with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jn-test-") as temp:
        work = Path(temp)
        hosted.stage(work, entry)
        staged = entry.tree(work)
        entry.save(dest / "components.json", staged)
        inc = work / "test"
        for filename in ("core/MemoryBudget.h", "esp_event.h", "esp_hosted.h", "esp_log.h", "esp_netif.h",
                         "esp_timer.h", "esp_wifi.h", "esp_wifi_default.h", "freertos/FreeRTOS.h",
                         "freertos/task.h", "freertos/queue.h", "lwip/def.h", "lwip/sockets.h", "esp_random.h",
                         "mqtt_client.h", "esp_http_server.h"):
            (inc / filename).parent.mkdir(parents=True, exist_ok=True)
            (inc / filename).touch()
        env = {**os.environ, "TMP": temp, "TEMP": temp, "TMPDIR": temp}
        with (dest / "host.log").open("xb") as log:
            def run(cmd):
                subprocess.run(cmd, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=80)
            run([cc, "--version"])
            run([node, "--version"])
            for name, stage in (("policy", "6"), ("session", "6"), ("session", "7"), ("http", "7")):
                target = work / (name + stage + ".exe")
                run([cc, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-DJC_NETWORK_STAGE=" + stage,
                     "-I", inc, "-I", HERE / "main", HERE / "test" / (name + ".cpp"), "-o", target])
                run([target])
            run([node, HERE / "test/web.cjs"])
        return staged


def sections(elf_path, length):
    with elf_path.open("rb") as stream:
        sections = {s.name: s["sh_size"] for s in ELFFile(stream).iter_sections()
                    if s["sh_flags"] & 2 and s["sh_size"] > 0}
    require({".dram0.data", ".dram0.bss", ".iram0.text"} <= sections.keys(), "Unexpected P4 section layout")
    return dict(bytes=length, dramData=sections[".dram0.data"], dramBss=sections[".dram0.bss"],
                dramStatic=sections[".dram0.data"] + sections[".dram0.bss"], iramText=sections[".iram0.text"],
                allocatedSections=sections, slotFree=0x700000-length, runtimePeak="NOT_RUN")


def config(path, info):
    settings(path, info)
    sdk = header(path)
    expected = dict(ESP_HOSTED_IDF_SLAVE_TARGET='"esp32c6"', ESP_HOSTED_ENABLED="1",
                    ESP_WIFI_REMOTE_ENABLED="1", ESP_WIFI_REMOTE_LIBRARY_HOSTED="1",
                    ESP_HOSTED_CP_TARGET_ESP32C6="1", SLAVE_IDF_TARGET_ESP32C6="1",
                    ESP_HOSTED_SDIO_HOST_INTERFACE="1", ESP_HOSTED_SDIO_SLOT="1", ESP_HOSTED_SDIO_BUS_WIDTH="4",
                    ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ="40000", ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE="54",
                    ESP_HOSTED_SDIO_RX_Q_SIZE="12", ESP_HOSTED_SDIO_TX_Q_SIZE="12", FREERTOS_HZ="1000",
                    WIFI_RMT_SOFTAP_SUPPORT="1", ESP_MAIN_TASK_STACK_SIZE="8192")
    expected.update({"ESP_HOSTED_SDIO_PIN_" + k: str(v) for k, v in PINS.items() if k != "RESET"})
    for flag in ("ESP_WIFI_NVS_ENABLED", "WIFI_RMT_NVS_ENABLED", "ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE",
                 "ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE", "ESP_HOSTED_HOST_POWER_SAVE_ENABLED",
                 "ESP_HOSTED_CLI_ENABLED", "ESP_HOSTED_WIFI_AUTO_CONNECT_ON_STA_START",
                 "ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP", "ESP_HOSTED_NETWORK_SPLIT_ENABLED",
                 "LWIP_IP_FORWARD", "LWIP_IPV6", "LWIP_IPV4_NAPT", "HTTPD_LOG_PURGE_DATA"):
        expected[flag] = None
    require_sdk(sdk, {"CONFIG_" + k: v for k, v in expected.items()}, "JC networking")
    return {**expected, **{k[7:]: v for k, v in sdk.items() if k.endswith(("_TASK_STACK", "_STACK_SIZE",
            "_RESERVE_INTERNAL", "_MAX_SOCKETS", "_Q_SIZE", "_MAX_REQ_HDR_LEN", "_MAX_URI_LEN"))}}


def inspect(out, stage, elf_path, blob):
    linked = symbols(elf_path)
    objects = {"BoardProfile", "entry", "display", "touch", "network", "management"}
    if stage == "T07":
        objects.add("telemetry")
    app = set().union(*(symbols(out / (o + ".cpp.obj"), True) for o in objects))
    require(linked.get("esp_app_desc") == struct.unpack_from("<I", blob, 24)[0] and "app_main" in linked and
            any("getCompiledBoardProfile" in s for s in linked) and any("findBoardPin" in s for s in linked),
            "Missing preflight")
    needed = REQUIRED | (MQTT if stage == "T07" else set())
    require(needed <= app and needed <= linked.keys(), "Missing calls " + str(sorted(needed - (app & linked.keys()))))
    require({"esp_wifi_remote_init", "esp_wifi_remote_set_storage", "rpc_wifi_set_storage",
             "ensure_slave_bus_ready", "esp_wifi_remote_set_config"} <= linked.keys(), "Missing SDIO RPC path")
    if stage == "T06":
        require(not any(s.startswith("esp_mqtt_") for s in linked), "T06 unexpectedly includes MQTT")
    forbidden = ("nvs_flash_", "nvs_set_", "nvs_commit", "nvs_erase_", "esp_partition_write",
                 "esp_partition_erase", "esp_vfs_spiffs_register", "esp_vfs_littlefs_register",
                 "esp_ota_", "esp_hosted_slave_ota", "esp_hosted_host_init", "transport_gpio_reset",
                 "hold_slave_reset_gpio", "release_slave_reset_gpio", "initArduino")
    bad = {s for s in app | linked.keys() if s.startswith(forbidden)} - {"esp_ota_get_running_partition"}
    require(not bad, "Unexpected storage or lifecycle function " + str(sorted(bad)))
    require(not any(s.startswith(("esp_flash_write", "esp_flash_erase", "spi_flash_write", "spi_flash_erase",
                                  "esp_rom_spiflash_", "esp_efuse_", "esp_restart", "esp_hosted_cp_gpio",
                                  "esp_wifi_restore")) for s in app), "Unsafe direct application dependency")
    sources = set()
    db = entry.read(out / "compile_commands.json")
    compiled = {Path(row["file"]).name for row in db}
    require({"esp_hosted_api.c", "sdio_drv.c", "esp_wifi_with_remote.c", "rpc_wrap.c"} <= compiled and
            not ({"port_esp_hosted_host_init.c", "esp_hosted_ota_api.c"} & compiled), "Wrong transport units")
    for row in db:
        command = row["command"].replace("\\", "/")
        if "CMakeFiles/__idf_main.dir/" in command and row["file"].endswith(".cpp"):
            require({"-DJC_STAGE=5", "-DJC_NETWORK_STAGE=" + stage[-1], "-DFASTBEE_BOARD_JC1060P470C=1",
                     "-DFASTBEE_ENABLE_AUDIO=0", "-DFASTBEE_ENABLE_CAMERA=0",
                     "-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=0"} <= set(command.split()), "Wrong flags")
            sources.add(Path(row["file"]).stem)
    require(sources == objects, "Wrong compilation units")
    for name in ("app.js", "index.html"):
        require((HERE / "main" / name).read_bytes() + b"\0" in blob, "Missing Web asset " + name)
    return dict(compiled=sorted(sources), verifiedCalls=sorted(needed), applicationImports=sorted(app),
                sdkOta=sorted(s for s in linked if s.startswith("esp_ota_")))


def check(out, stage, reads, identity, dest, expected, components):
    receipt = entry.read(out / "build.json")
    name = "fastbee-jc-" + stage.lower()
    require(receipt["written"] is False and receipt["release"] is False and receipt["c6Modified"] is False and
            receipt["idf"] == "5.5.4" and receipt["stage"] == stage and receipt["project"] == name,
            "Unexpected build receipt")
    entry.validate_inputs(expected, entry.read(out / "inputs.json"))
    require(receipt["inputs"] == entry.digest(expected), "Source mismatch")
    staged = entry.read(out / "staged.json")
    require(receipt["staged"] == entry.digest(staged), "Staged source mismatch")
    entry.validate_inputs(components, {k: v for k, v in staged.items()
                                      if k.startswith(("components/esp_hosted/", "components/esp_wifi_remote/"))})
    prior = entry.read(T05 / "staged.json")
    for k in ("main/t03_check.inc", "main/display.cpp", "main/touch.cpp", "main/gesture.h",
              "main/geometry.h", "main/panel.h", "partitions.csv"):
        require(prior[k] == staged[k], "T05 drift: " + k)
    entry.verify_files(out, receipt["files"])
    blob = (out / (name + ".bin")).read_bytes()
    table = (out / "partition-table.bin").read_bytes()
    elf = out / (name + ".elf")
    digest = entry.sha(elf)
    info = image_info(blob, digest, stage)
    sdk = config(out / "sdkconfig.h", info)
    linkage = inspect(out, stage, elf, blob)
    result = rehearse(*reads, table, blob, digest, stage)
    require(result["factoryEfuseHeader"] == [0, 199] and info["efuseBlockRevision"] ==
            dict(minFull=0, maxFull=199), "Unexpected eFuse revision range")
    with (dest / (stage + ".log")).open("x", encoding="utf8") as stream:
        suite = cases(*reads, table, blob, digest, identity, stage)
        test = unittest.TextTestRunner(stream=stream, verbosity=2).run(suite)
    require(test.wasSuccessful() and test.testsRun >= 15 and not test.skipped, "Preservation regression")
    entry.verify_files(out, receipt["files"])
    return dict(**result, **linkage, sdk=sdk, resources=sections(elf, len(blob)), tests=test.testsRun,
                elfSha256=digest, stage=stage, inputs=receipt["inputs"], staged=receipt["staged"],
                dsi=receipt["dsi"], tableSha256=entry.sha(out / "partition-table.bin"))


def verify(mode, run, t06, source):
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    dest = directory(run) / (mode.lower() + "-" + entry.stamp())
    dest.mkdir(parents=True)
    print("Evidence", dest.relative_to(ROOT), flush=True)
    before = test_inputs()
    entry.save(dest / "inputs.json", before)
    reference_data = reference(tools)
    entry.save(dest / "comparison.json", reference_data)
    components = host(dest, tools)
    report = dict(inputs=entry.digest(before), host="PASS", writeAllowed=False, hardware="NOT_RUN",
                  c6Modified=False, reference=reference_data, components=entry.digest(components))
    if mode == "Audit":
        data = baseline(source)
        identity = entry.read(directory(source) / "ram/result.json")
        previous = check_panel(T05, "T05", data, identity, dest)
        previous["resources"] = sections(T05 / "fastbee-jc-t05.elf", previous["firmware"]["bytes"])
        items = {"T05": previous}
        for stage in STAGES:
            out = directory(t06 if stage == "T06" else run) / stage
            items[stage] = check(out, stage, data, identity, dest, inputs(), components)
            print(stage, items[stage]["firmware"]["bytes"], items[stage]["eraseEndExclusive"], flush=True)
        for field in ("tableSha256", "rollbackSha256", "dsi"):
            require(len({item[field] for item in items.values()}) == 1, "Inconsistent " + field)
        for field in ("inputs", "staged"):
            require(items["T06"][field] == items["T07"][field], "Network application drift")
        report.update(stages=items, baseline=source, builds=dict(T06=t06, T07=run))
    entry.validate_inputs(before, test_inputs())
    entry.require_lock()
    entry.save(dest / "report.json", report)
    print("JC network offline", mode, "passed")


if __name__ == "__main__":
    verify(*sys.argv[1:])
