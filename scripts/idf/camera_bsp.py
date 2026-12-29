"""Audit the supplied P4C5 host examples without executing or copying vendor code."""
import argparse
import hashlib
import json
from pathlib import Path
import re


# Only the reviewed common subset of the two vendor sdkconfigs may enter the
# probe. In particular, never copy networking defaults, secrets or partitions.
PINS = dict(CMD=19, CLK=18, D0=14, D1=15, D2=16, D3=17)
SHARED = {
    "ESP_HOSTED_CP_TARGET_ESP32C5": "y",
    "ESP_HOSTED_P4_DEV_BOARD_NONE": "y",
    "ESP_HOSTED_SDIO_HOST_INTERFACE": "y",
    "ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH": "y",
    "ESP_HOSTED_SDIO_SLOT_1": "y",
    "ESP_HOSTED_SDIO_4_BIT_BUS": "y",
    "ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ": "40000",
    "ESP_HOSTED_SDIO_GPIO_RESET_SLAVE": "50",
    "ESP_HOSTED_SDIO_RESET_DELAY_MS": "700",
    "ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE": "y",
    "CAMERA_GC2145": "y",
    "CAMERA_GC2145_AUTO_DETECT_MIPI_INTERFACE_SENSOR": "y",
    "CAMERA_GC2145_MIPI_RGB565_640X480_15FPS": "y",
    "CAMERA_GC2145_MIPI_DATA_SHORT_SWAPPED": "y",
    "CAMERA_GC2145_WRITE_REGS_DELAY_ENABLE": "y",
    "CAMERA_GC2145_WRITE_REGS_DELAY_US": "500",
}
for signal, pin in PINS.items():
    suffix = "_4BIT_BUS" if signal in ("D1", "D2", "D3") else ""
    SHARED[f"ESP_HOSTED_PRIV_SDIO_PIN_{signal}{suffix}_SLOT_1"] = str(pin)

# Derived Kconfig symbols must be verified after resolution, never forced.
RESOLVED = {
    "IDF_TARGET": '"esp32p4"',
    "SLAVE_IDF_TARGET_ESP32C5": "y",
    "ESP_HOSTED_IDF_SLAVE_TARGET": '"esp32c5"',
    "ESP_WIFI_REMOTE_LIBRARY_HOSTED": "y",
    "ESP_HOSTED_SDIO_SLOT": "1",
    "ESP_HOSTED_SDIO_BUS_WIDTH": "4",
    "ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE": "50",
    **{"ESP_HOSTED_SDIO_PIN_" + k: str(v) for k, v in PINS.items()},
}
VENDOR = {
    "ESPTOOLPY_FLASHSIZE": '"16MB"',
    "SPIRAM_MODE_HEX": "y",
    "SPIRAM_SPEED": "200",
    "CAMERA_GC2145_MIPI_DEFAULT_FMT_RGB565_800X600_30FPS": "y",
    "EXAMPLE_MIPI_CSI_SCCB_I2C_PORT": "0",
    "EXAMPLE_MIPI_CSI_SCCB_I2C_FREQ": "100000",
    "EXAMPLE_MIPI_CSI_SCCB_I2C_SCL_PIN": "29",
    "EXAMPLE_MIPI_CSI_SCCB_I2C_SDA_PIN": "28",
}
PROBE = {
    "CAMERA_GC2145_MIPI_DEFAULT_FMT_RGB565_640X480_15FPS": "y",
    "ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE": "n",
}
VERSIONS = {
    "idf": "6.1.0", "esp_hosted": "2.12.3", "esp_wifi_remote": "1.6.4",
    "esp_video": "2.0.1", "esp_cam_sensor": "2.0.1", "esp_h264": "1.0.4",
}


def require_config(lines, expected):
    found = {}
    for line in lines:
        match = re.fullmatch(r"CONFIG_(\w+)=(.*)|# CONFIG_(\w+) is not set", line)
        if not match:
            continue
        key = match[1] or match[3]
        if key not in expected:
            continue
        if key in found:
            raise ValueError("Duplicate CONFIG_" + key)
        found[key] = match[2] if match[1] else "n"
    for key, value in expected.items():
        if found.get(key) != value:
            raise ValueError("Missing or mismatched CONFIG_" + key)


def validate_probe(lines):
    require_config(lines, {**SHARED, **RESOLVED, **PROBE})


def check_lock(text):
    # Match only package-level versions in the supplied lockfile format.
    packages = {}
    for block in re.split(r"(?m)^  (?=\S)", text):
        name = block.partition(":")[0].removeprefix("espressif/")
        if name in VERSIONS:
            if name in packages or re.findall(r"(?m)^    version: (\S+)$", block) != [VERSIONS[name]]:
                raise ValueError("Unreviewed host dependency " + name)
            packages[name] = VERSIONS[name]
    if packages != VERSIONS or re.findall(r"(?m)^target: (\S+)$", text) != ["esp32p4"]:
        raise ValueError("Incomplete or incompatible P4 host lock")


def audit(root):
    examples = root / "3.使用教程" / "ESP-IDF例程"
    evidence = {}

    def read(path):
        if not path.resolve().is_relative_to(examples.resolve()) or not path.is_file():
            raise ValueError("Missing or external BSP input " + path.name)
        if not 0 < path.stat().st_size <= 512 * 1024:
            raise ValueError("Invalid BSP input size " + path.name)
        raw = path.read_bytes()
        evidence[path.relative_to(examples).as_posix()] = hashlib.sha256(raw).hexdigest()
        return raw

    for file in ("CMakeLists.txt", "example_init_video.c", "include/example_video_common.h"):
        read(examples / "components/example_video_common" / file)
    for mode, offset in (("AP", "0x010000"), ("STA", "0x020000")):
        project = examples / ("Image_transmission_function_" + mode)
        for file in ("CMakeLists.txt", "main/CMakeLists.txt", "main/app_main.c",
                     "main/camera_service.c", "main/network_service.c", "main/idf_component.yml"):
            read(project / file)
        require_config(read(project / "sdkconfig").decode().splitlines(),
                       {**SHARED, **RESOLVED, **VENDOR})
        check_lock(read(project / "dependencies.lock").decode().replace("\r\n", "\n"))
        table = read(project / "partitions.csv").decode()
        if not re.search(r"(?m)^factory,\s*app,\s*factory,\s*" + offset + r",\s*8000K,", table):
            raise ValueError("Unreviewed partition layout " + mode)
    return {"vendorHost": VERSIONS, "sdkconfig": {**SHARED, **RESOLVED, **VENDOR},
            "probeOverrides": PROBE, "inputSha256": evidence,
            "companionFirmware": "UNKNOWN", "recovery": "UNVERIFIED",
            "hardware": "NOT_RUN", "releaseApproved": False}


def probe_defaults(root):
    audit(root)
    return "".join(f"CONFIG_{k}={v}\n" for k, v in {**SHARED, **PROBE}.items())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    try:
        print(json.dumps(audit(parser.parse_args().root), indent=2, sort_keys=True))
    except (OSError, UnicodeError):
        parser.error("BSP input could not be read")
    except ValueError as error:
        parser.error(str(error))
