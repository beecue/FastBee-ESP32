"""Link a P4 + C6, DSI and touch ELF without running hardware or publishing a target."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import camera_bsp
import entry
from build import _environment, job_limit


# C6 firmware, board revision, reset timing and SoftAP still require measurement.
# Never inherit the 16 MB C5 carrier or the station-only demo defaults.
COMMON = {
    "ESPTOOLPY_FLASHSIZE_32MB": "y", "SPIRAM": "y",
    "SLAVE_IDF_TARGET_ESP32C6": "y", "ESP_HOSTED_CP_TARGET_ESP32C6": "y",
    "ESP_HOSTED_P4_DEV_BOARD_NONE": "y", "ESP_HOSTED_SDIO_HOST_INTERFACE": "y",
    "ESP_HOSTED_SDIO_SLOT_1": "y", "ESP_HOSTED_SDIO_4_BIT_BUS": "y",
    "ESP_HOSTED_SDIO_GPIO_RESET_SLAVE": "54", "ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE": "n",
    "ESP_WIFI_SOFTAP_SUPPORT": "y",
}
SDIO = dict(CMD=19, CLK=18, D0=14, D1=15, D2=16, D3=17)
for name, pin in SDIO.items():
    suffix = "_4BIT_BUS" if name in ("D1", "D2", "D3") else ""
    COMMON[f"ESP_HOSTED_PRIV_SDIO_PIN_{name}{suffix}_SLOT_1"] = str(pin)
RESOLVED = {
    "IDF_TARGET": '"esp32p4"', "ESP_HOSTED_IDF_SLAVE_TARGET": '"esp32c6"',
    "ESP_WIFI_REMOTE_LIBRARY_HOSTED": "y", "ESP_HOSTED_SDIO_SLOT": "1",
    "ESP_HOSTED_SDIO_BUS_WIDTH": "4", "ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE": "54",
    **{"ESP_HOSTED_SDIO_PIN_" + k: str(v) for k, v in SDIO.items()},
}
DEPS = {"esp_hosted": "2.12.3", "esp_wifi_remote": "1.4.2",
        "esp_lcd_ek79007": "2.0.2", "esp_lcd_touch_gt911": "1.2.2"}


def settings(kit, revision):
    if kit not in ("7b", "7b-c") or revision not in ("1.3", "3.0"):
        raise ValueError("Explicit kit and P4 revision group required")
    values = dict(COMMON)
    before = revision == "1.3"
    values["ESP32P4_SELECTS_REV_LESS_V3"] = "y" if before else "n"
    values["ESP32P4_REV_MIN_100" if before else "ESP32P4_REV_MIN_300"] = "y"
    dependencies = dict(DEPS)
    if kit == "7b-c":
        dependencies["esp_video"] = "2.6.0"
        values.update(ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE="y", ESP_VIDEO_ENABLE_DVP_VIDEO_DEVICE="n",
                      CAMERA_OV5647="y", CAMERA_OV5647_AUTO_DETECT_MIPI_INTERFACE_SENSOR="y")
    return values, dependencies


def check_dependencies(lock, dependencies):
    versions = {}
    for block in re.split(r"(?m)^  (?=\S)", lock):
        package = block.partition(":")[0].removeprefix("espressif/")
        found = re.findall(r"(?m)^    version: (\S+)$", block)
        if found:
            if package in versions or len(found) != 1:
                raise ValueError("Duplicate or malformed component lock")
            versions[package] = found[0]
    if (re.findall(r"(?m)^target: (\S+)$", lock) != ["esp32p4"] or
            any(versions.get(k) != v for k, v in {**dependencies, "idf": "5.5.4"}.items()) or
            ("esp_video" not in dependencies and {"esp_video", "esp_cam_sensor", "esp_h264"} & versions.keys())):
        raise ValueError("Incompatible component closure for 7B kit")


PANEL = r"""
#include <esp_lcd_ek79007.h>
#include <esp_lcd_touch_gt911.h>
// Check the supplied IDF 5.5 panel templates without starting either bus.
bool display_probe_defaults(void) {
    esp_lcd_dsi_bus_config_t bus = EK79007_PANEL_BUS_DSI_2CH_CONFIG();
    esp_lcd_dpi_panel_config_t panel = EK79007_1024_600_PANEL_60HZ_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB888);
    esp_lcd_panel_io_i2c_config_t touch = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    return bus.num_data_lanes == 2 && bus.lane_bit_rate_mbps == 900 &&
           panel.video_timing.h_size == 1024 && panel.video_timing.v_size == 600 &&
           panel.num_fbs == 1 && panel.dpi_clock_freq_mhz == 52 && touch.dev_addr == 0x5d;
}
"""


PROBE = r"""
#include "camera/boards/WaveshareP4Touch7B.h"
#include <esp_hosted.h>
#include <esp_wifi.h>
#include <esp_lcd_ek79007.h>
#include <esp_lcd_touch_gt911.h>
#if PROBE_CAMERA_KIT
#include <esp_video_init.h>
#endif
using Board = FastBee::Camera::Boards::WaveshareP4Touch7B;
extern "C" bool display_probe_defaults(void);
static_assert(CONFIG_ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE == Board::c6Reset);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_CMD == Board::cmd && CONFIG_ESP_HOSTED_SDIO_PIN_CLK == Board::clk);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_D0 == Board::data[0] && CONFIG_ESP_HOSTED_SDIO_PIN_D1 == Board::data[1]);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_D2 == Board::data[2] && CONFIG_ESP_HOSTED_SDIO_PIN_D3 == Board::data[3]);

// Check the actual panel and polling APIs. No GPIO, power, I2C controller or
// panel is initialized, even if someone mistakenly calls app_main.
extern "C" void app_main() {
    auto volatile board = &FastBee::getCompiledBoardProfile;
    auto volatile defaults = &display_probe_defaults;
    (void)board; (void)defaults;
    auto volatile panel = &esp_lcd_new_panel_ek79007;
    auto volatile touch = &esp_lcd_touch_new_i2c_gt911;
    auto volatile poll = &esp_lcd_touch_read_data;
    auto volatile hosted = &esp_hosted_init;
    auto volatile ap = &esp_wifi_set_mode;
    (void)panel; (void)touch; (void)poll; (void)hosted; (void)ap;
#if PROBE_CAMERA_KIT
    auto volatile video = &esp_video_init;
    (void)video;
#endif
}
"""


def probe(kit, revision, work, tools):
    values, dependencies = settings(kit, revision)
    for folder in ("t", "tools", "main"):
        (work / folder).mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    (work / "sdkconfig.defaults").write_text("".join(f"CONFIG_{k}={v}\n" for k, v in values.items()))
    (work / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(COMPONENTS main)
project(display_probe)
""")
    src = work / "main"
    sku = 32511 if kit == "7b-c" else 32510
    (src / "CMakeLists.txt").write_text(
        'idf_component_register(SRCS "probe.cpp" "panel.c" "BoardProfile.cpp" INCLUDE_DIRS ".")\n'
        'target_compile_definitions(${COMPONENT_LIB} PRIVATE FASTBEE_ENABLE_CAMERA=0 '
        f'FASTBEE_PROBE_WAVESHARE_KIT={sku})\n')
    (src / "panel.c").write_text(PANEL)
    shutil.copyfile(entry.ROOT / "src/core/BoardProfile.cpp", src / "BoardProfile.cpp")
    (src / "idf_component.yml").write_text("dependencies:\n" + "".join(
        f'  espressif/{k}: "{v}"\n' for k, v in dependencies.items()))
    (src / "probe.cpp").write_text(f"#define PROBE_CAMERA_KIT {int(kit == '7b-c')}\n" + PROBE)
    for rel in ("core/BoardProfile.h", "core/ChipConfig.h", "camera/boards/WaveshareP4Touch7B.h"):
        (src / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(entry.ROOT / "include" / rel, src / rel)
        print(rel, entry.sha(src / rel), flush=True)
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1",
               IDF_COMPONENT_CACHE_PATH=str(entry.ROOT / "tmp/p4cache"))
    subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build", "-DPYTHON=" + str(tools["python"])],
                   cwd=work, env=env, check=True)
    lock = work / "dependencies.lock"
    check_dependencies(lock.read_text(encoding="utf-8"), dependencies)
    print(kit, revision, dependencies, "lock SHA256", entry.sha(lock), flush=True)
    lines = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
    camera_bsp.require_config(lines, {**values, **RESOLVED})
    print(kit, revision, "host sdkconfig", entry.sha(work / "sdkconfig"), flush=True)
    subprocess.run([tools["ninja"], "-C", "build", f"-j{min(8, job_limit() or 4)}", "display_probe.elf"],
                   cwd=work, env=env, check=True)
    elf = work / "build/display_probe.elf"
    print("esp32p4-F32R32", "waveshare-p4-touch-" + kit, revision,
          "probe ELF SHA256", entry.sha(elf), "hardware NOT_RUN")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", choices=("7b", "7b-c"))
    parser.add_argument("revision", choices=("1.3", "3.0"))
    args = parser.parse_args()
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    (entry.ROOT / "tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=entry.ROOT / "tmp", prefix="fastbee-7-") as folder:
        probe(args.kit, args.revision, Path(folder), tools)


if __name__ == "__main__":
    main()
