"""Compile and link P4 Arduino Wi-Fi with the vetted host inputs. ELF only."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import camera_bsp
import entry
from build import _environment, job_limit


ARDUINO = {
    "ARDUINO_VARIANT": '"fastbee_p4c5"',
    "ARDUINO_SELECTIVE_COMPILATION": "y",
    "AUTOSTART_ARDUINO": "n",
    "FREERTOS_HZ": "1000",
    "ESPTOOLPY_FLASHMODE_DIO": "y",
    "ESPTOOLPY_FLASHFREQ_80M": "y",
    "ESPTOOLPY_FLASHSIZE_16MB": "y",
    "SPIRAM": "y",
    "SPIRAM_SPEED_200M": "y",
    "SLAVE_IDF_TARGET_ESP32C5": "y",
    "ESP_VIDEO_ENABLE_HW_H264_VIDEO_DEVICE": "y",
}
LIBRARIES = {"WiFi", "Network", "NetworkClientSecure", "FS", "SPI", "Wire"}


def variant():
    # The stock P4 variant overrides sdkconfig and forces a different reset
    # GPIO in esp32-hal-hosted.c. Delegate the entire SDIO tuple to Kconfig.
    pins = {name: "PIN_" + name for name in camera_bsp.PINS}
    pins["RESET"] = "GPIO_RESET_SLAVE"
    result = '#pragma once\n#include "sdkconfig.h"\n#include "../esp32p4/pins_arduino.h"\n'
    result += '#ifndef BOARD_HAS_SDIO_ESP_HOSTED\n#error "Review Arduino hosted pin selection"\n#endif\n'
    for name, config in pins.items():
        result += (f"#undef BOARD_SDIO_ESP_HOSTED_{name}\n"
                   f"#define BOARD_SDIO_ESP_HOSTED_{name} CONFIG_ESP_HOSTED_SDIO_{config}\n")
    return result


def arduino_settings(kconfig, board=ARDUINO):
    options = set(re.findall(r"^config ARDUINO_SELECTIVE_(\w+)", kconfig, re.M))
    if not LIBRARIES <= options or "COMPILATION" not in options:
        raise ValueError("Arduino library selection changed")
    config = dict(board)
    for name in sorted(options - {"COMPILATION"}):
        config["ARDUINO_SELECTIVE_" + name] = "y" if name in LIBRARIES else "n"
    return "".join(f"CONFIG_{name}={value}\n" for name, value in config.items())


def stage_arduino(source, dest, variant_name="fastbee_p4c5"):
    # Only the selected component's sources, no installed package edits.
    # Keep Arduino's version and tick checks and its original CMakeLists.
    dest.mkdir(parents=True)
    for file in ("CMakeLists.txt", "Kconfig.projbuild"):
        shutil.copyfile(source / file, dest / file)
    for folder in ["cores/esp32", "variants/esp32p4", *[f"libraries/{lib}/src" for lib in sorted(LIBRARIES)]]:
        shutil.copytree(source / folder, dest / folder)
    if not re.fullmatch(r"fastbee_[a-z0-9_]+", variant_name):
        raise ValueError("Invalid P4 Arduino variant")
    board = dest / "variants" / variant_name
    board.mkdir()
    (board / "pins_arduino.h").write_text(variant(), encoding="utf-8")
    # This is the selective component, not an installation of all Arduino
    # optional libraries. Use the same remote stack as the P4 video probe.
    (dest / "idf_component.yml").write_text("""dependencies:
  espressif/esp_hosted:
    version: "2.12.3"
    require: public
  espressif/esp_wifi_remote:
    version: "1.4.2"
    require: public
""", encoding="utf-8")


SOURCE = """#include <Arduino.h>
#include <WiFi.h>
#include <esp_video_init.h>
#include <esp_hosted.h>
#include "camera/boards/HiwonderP4C5Cam.h"
using Board = FastBee::Camera::Boards::HiwonderP4C5Cam;
static_assert(BOARD_SDIO_ESP_HOSTED_RESET == Board::slaveReset);
static_assert(BOARD_SDIO_ESP_HOSTED_CMD == Board::cmd && BOARD_SDIO_ESP_HOSTED_CLK == Board::clk);
static_assert(BOARD_SDIO_ESP_HOSTED_D0 == Board::data[0] && BOARD_SDIO_ESP_HOSTED_D1 == Board::data[1]);
static_assert(BOARD_SDIO_ESP_HOSTED_D2 == Board::data[2] && BOARD_SDIO_ESP_HOSTED_D3 == Board::data[3]);
static bool connectProbe() { return WiFi.mode(WIFI_STA); }
extern "C" void app_main() {
    auto volatile wifi = &connectProbe;
    auto volatile profile = &FastBee::getCompiledBoardProfile;
    auto volatile camera = &esp_video_init;
    auto volatile fw = &esp_hosted_get_coprocessor_fwversion;
    (void)wifi; (void)profile; (void)camera; (void)fw;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    defaults = camera_bsp.probe_defaults(args.root)
    with tempfile.TemporaryDirectory(dir=entry.ROOT / "tmp", prefix="fastbee-a-") as folder:
        work = Path(folder)
        (work / "t").mkdir()
        (work / "tools").mkdir()
        shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
        component = work / "components/framework-arduinoespressif32"
        stage_arduino(tools["arduino"], component)
        defaults += arduino_settings((component / "Kconfig.projbuild").read_text(encoding="utf-8"))
        (work / "sdkconfig.defaults").write_text(defaults, encoding="utf-8")
        (work / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Main must inherit the same remote Wi-Fi include set as the application.
# Explicit REQUIRES on main disables IDF's automatic component dependencies.
project(p4_arduino)
""", encoding="utf-8")
        src = work / "main"
        src.mkdir()
        (src / "main.cpp").write_text(SOURCE, encoding="utf-8")
        shutil.copyfile(entry.ROOT / "src/core/BoardProfile.cpp", src / "BoardProfile.cpp")
        for header in ("camera/Slot.h", "camera/boards/HiwonderP4C5Cam.h",
                       "core/BoardProfile.h", "core/ChipConfig.h"):
            (src / header).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(entry.ROOT / "include" / header, src / header)
        (src / "CMakeLists.txt").write_text("""idf_component_register(
    SRCS "main.cpp" "BoardProfile.cpp" INCLUDE_DIRS ".")
target_compile_definitions(${COMPONENT_LIB} PRIVATE FASTBEE_BOARD_HIWONDER_P4C5_CAM=1 FASTBEE_ENABLE_CAMERA=0)
""", encoding="utf-8")
        (src / "idf_component.yml").write_text("""dependencies:
  espressif/esp_h264: "1.4.1"
  espressif/esp_video: "2.6.0"
""", encoding="utf-8")
        lock = entry.HERE / "p4-arduino.lock"
        shutil.copyfile(lock, work / "dependencies.lock")
        env = _environment(tools, work, "esp32p4")
        env["IDF_COMPONENT_CHECK_NEW_VERSION"] = "0"
        env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1",
                   IDF_COMPONENT_CACHE_PATH=str(entry.ROOT / "tmp/p4cache"))
        subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build",
                        "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
        lines = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
        if (work / "dependencies.lock").read_text(encoding="utf-8") != lock.read_text(encoding="utf-8"):
            raise ValueError("Resolved P4 dependencies changed")
        camera_bsp.validate_probe(lines)
        camera_bsp.require_config(lines, {**ARDUINO, "ESP_WIFI_REMOTE_ENABLED": "y",
                                         **{"ARDUINO_SELECTIVE_" + k: "y" for k in LIBRARIES}})
        print("Host settings checked; dependency lock SHA256", entry.sha(work / "dependencies.lock"), flush=True)
        subprocess.run([tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "p4_arduino.elf"],
                       cwd=work, env=env, check=True)
        print("P4 Arduino probe ELF SHA256", entry.sha(work / "build/p4_arduino.elf"))
        print("Application NOT_BUILT; hardware NOT_RUN; deployment disabled")


if __name__ == "__main__":
    main()
