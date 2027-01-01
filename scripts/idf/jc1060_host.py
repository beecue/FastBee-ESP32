"""Use the pinned, RAM-only C6 transport from the board example in a full Arduino project."""
import hashlib
import importlib.util
from pathlib import Path
import re
import shutil

import entry

ADAPTER = entry.ROOT / "examples/jc1060-minimal/network/hosted.py"
REPLACE = ("sdio_drv.c", "esp_hosted_api.c", "rpc_wrap.c", "transport_drv.c")
EXCLUDE = ("port_esp_hosted_host_init.c", "esp_hosted_ota_api.c")
HAL = "bf60aa7206837c97021bf1ed28e984a057add130f23b339cee78acf1f400d18c"
WIFI = "959578ae0c0a554e649c5eea104a42b37214c6ebd73dcffc914ac4e601c02662"
SDIO = Path("host/drivers/transport/sdio/sdio_drv.c")
SDIO_RX = entry.ROOT / "patches/idf/jc1060-sdio-rx.inc"
C6_RPC = entry.ROOT / "patches/idf/jc1060-c6-rpc.inc"
TRANSPORT = Path("host/drivers/transport/transport_drv.c")
WRAP = Path("host/drivers/rpc/wrap/rpc_wrap.c")
SLAVE_IF = Path("host/drivers/rpc/slaveif/rpc_slave_if.c")


def adapt_rpc(transport, wrap, slave):
    # These digests cover the normalized sources after the board example's
    # response-ID, timeout and C6-only transport checks. Never modify the cache.
    if [hashlib.sha256(s.encode()).hexdigest() for s in (transport, wrap, slave)] != [
        "fed0f5375a249ac7b2cc9228cce3329a85a279dae66e5d12c8d4fbd353347ffd",
        "373db245dda52df94e841c6e2384a2e1acf67f73f700c4c6ac64867da0f1cbee",
        "682b010ec17dc53dd3a868e924fa5c8dc99f36e1254bc17a0c7d5e788807dd3b",
    ]:
        raise ValueError("Review JC1060 Hosted RPC schema")
    transport = transport.replace("static int compare_fw_version(",
                                  C6_RPC.read_text(encoding="utf8") + "\nstatic int compare_fw_version(")
    transport = transport.replace("int identified = 0;", "int identified = 0, version_seen = 0;")
    transport = transport.replace("// fw_version sent as a little-endian uint32_t",
                                  "if (version_seen++) return ESP_FAIL;")
    transport = transport.replace("*(pos + 5) << 24", "(uint32_t)*(pos + 5) << 24")
    transport = transport.replace("compare_fw_version(slave_fw_version);",
                                  """if (!jc_c6_announce(slave_fw_version)) return ESP_FAIL;
    if (version_seen) compare_fw_version(slave_fw_version);""")
    # Derive each call's enum from the pinned slave interface. Reject at the
    # API boundary, before allocating any request, semaphore or payload.
    ids = dict(re.findall(r"ctrl_cmd_t\s*\*\s*(rpc_slave\w+)\(ctrl_cmd_t \*req\)\s*\{\s*"
                          r"RPC_SEND_REQ\(RPC_ID__Req_(\w+)\)", slave))
    marker = "ctrl_cmd_t *req = RPC_DEFAULT_REQ();"
    header, *sites = wrap.split(marker)
    if len(ids) != 110 or len(sites) != 121 or transport.count("jc_c6_announce(slave_fw_version)") != 1:
        raise ValueError("Incomplete Hosted RPC inventory")
    result = [header.replace("static const char *TAG", "extern int jc_v3_c6_permit(unsigned, int);\n"
                             "static const char *TAG")]
    for site in sites:
        call, = re.findall(r"\b(rpc_slave\w+)\(req\)", site)
        # get_cp_info consumes newer fields of the same version response.
        extended = int(ids[call] == "GetCoprocessorFwVersion" and "cp_chip_id" in site.split("\n}", 1)[0])
        result.append(f"if (!jc_v3_c6_permit(RPC_ID__Req_{ids[call]}, {extended})) "
                      "return ESP_ERR_NOT_SUPPORTED;\n\t" + marker + site)
    wrap = "".join(result)
    if wrap.count("Req_GetCoprocessorFwVersion, 1)") != 1:
        raise ValueError("Missing extended version check")
    storage = "int rpc_wifi_set_storage(wifi_storage_t storage)\n{"
    wrap = wrap.replace(storage, storage + "\n\tif (storage != WIFI_STORAGE_RAM) return ESP_ERR_NOT_SUPPORTED;")
    begin = wrap.index(storage)
    end = wrap.index("\n}", begin)
    body = wrap[begin:end].replace("return rpc_rsp_callback(resp);", """int rc = rpc_rsp_callback(resp);
    if (rc == ESP_OK) ESP_LOGI(TAG, "JC_V3_WIFI_RAM_READY");
    return rc;""")
    if body.count("JC_V3_WIFI_RAM_READY") != 1:
        raise ValueError("Missing RAM-only storage reply")
    wrap = wrap[:begin] + body + wrap[end:]
    return transport, retain_ram_ack(wrap)


def retain_ram_ack(wrap):
    # A transient ESP_LOGI line can be absent from a USB capture. Publish
    # the actual storage response, and clear it on a new Wi-Fi lifecycle.
    if hashlib.sha256(wrap.encode()).hexdigest() != "72d9c59fc3661b548872b47a98fd596b308d2bc837e45c6b98449ae3795f1a6a":
        raise ValueError("Review JC1060 Wi-Fi acknowledgement sites")
    marker = "extern int jc_v3_c6_permit(unsigned, int);"
    wrap = wrap.replace(marker, marker + """
static unsigned jc_ram_ack;
unsigned jc_v3_ram_ack(void);
unsigned jc_v3_ram_ack(void)
{
    return __atomic_load_n(&jc_ram_ack, __ATOMIC_ACQUIRE);
}""")
    for name in ("init", "deinit", "set_storage"):
        signature = r"(int rpc_wifi_" + name + r"\([^)]*\)\n\{)"
        wrap, count = re.subn(signature, r"\1" + "\n    __atomic_store_n(&jc_ram_ack, 0, __ATOMIC_RELEASE);", wrap)
        if count != 1:
            raise ValueError("Missing Wi-Fi lifecycle guard: " + name)
    return wrap.replace('if (rc == ESP_OK) ESP_LOGI(TAG, "JC_V3_WIFI_RAM_READY");',
                        """if (rc == ESP_OK) {
        __atomic_store_n(&jc_ram_ack, 1, __ATOMIC_RELEASE);
        ESP_LOGI(TAG, "JC_V3_WIFI_RAM_READY");
    }""")


def adapt_clock(source, substitute):
    # Keep the SDK ceiling and wiring intact. Select the initial card clock
    # on this specific host before esp_hosted_init freezes the configuration.
    line = "    esp_err_t err = esp_hosted_sdio_set_config(&conf);"
    return substitute(source, line, """    conf.clock_freq_khz = 20000;
""" + line)


def retain_board_transport(source, substitute):
    # The framework owns the C6 link from boot. Stopping the last Wi-Fi
    # interface must still deinit Wi-Fi and clear its RAM ack, but tearing
    # down SDIO here would abandon a live peer with pending packets.
    return substitute(source, """  if (!hosted_ble_active) {
    return hostedDeinit();""", """  if (!hosted_ble_active) {
    return hosted_initialized;""")


def adapt_sdio(source):
    # Pin the LF-normalized 2.12.3 source *after* removing the slave reset path.
    if hashlib.sha256(source.encode()).hexdigest() != "321b4ad076a087b15f885570028f05be36a27245c18b5b453733177ceabc09c2":
        raise ValueError("Review JC1060 streaming SDIO driver")
    start = source.index("// SDIO streaming mode\n// return a buffer")
    end = source.index("// double buffer task to transfer", start)
    source = source[:start] + SDIO_RX.read_text(encoding="utf8") + "\n#endif\n\n" + source[end:]
    source = source.replace('#include "esp_hosted_event.h"', '''#include "esp_hosted_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if H_SDIO_HOST_RX_MODE != H_SDIO_HOST_STREAMING_MODE || !H_SDIO_RX_BLOCK_ONLY_XFER
#error "Review JC1060 SDIO RX mode"
#endif''')
    source = source.replace("assert(reg_buf);", "if (!reg_buf) jc_rx_stop(0, REG_BUF_LEN);")
    source = source.replace("rxbuff = sdio_rx_get_buffer(len_from_slave);\n\t\tassert(rxbuff);",
                            "rxbuff = jc_rx_acquire_locked(len_from_slave);")
    source = source.replace("sdio_generate_slave_intr(ESP_OPEN_DATA_PATH);\n\n\tfor (;;) {",
                            "jc_rx_open();\n\tbool first_snapshot = true;\n\n\tfor (;;) {")
    source = source.replace("res = g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, HOSTED_BLOCK_MAX);",
                            """res = first_snapshot ? ESP_OK :
            g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, HOSTED_BLOCK_MAX);
        first_snapshot = false;""")
    source = source.replace("sdio_clear_intr(interrupts);", """if (sdio_clear_intr(interrupts)) {
            SDIO_DRV_UNLOCK();
            jc_rx_stop(7, 0);
        }""")
    if source.count("jc_rx_open();") != 1 or source.count("first_snapshot") != 3 or "assert(rxbuff)" in source:
        raise ValueError("Review SDIO startup sequence")
    # No reliable byte count is available after a partial CMD53 transfer.
    start = source.index("//TODO: unclear, on failure case")
    end = source.index("if (double_buf.read_index < 0)", start)
    return source[:start] + """if (unlikely(ret)) jc_rx_stop(3, len_from_slave);
        sdio_rx_byte_count = (sdio_rx_byte_count + len_from_slave) % ESP_RX_BYTE_MAX;

        """ + source[end:]


def stage(work):
    spec = importlib.util.spec_from_file_location("jc_host", ADAPTER)
    hosted = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hosted)
    folder = work / "jc_host"
    for source, dest in hosted.files(entry).items():
        if dest.parts[1] == "esp_hosted":
            path = entry.local(folder.joinpath(*dest.parts[2:]))
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, path)
    hosted.adapt(folder)
    rpc = adapt_rpc(*[(folder / p).read_text(encoding="utf8") for p in (TRANSPORT, WRAP, SLAVE_IF)])
    for path, source in zip((TRANSPORT, WRAP), rpc):
        (folder / path).write_text(source, encoding="utf8")
    sdio = folder / SDIO
    sdio.write_text(adapt_sdio(sdio.read_text(encoding="utf8")), encoding="utf8")
    # Keep component-manager dependencies, include paths and original registry sources intact.
    # Replace only the four reviewed C files and omit auto-start and slave updater from this target.
    cmake = work / "CMakeLists.txt"
    with cmake.open("a", encoding="utf8") as out:
        out.write("\nset(jc_target __idf_espressif__esp_hosted)\n")
        out.write("get_target_property(jc_sources ${jc_target} SOURCES)\n")
        for name in EXCLUDE + REPLACE:
            out.write('list(FILTER jc_sources EXCLUDE REGEX "(^|/)' + name.replace(".", "[.]") + '$")\n')
        out.write('set_property(TARGET ${jc_target} PROPERTY SOURCES "${jc_sources}")\n')
        for name in REPLACE:
            source, = folder.rglob(name)
            out.write('target_sources(${jc_target} PRIVATE "' + source.as_posix() + '")\n')
    component = work / "components/framework-arduinoespressif32"
    hal = component / "cores/esp32/esp32-hal-hosted.c"
    wifi = component / "libraries/WiFi/src/WiFiGeneric.cpp"
    if entry.sha(hal) != HAL or entry.sha(wifi) != WIFI:
        raise ValueError("Review Arduino host and RAM-only WiFi paths")
    source = hal.read_text(encoding="utf8")
    source = adapt_clock(source, hosted.substitute)
    # A failed version check must not leave the initialized flag latched. Block
    # additional attempts until reboot rather than reinitializing an unknown peer.
    source = hosted.substitute(source, "static bool hostedInit() {", """static bool hostedInit() {
  static bool rejected = false;
  if (rejected) return false;""")
    source = hosted.substitute(source, "    hosted_initialized = true;", "    rejected = true;")
    source = hosted.substitute(source, "    hostedHasUpdate();", """    if (esp_hosted_get_coprocessor_fwversion(&slave_version_struct) != ESP_OK) return false;
    unsigned minor = slave_version_struct.minor1, patch = slave_version_struct.patch1;
    if (slave_version_struct.major1 != 2 || !((minor == 3 && patch == 2) || (minor == 12 && patch == 3)))
      return false;
    hosted_initialized = true;
    rejected = false;""")
    source = retain_board_transport(source, hosted.substitute)
    hal.write_text(source, encoding="utf8")
    return {p.relative_to(work).as_posix(): entry.sha(p) for p in [hal, wifi, *entry.files(folder)]}


def verify(work, database):
    paths = [Path(row["file"]).resolve() for row in database]
    for name in EXCLUDE + REPLACE:
        found = [p for p in paths if p.name == name]
        if name in EXCLUDE:
            if found:
                raise ValueError("Unwanted host unit " + name)
        elif len(found) != 1 or work / "jc_host" not in found[0].parents:
            raise ValueError("Incorrect SDIO unit " + name)
