"""Host-only regression for the P4 camera driver and its inference task."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / "test/unit/cpp"


class CameraTrioDriver(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(prefix="fastbee-trio-", dir=scratch)
        cls.addClassCleanup(folder.cleanup)
        work = Path(folder.name)
        # Stub only platform dependencies. Compile the actual capture, sampling,
        # task, driver and encoder implementations, including both new guards.
        for name in ("Arduino.h", "esp_timer.h", "esp_heap_caps.h", "soc/soc_caps.h",
                     "sys/ioctl.h", "esp_video_ioctl.h", "esp_h264_enc_single_hw.h",
                     "freertos/FreeRTOS.h", "freertos/task.h", "camera/gb/EspDigestCrypto.h",
                     "camera/p4/CsiSource.h", "core/CameraRuntime.h", "core/CameraService.h",
                     "core/CameraSettingsStore.h", "systems/ConfigTransaction.h"):
            path = work / name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.touch()

        # Reuse the existing fake V4L2 device and hardware codec. These two
        # fixture expectations vary with the trial bitrate and frame clock.
        io = (CPP / "camera_capture.cpp").read_text(encoding="utf-8")
        io = io[:io.index('#include "camera/p4/H264Encoder.h"')]
        for old, new in (("cfg->rc.bitrate == 1000000", "cfg->rc.bitrate == 240000"),
                         ("in->pts == 6000", "in->pts == expectedPts")):
            if io.count(old) != 1:
                raise ValueError("Update the V4L2 fixture adapter")
            io = io.replace(old, new)
        (work / "fake_capture.h").write_text(io, encoding="utf-8")

        service = (ROOT / "include/core/CameraService.h").read_text(encoding="utf-8")
        slot = (ROOT / "include/camera/Slot.h").read_text(encoding="utf-8")
        declarations = service[service.index("struct Resources {"):service.index("struct FrameStep {")]
        declarations += slot[slot.index("struct ChannelStatus {"):slot.index("struct SlotOwner {")]
        (work / "camera_contracts.h").write_text(declarations, encoding="utf-8")
        cls.program = work / "trio.exe"
        subprocess.run(["g++", "-std=c++17", "-pthread", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-DESP_PLATFORM=1", "-DFASTBEE_ENABLE_CAMERA=1", "-DFASTBEE_ENABLE_CAMERA_PERSON=1",
                        "-DFASTBEE_HIWONDER_CAMERA_TRIAL=1", "-I", str(work), "-I", str(ROOT / "include"),
                        str(CPP / "camera_trio_driver.cpp"), "-o", str(cls.program)], check=True, timeout=90)

    def scenario(self, name):
        subprocess.run([str(self.program), name], check=True, timeout=30)

    def test_all_start_stop_orders_share_one_capture(self):
        self.scenario("orders")

    def test_loading_and_inference_keep_latest_only(self):
        self.scenario("latest")

    def test_late_result_does_not_discard_newer_sample(self):
        self.scenario("timeout")

    def test_stop_during_inference_and_reentry(self):
        self.scenario("rejoin")

    def test_failed_admission_and_start_leave_other_consumers_running(self):
        self.scenario("failure")

    def test_presence_period_survives_only_transient_release(self):
        self.scenario("period")

    def test_board_and_entropy_gates(self):
        self.scenario("entropy")

    def test_capture_and_encoder_failures_are_distinct(self):
        self.scenario("io")

    def test_in_place_packing_matches_independent_full_frame(self):
        self.scenario("packed")


if __name__ == "__main__":
    unittest.main()
