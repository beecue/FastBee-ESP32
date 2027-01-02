"""Compile-only ESP32-P4 dependency probe. No board defaults are approved for flashing."""
import argparse
import hashlib
import os
import re
import subprocess
import tempfile
from pathlib import Path

import camera_bsp
import entry
from build import _environment, job_limit


MODEL_PINS = {
    "espressif/esp-dl": ("3.3.14", "3608ac32875cb7fa93805fba2372619bde3d8a02cee47c622cf5e91a1308fe92"),
    "espressif/pedestrian_detect": ("0.3.3", "6afb7d8f06ec7ec94e2ee2ae1cff737be517e9ebbc6035a38e6e9783bafd4910"),
}
MODEL_SETTINGS = ("FLASH_PEDESTRIAN_DETECT_PICO_S8_V1", "PEDESTRIAN_DETECT_PICO_S8_V1",
                  "PEDESTRIAN_DETECT_MODEL_IN_FLASH_RODATA")
P4_MODEL_SHA256 = "0bc5326cab0f004c9525a2e3e83899b3e7a68796debb2d21c13935329b8006cc"
MODEL_PROBE = """#include "sdkconfig.h"
#define FASTBEE_ENABLE_CAMERA_PERSON 1
#include "camera/p4/PersonDetector.h"

// Standalone translation unit. No hardware admission, callbacks or inference at boot.
extern "C" bool fastbee_pedestrian_probe(uint8_t* sample, bool& occupied, bool (*healthy)()) {
    PedestrianDetect model;
    return healthy && FastBee::Camera::P4::inferPedestrian(model, sample, occupied, healthy);
}
"""


def check_model(lock, config):
    for component, (version, digest) in MODEL_PINS.items():
        package = lock["dependencies"][component]
        if package["version"] != version or package["component_hash"] != digest:
            raise ValueError("Unexpected model component " + component)
    camera_bsp.require_config(config, {k: "y" for k in MODEL_SETTINGS})


def check_model_link(symbols, models, segments):
    if (not re.search(r"(?m)^[\da-fA-F]+ T fastbee_pedestrian_probe$", symbols) or
            not re.search(r"(?m)^[\da-fA-F]+ [TtW] PedestrianDetect::\w+\(", symbols)):
        raise ValueError("Pedestrian adapter missing from ELF")
    blobs = [p for p in models.rglob("*.espdl")
             if re.fullmatch(r"(?:pedestrian_detect_)?pico_s8_v1\.espdl", p.name, re.I)]
    if len(blobs) != 1:
        raise ValueError("Missing or ambiguous pedestrian model")
    blob = blobs[0].read_bytes()
    if not blob or not any(blob in segment for segment in segments):
        raise ValueError("PICO_S8_V1 missing from loadable ELF segments")
    return hashlib.sha256(blob).hexdigest()


def probe_source(board):
    prefix = "#define FASTBEE_PROBE_BOARD 1\n" if board else ""
    return prefix + """#include "camera/gb/Endpoint.h"
#include "camera/gb/EspDigestCrypto.h"
#include "peripherals/drivers/P4CameraDriver.h"
#include <esp_video_init.h>
#include <esp_hosted.h>
#include <esp_wifi.h>
#ifdef FASTBEE_PROBE_BOARD
#include "camera/boards/HiwonderP4C5Cam.h"
#include "camera/p4/CsiSource.h"
#endif

using namespace FastBee::Camera;
#ifdef FASTBEE_PROBE_BOARD
static bool csiProbe(P4::CsiSource<Boards::HiwonderP4C5Cam>& source) {
    const bool initialized = source.openSlot() && source.devicePath() != nullptr;
    return source.closeSlot() && initialized;
}
#endif
// Abstract contracts only. No invented pinout, admission limits or capability.
struct Board {
    virtual bool verified(uint64_t) const = 0;
    virtual bool tlsUsesPsram() const = 0;
    virtual bool admit(Stage, bool) const = 0;
    virtual Resources resources() const = 0;
    virtual Resources floor(Stage, bool) const = 0;
    virtual bool openSlot() = 0;
    virtual const char* devicePath() = 0;
    virtual bool packed420Verified() = 0;
    virtual bool rgb565LEVerified() = 0;
    virtual uint8_t* reserveCapture(size_t, size_t) = 0;
    virtual bool releaseCapture() = 0;
    virtual uint8_t* reserveEncoder(size_t, size_t) = 0;
    virtual bool closeSlot() = 0;
    virtual bool releaseEncoder() = 0;
};
struct Features { virtual bool shouldEnable(const char*) const = 0; };
#ifdef FASTBEE_PROBE_BOARD
using Service = CameraService<P4::CameraDriver<Board, P4::VideoCapture::Layout::RGB565LE>, Features>;
#else
using Service = CameraService<P4::CameraDriver<Board>, Features>;
#endif
using Terminal = Gb::Endpoint<Service>;

static bool endpointProbe(Terminal& terminal, uint32_t now, uint64_t network, bool authorized,
                          std::string_view password, uint32_t random, uint64_t pts) {
    Gb::EspDigestCrypto crypto;
    if (!terminal.start(now, network, 3600, 60, random)) return false;
    terminal.poll(now, network, authorized, password, random, crypto);
    const bool sent = terminal.pump(network, authorized, pts, [now] { return now; });
    terminal.stop(now, false);
    return sent;
}

// Retain real symbol references without executing the probe or opening hardware.
extern "C" void app_main() {
#ifdef FASTBEE_PROBE_BOARD
    auto volatile csi = &csiProbe;
    (void)csi;
#endif
    auto volatile endpoint = &endpointProbe;
    (void)endpoint;
    auto volatile video = &esp_video_init;
    auto volatile encoder = &esp_h264_enc_hw_new;
    auto volatile hosted = &esp_hosted_init;
    auto volatile wifi = &esp_wifi_init;
    (void)video;
    (void)encoder;
    (void)hosted;
    (void)wifi;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("companion", choices=["esp32c5", "esp32c6"])
    parser.add_argument("--person-link", action="store_true",
                        help="Also link the pinned pedestrian model and its isolated adapter")
    parser.add_argument("--bsp-root", type=Path, help="Audit the supplied P4C5 kit and probe its host settings")
    args = parser.parse_args()
    companion = args.companion
    if args.bsp_root and companion != "esp32c5":
        parser.error("The supplied P4C5 kit does not describe this companion")
    entry.require_lock()
    board_defaults = camera_bsp.probe_defaults(args.bsp_root) if args.bsp_root else ""
    if args.person_link:
        board_defaults += "\n" + "".join(f"CONFIG_{name}=y\n" for name in MODEL_SETTINGS)
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    root = entry.ROOT
    with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-p4-") as folder:
        work = Path(folder)
        print(work, flush=True)
        (work / "t").mkdir()
        (work / "sdkconfig.defaults").write_text(
            f"CONFIG_SLAVE_IDF_TARGET_{companion.upper()}=y\n"
            "CONFIG_ESP_VIDEO_ENABLE_HW_H264_VIDEO_DEVICE=y\n" + board_defaults)
        (work / "tools").mkdir()
        (work / "tools/espidf.constraints.v5.5.txt").write_bytes(tools["constraints"].read_bytes())
        src = work / "main"
        src.mkdir()
        (work / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(COMPONENTS main)
project(camera_probe)
""")
        (src / "CMakeLists.txt").write_text('idf_component_register(SRCS "probe.cpp" INCLUDE_DIRS ".")\n')
        (src / "idf_component.yml").write_text("""dependencies:
  espressif/esp_h264: "1.4.1"
  espressif/esp_video: "2.6.0"
  espressif/esp_hosted: "2.12.3"
  espressif/esp_wifi_remote: "1.4.2"
""")
        if args.person_link:
            (src / "person.cpp").write_text(MODEL_PROBE, encoding="utf-8")
            (src / "CMakeLists.txt").write_text(
                'idf_component_register(SRCS "probe.cpp" "person.cpp" INCLUDE_DIRS ".")\n'
                'target_link_options(${COMPONENT_LIB} INTERFACE -Wl,-u,fastbee_pedestrian_probe)\n')
            with (src / "idf_component.yml").open("a", encoding="utf-8") as manifest:
                for name, (version, _) in MODEL_PINS.items():
                    manifest.write(f'  {name}: "{version}"\n')
        base = root / "include"
        headers = sorted((base / "camera").rglob("*.h"))
        headers.extend(base / "core" / name for name in
                       ("CameraService.h", "FeatureInstanceRegistry.h", "MemoryBudget.h", "BoardProfile.h",
                        "ChipConfig.h"))
        headers.append(base / "peripherals/drivers/P4CameraDriver.h")
        fingerprints = {}
        for header in headers:
            relative = header.relative_to(base)
            content = header.read_bytes()
            fingerprints[header] = hashlib.sha256(content).hexdigest()
            print(relative.as_posix(), fingerprints[header], flush=True)
            dest = src / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(content)
        (src / "probe.cpp").write_text(probe_source(bool(args.bsp_root)), encoding="utf-8")
        env = _environment(tools, work, "esp32p4")
        # esp_wifi_remote selects Kconfig.idf_v5.5.in via the IDF export variable.
        env["ESP_IDF_VERSION"] = "5.5"
        env["IDF_COMPONENT_CACHE_PATH"] = str(root / "tmp/p4cache")
        env["IDF_COMPONENT_MANAGER"] = "1"
        subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build",
                        "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
        print((work / "dependencies.lock").read_text(), flush=True)
        config = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
        if args.person_link:
            import yaml
            check_model(yaml.safe_load((work / "dependencies.lock").read_text()), config)
        if args.bsp_root:
            camera_bsp.validate_probe(config)
            print("P4C5 host config verified, hardware NOT_RUN", flush=True)
        for expected in ['CONFIG_IDF_TARGET="esp32p4"',
                         f'CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET="{companion}"',
                         'CONFIG_ESP_WIFI_REMOTE_LIBRARY_HOSTED=y',
                         'CONFIG_ESP_VIDEO_ENABLE_HW_H264_VIDEO_DEVICE=y']:
            if expected not in config:
                raise RuntimeError("Missing " + expected)
            print(expected, flush=True)
        subprocess.run([tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "camera_probe.elf"],
                       cwd=work, env=env, check=True)
        for header, digest in fingerprints.items():
            if entry.sha(header) != digest or entry.sha(src / header.relative_to(base)) != digest:
                raise ValueError("Camera probe input changed: " + header.name)
        elf = work / "build/camera_probe.elf"
        if args.person_link:
            from elftools.elf.elffile import ELFFile
            nm = tools["compiler_bin"] / ("riscv32-esp-elf-nm.exe" if os.name == "nt" else "riscv32-esp-elf-nm")
            symbols = subprocess.check_output([nm, "--defined-only", "-C", elf], env=env, encoding="utf-8")
            models = work / "managed_components/espressif__pedestrian_detect/models/p4"
            with elf.open("rb") as stream:
                segments = (s.data() for s in ELFFile(stream).iter_segments() if s["p_type"] == "PT_LOAD")
                embedded = check_model_link(symbols, models, segments)
                if embedded != P4_MODEL_SHA256:
                    raise ValueError("Unexpected P4 pedestrian model digest")
                print("Embedded PICO_S8_V1 SHA256", embedded)
            print("Pedestrian adapter and PICO_S8_V1 linked. Inference NOT_RUN", flush=True)
        print("ELF SHA256", entry.sha(elf))


if __name__ == "__main__":
    main()
