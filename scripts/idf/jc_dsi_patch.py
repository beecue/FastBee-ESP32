"""Isolate bounded JD9165 startup in the JC1060 ELF probe's temporary component."""
import hashlib
from pathlib import Path

import entry


PATCH = entry.ROOT / "patches/idf/jc1060-dsi-5.5.4.inc"
COMPONENT = Path("components/esp_lcd")
BUS = "dsi/esp_lcd_mipi_dsi_bus.c"
DBI = "dsi/esp_lcd_panel_io_dbi.c"
DPI = "dsi/esp_lcd_panel_dpi.c"
PRIVATE = "dsi/mipi_dsi_priv.h"
# Hash all original component files except test_apps. Pin the external DSI
# HAL/LL and timer API as well. No in-place edits or fallback to another SDK.
LCD_SHA = "f95dbcacf9f38581087a3b7f67dfab49c5909a9fe7f50c293f71b483aa78b416"
HAL_SHA = "cf2e1f18b707c31828a5bfde5cfe6a0d7933572cef0338aa93773ad03147f395"
HAL = ("hal/mipi_dsi_hal.c", "hal/include/hal/mipi_dsi_hal.h",
       "hal/esp32p4/include/hal/mipi_dsi_host_ll.h", "hal/esp32p4/include/hal/mipi_dsi_phy_ll.h",
       "hal/esp32p4/include/hal/mipi_dsi_ll.h", "esp_timer/include/esp_timer.h")


def _originals(idf):
    if (idf / "version.txt").read_text(encoding="utf-8").strip() != "5.5.4":
        raise ValueError("JC1060 requires ESP-IDF 5.5.4")
    lcd = idf / COMPONENT
    files = {p.relative_to(lcd).as_posix(): p.read_bytes() for p in lcd.rglob("*")
             if p.is_file() and "test_apps" not in p.relative_to(lcd).parts}
    if entry.digest({k: hashlib.sha256(v).hexdigest() for k, v in files.items()}) != LCD_SHA:
        raise ValueError("Unreviewed JC1060 esp_lcd inputs")
    if entry.digest({k: entry.sha(idf / "components" / k) for k in HAL}) != HAL_SHA:
        raise ValueError("Unreviewed JC1060 DSI HAL inputs")
    return files


def _apply(files):
    def replace(name, original, replacement):
        if files[name].count(original.encode()) != 1:
            raise ValueError("Unexpected JC1060 patch context in " + name)
        files[name] = files[name].replace(original.encode(), replacement.encode())

    # Only component-private declarations change. Keep the original SDK error
    # paths and the public panel interfaces used by ScreenDevice.
    replace("CMakeLists.txt", 'set(priv_requires "esp_mm"', 'set(priv_requires "esp_timer" "esp_mm"')
    replace(PRIVATE, "} esp_lcd_dsi_bus_t;", """    bool jc_dbi_closed;
    bool jc_dbi_started;
} esp_lcd_dsi_bus_t;
#include "esp_timer.h"
#include "jc1060-dsi-5.5.4.inc" """.rstrip())
    files["dsi/" + PATCH.name] = PATCH.read_bytes()
    replace(BUS, """    while (!mipi_dsi_phy_ll_is_pll_locked(hal->host)) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    while (!mipi_dsi_phy_ll_are_lanes_stopped(hal->host, num_data_lanes)) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }""", '    ESP_GOTO_ON_ERROR(jc_dsi_wait_phy(dsi_bus, num_data_lanes), err, TAG, "JC DSI PHY failed");')
    # This is the existing single destructor used for both partial init and
    # normal shutdown. Nothing can access the host after disabling its clocks.
    replace(BUS, "    int bus_id = bus->bus_id;", """    int bus_id = bus->bus_id;
    if (bus->hal.host) {
        mipi_dsi_hal_deinit(&bus->hal);
    }""")
    # The stock HAL DCS helpers spin and return void. Keep the original DBI
    # allocation/deletion. Use LL FIFO status with one deadline per command.
    replace(DBI, """    mipi_dsi_hal_context_t *hal = &bus->hal;

    mipi_dsi_hal_host_gen_write_dcs_command(hal, dbi_io->virtual_channel, lcd_cmd, dbi_io->lcd_cmd_bits / 8, param, param_size);

    return ESP_OK;""", """    return jc_dsi_write(bus, dbi_io->virtual_channel, dbi_io->lcd_cmd_bits,
                        dbi_io->lcd_param_bits, lcd_cmd, param, param_size);""")
    replace(DBI, """    esp_lcd_dbi_io_t *dbi_io = __containerof(io, esp_lcd_dbi_io_t, base);
    esp_lcd_dsi_bus_handle_t bus = dbi_io->bus;
    mipi_dsi_hal_context_t *hal = &bus->hal;

    mipi_dsi_hal_host_gen_read_dcs_command(hal, dbi_io->virtual_channel, lcd_cmd, dbi_io->lcd_cmd_bits / 8, param, param_size);

    return ESP_OK;""", """    (void)io; (void)lcd_cmd; (void)param; (void)param_size;
    return ESP_ERR_NOT_SUPPORTED;""")
    replace(DPI, "    dw_gdma_channel_handle_t dma_chan = dpi_panel->dma_chan;",
            '    ESP_RETURN_ON_ERROR(jc_dsi_begin_scan(bus), TAG, "JC DSI bus not ready");\n'
            '    dw_gdma_channel_handle_t dma_chan = dpi_panel->dma_chan;')


def _destination(work):
    if work.parent != entry.ROOT / "tmp" or not work.name.startswith("fastbee-j"):
        raise ValueError("JC1060 DSI requires a temporary probe directory")
    return entry.local(work / COMPONENT)


def _expected(idf):
    files = _originals(idf)
    _apply(files)
    return files, {(COMPONENT / name).as_posix(): hashlib.sha256(blob).hexdigest()
                   for name, blob in files.items()}


def stage(work, idf):
    """Use only a fresh project component. Never reuse or edit the SDK tree."""
    dest = _destination(work)
    files, hashes = _expected(idf)
    dest.mkdir(parents=True, exist_ok=False)
    for name, blob in files.items():
        output = entry.local(dest / name)
        output.parent.mkdir(parents=True, exist_ok=True)
        with output.open("xb") as stream:
            stream.write(blob)
    entry.verify_files(work, hashes)
    return hashes


def verify(work, idf, hashes, *, build_dir=None):
    """Reject changed inputs or a CMake fallback to the unbounded SDK component."""
    dest = _destination(work)
    _, expected = _expected(idf)
    entry.validate_inputs(expected, hashes)
    entry.validate_inputs(expected, {(COMPONENT / name).as_posix(): value
                                     for name, value in entry.tree(dest).items()})
    build_dir = build_dir or work / "build"
    info = entry.read(build_dir / "project_description.json")
    if (info["target"] != "esp32p4" or info["build_components"].count("esp_lcd") != 1 or
            Path(info["build_component_info"]["esp_lcd"]["dir"]).resolve() != dest):
        raise ValueError("Unexpected JC1060 esp_lcd component")
    db = entry.read(build_dir / "compile_commands.json")
    for rel in (BUS, DBI, DPI):
        actual = [Path(row["file"]).resolve() for row in db if Path(row["file"]).name == Path(rel).name]
        if actual != [dest / rel]:
            raise ValueError("Incorrect JC1060 compile source: " + rel)
