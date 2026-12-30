"""Compile the exact r8 and candidate preview headers against the same host fixture."""

import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


PATCH = Path(__file__).resolve().parents[2]
BASE = os.environ.get("FASTBEE_PREVIEW_R8_REFERENCE")
R8_HEADER = "30f19b7eeabbaffaa9a968e9585408ea6b3f744f6d49a1768a4d7f116dbc150d"


class LocalPreviewRefresh(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        variants = [("candidate", PATCH)]
        if BASE:
            header = Path(BASE) / "include/camera/LocalPreview.h"
            if hashlib.sha256(header.read_bytes()).hexdigest() != R8_HEADER:
                raise ValueError("Unexpected frozen LocalPreview.h")
            variants.append(("r8", Path(BASE)))
        temp = tempfile.TemporaryDirectory(prefix="fastbee-preview-", dir=PATCH)
        cls.addClassCleanup(temp.cleanup)
        work = Path(temp.name)
        (work / "esp_timer.h").touch()
        (work / "esp_heap_caps.h").touch()
        driver = Path(__file__).with_name("cpp") / "local_preview_refresh.cpp"
        cls.binaries = {}
        for variant, root in variants:
            output = work / (variant + ".exe")
            subprocess.run(["g++", "-std=c++17", "-pthread", "-O1", "-Wall", "-Wextra", "-Werror",
                            "-DESP_PLATFORM=1", "-DFASTBEE_HIWONDER_CAMERA_TRIAL=1",
                            "-I", str(work), "-I", str(root / "include"), str(driver), "-o", str(output)],
                           cwd=work, check=True, timeout=75)
            cls.binaries[variant] = output

    def scenario(self, name, variant="candidate"):
        exe = self.binaries[variant]
        return subprocess.run([str(exe), name], cwd=exe.parent, check=True, timeout=10,
                              stdout=subprocess.PIPE, text=True).stdout.strip()

    def test_slow_poll_starves_frozen_queue_but_not_candidate(self):
        if BASE:
            self.assertEqual(self.scenario("slow", "r8"), "0/6")
        self.assertEqual(self.scenario("slow"), "6/6")

    def test_refresh_cadence_and_rgb565_projection(self):
        self.scenario("cadence")

    def test_borrowed_frame_remains_immutable_through_reentry(self):
        self.scenario("loan")

    def test_expired_frame_or_lease_cannot_be_revived(self):
        self.scenario("expiry")

    def test_budget_and_allocation_retry(self):
        self.scenario("pressure")

    def test_clear_during_offer_discards_orphan_frame(self):
        self.scenario("epoch")

    def test_last_reader_recycles_only_in_current_lease_with_headroom(self):
        self.scenario("recycle")

    def test_slow_reader_returns_empty_storage_until_lease_expires(self):
        self.scenario("slow-reader")

    def test_new_lease_inherits_only_unexpired_allocation_backoff(self):
        self.scenario("lease-backoff")


if __name__ == "__main__":
    unittest.main()
