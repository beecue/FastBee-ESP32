"""Admit only the pinned P4 host components. Never stage a slave or a radio image."""
from pathlib import Path
import json
import shutil

# SHA-256 of the registry file lists, distinct from archive hashes in p4-application.lock.
PACKAGES = {
    "esp_hosted": ("2.12.3", "e23eb702", "2b327fc2d242d1f4ce1a0bf10c1a805e82f4ba255962686054e665687a5dcbc7"),
    "esp_wifi_remote": ("1.4.2", "4bd046a7", "425218c24883b2e69e1afa503e84bafe9b4c5e30900e3abed135f0390d59d32f"),
}


def files(entry):
    lock = (entry.HERE / "p4-application.lock").read_text(encoding="utf8")
    result = {}
    for name, (version, digest, checksum) in PACKAGES.items():
        descriptor = lock.split("  espressif/" + name + ":\n")[1].split("\n  espressif/")[0]
        if "component_hash: " + digest not in descriptor or "version: " + version not in descriptor:
            raise ValueError("Component lock drift")
        cache = entry.ROOT / "tmp/p4cache"
        locations = list(cache.glob("service_*/espressif__" + name + "_" + version + "_" + digest))
        if len(locations) != 1:
            raise ValueError("Unique prepopulated IDF component cache required")
        manifest = entry.local(locations[0] / "CHECKSUMS.json")
        if entry.sha(manifest) != checksum:
            raise ValueError("Changed registry checksums")
        for item in json.loads(manifest.read_text(encoding="utf8"))["files"]:
            path = Path(item["path"])
            if len(path.parts) > 1 and path.parts[0] not in ("common", "host", "include", "idf_v5.5"):
                continue
            if len(path.parts) == 1 and not (path.name.startswith(("CMakeLists", "Kconfig", "sdkconfig.rename"))
                                            or path.suffix == ".c" or path.name == "LICENSE"):
                continue
            src = entry.local(manifest.parent / path)
            if entry.sha(src) != item["hash"]:
                raise ValueError("Stale cached source " + path.name)
            result[src] = Path("components") / name / path
    return result


def substitute(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Unexpected Hosted patch site: " + old[:60])
    return text.replace(old, new)


def adapt(root):
    # Only the temporary component tree is patched. Manager and automatic startup are off.
    cmake = root / "CMakeLists.txt"
    source = cmake.read_text(encoding="utf8")
    for unit in ("port/esp/freertos/src/port_esp_hosted_host_init.c", "api/src/esp_hosted_ota_api.c"):
        source = substitute(source, '"$' + '{host_dir}/' + unit + '"', "")
    source = substitute(source, "PRIV_REQUIRES soc esp_netif", "PRIV_REQUIRES esp_wifi_remote sdmmc soc esp_netif")
    cmake.write_text(source, encoding="utf8")

    # Upstream "only if necessary" still pulses EN on probe failure.
    sdio = root / "host/drivers/transport/sdio/sdio_drv.c"
    source = sdio.read_text(encoding="utf8")
    start = source.index("static esp_err_t transport_gpio_reset(")
    end = source.index("int bus_inform_slave_host_power_save_start(void)", start)
    source = source[:start] + """int ensure_slave_bus_ready(void *bus_handle)
{
    int res = transport_card_init(bus_handle, 1500);
    if (res == ESP_OK) set_transport_state(TRANSPORT_RX_ACTIVE);
    return res;
}

""" + source[end:]
    if any(marker in source for marker in ("_h_write_gpio", "transport_gpio_reset", "H_GPIO_PIN_RESET")):
        raise ValueError("SDIO reset path still present")
    sdio.write_text(source, encoding="utf8")

    api = root / "host/api/src/esp_hosted_api.c"
    source = substitute(api.read_text(encoding="utf8"),
                        "ESP_ERROR_CHECK_WITHOUT_ABORT(transport_drv_reconfigure());\n\treturn ESP_OK;",
                        "return transport_drv_reconfigure();")
    source = substitute(source, "ESP_ERROR_CHECK_WITHOUT_ABORT(esp_hosted_reconfigure());",
                        "if (esp_hosted_reconfigure() != ESP_OK) return ESP_FAIL;")
    api.write_text(source, encoding="utf8")

    # An unsupported request may get Resp_Base. Never accept it as successful
    # RAM-only storage, including when the transport reports status zero.
    wrap = root / "host/drivers/rpc/wrap/rpc_wrap.c"
    source = wrap.read_text(encoding="utf8")
    source = substitute(source, "app_resp->msg_id < RPC_ID__Resp_Base",
                        "app_resp->msg_id <= RPC_ID__Resp_Base")
    for suffix, response in (("wifi_init", "WifiInit"), ("wifi_set_storage", "WifiSetStorage"),
                             ("get_coprocessor_fwversion", "GetCoprocessorFwVersion")):
        line = "resp = rpc_slaveif_" + suffix + "(req);"
        expected = 2 if suffix == "get_coprocessor_fwversion" else 1
        if source.count(line) != expected:
            raise ValueError("RPC request sites changed")
        source = source.replace(line, line + """
    if (!resp || resp->msg_id != RPC_ID__Resp_""" + response + """) {
        if (resp) { CLEANUP_RPC(resp); }
        return ESP_FAIL;
    }""")
    wrap.write_text(source, encoding="utf8")

    # Require exactly one C6 identity before TX. Reject an unexpected chip or SDIO
    # mode without asserting and stop waiting before any automatic bus reinit.
    transport = root / "host/drivers/transport/transport_drv.c"
    source = transport.read_text(encoding="utf8")
    source = substitute(source, "event = (struct esp_priv_event *) evt_buf;",
                        """if (len < sizeof(*event)) return;
    event = (struct esp_priv_event *) evt_buf;
    if (event->event_len > len - sizeof(*event)) return;""")
    start = source.rindex("static int process_init_event(")
    end = source.index("int serial_rx_handler(", start)
    init = source[start:end]
    init = substitute(init, "if (!evt_buf)", "int identified = 0;\n\tif (!evt_buf || !len || len > 64)")
    init = substitute(init, "tag_len = *(pos + 1);", """if (len_left < 3) return ESP_FAIL;
        tag_len = *(pos + 1);
        if (!tag_len || tag_len > len_left-2) return ESP_FAIL;
        if ((*pos == ESP_PRIV_FIRMWARE_VERSION || *pos == ESP_PRIV_CAP_EXT) && tag_len != 4)
            return ESP_FAIL;""")
    init = substitute(init, "chip_type = *(pos+2);", """if (identified || tag_len != 1 ||
                *(pos+2) != ESP_PRIV_FIRMWARE_CHIP_ESP32C6) return ESP_FAIL;
            identified = 1;
            chip_type = *(pos+2);""")
    init = substitute(init, "compare_fw_version(slave_fw_version);",
                      "if (!identified) return ESP_FAIL;\n\tcompare_fw_version(slave_fw_version);")
    init = substitute(init, "assert(0);", "return ESP_FAIL;")
    source = source[:start] + init + source[end:]
    source = substitute(source, "retry_slave_connection < MAX_RETRY_TRANSPORT_ACTIVE",
                        "retry_slave_connection < 40")
    transport.write_text(source, encoding="utf8")


def stage(work, entry):
    for src, target in files(entry).items():
        dest = entry.local(work / target)
        dest.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(src, dest)
    adapt(work / "components/esp_hosted")
