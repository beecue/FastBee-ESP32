"""Exercise the maintenance CLI in a disposable repository, never in the live build."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("pwsh"), "PowerShell 7 required")
class BuildStorageTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-storage-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(("GIT_", "FASTBEE_FIRMWARE_LOCK_"))}
        self.git("init", "-q")
        self.put(self.root / "platformio.ini", "[env:esp32-F8R0]\n[env:esp32s3-F8R0]\n")
        (self.root / "scripts").mkdir()
        for name in ("maintain-build-storage.ps1", "firmware-build-lock.ps1"):
            shutil.copyfile(ROOT / "scripts" / name, self.root / "scripts" / name)
        self.art = self.root / "artifacts"
        self.cache = self.art / "c6-r13-capacity-20261006-r1/build-cache"
        self.put(self.cache / "config", '{"prefix_len":2}')

    def git(self, *args):
        subprocess.run(["git", *args], check=True, cwd=self.root, env=self.env, capture_output=True)

    def cli(self, *args, fail=False):
        p = subprocess.run(["pwsh", "-NoProfile", "-File", "scripts/maintain-build-storage.ps1", *args],
                           cwd=self.root, env=self.env, capture_output=True, timeout=60)
        self.assertEqual(p.returncode != 0, fail, p.stderr.decode(errors="replace"))

    @staticmethod
    def put(path, text="cache"):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    @staticmethod
    def age(folder):
        then = time.time() - 60 * 86400
        for p in [folder, *folder.rglob("*")]:
            os.utime(p, (then, then))

    def test_receipt_and_hash_gate_before_delete(self):
        r4 = self.art / "system-plan-r4-build-cache-preserved-20261001"
        directory = r4 / "esp32-F4R0"
        obj = self.put(directory / "src/a.cpp.o")
        changed = self.put(directory / "src/changed.cpp.o", "changed")
        elf = self.put(directory / "firmware.elf")
        sha = hashlib.sha256(b"cache").hexdigest()
        self.put(r4 / "esp32-F4R0-manifest.json", json.dumps([
            {"path": name, "sha256": sha} for name in
            ("src/a.cpp.o", "src/changed.cpp.o", "firmware.elf", "../outside.o")]))
        self.put(r4 / "report.json", json.dumps([dict(environment=directory.name,
                 preservedPath=str(directory), source=str(self.root / "absent"), status="VERIFIED_RELOCATED")]))
        self.age(r4)
        self.cli("-HistoryOnly")
        self.assertTrue(obj.is_file())
        self.assertFalse((self.art / "storage-maintenance").exists())
        self.cli("-HistoryOnly", "-Apply")
        self.assertFalse(obj.exists())
        self.assertTrue(changed.exists() and elf.exists())
        self.cli("-HistoryOnly", "-Apply")
        archives = list((self.art / "storage-maintenance").glob("*.zip"))
        self.assertEqual(len(archives), 1)
        with zipfile.ZipFile(archives[0]) as archive:
            self.assertEqual(archive.namelist(), ["src/a.cpp.o"])
            self.assertEqual(archive.read("src/a.cpp.o"), b"cache")

    def test_stages_and_cache_allowlist(self):
        stage = self.root / ".pio/fs-staging"
        old = self.put(stage / "esp32-F4R0-20260101-123456/www/index.html.gz")
        custom = self.put(stage / "run-1234567890123/www/index.html.gz")
        self.put(custom.parents[1] / "config/network.json", "unrecognized")
        self.age(stage)
        recent = self.put(stage / "run-1234567890124/www/index.html.gz")
        old_index = self.put(self.cache / "AB" / ("ab" * 16))
        invalid = self.put(self.cache / "AB" / ("cd" * 16))
        self.age(self.cache)
        new_index = self.put(self.cache / ".sconsign311.dblite")
        other = self.put(self.art / "other/build/.sconsign311.dblite")
        self.age(other.parent)
        self.cli("-Apply")
        self.assertFalse(old.exists() or old_index.exists())
        for keep in custom, recent, invalid, new_index, other:
            self.assertTrue(keep.exists(), keep)

    def test_retired_library_needs_matching_active_copy_and_retired_environment(self):
        deps = self.root / ".pio/libdeps"
        old = self.put(deps / "esp32-F8R4/common/src/driver.cpp", "same")
        active = self.put(deps / "esp32-F8R0/common/src/driver.cpp", "same")
        changed = self.put(deps / "esp32-F8R4/patched/src/driver.cpp", "local")
        self.put(deps / "esp32-F8R0/patched/src/driver.cpp", "stock")
        self.age(deps)
        self.put(self.root / "platformio.ini", "[env:esp32-F8R0]\n[env:esp32-F8R4]\n")
        self.cli("-Apply")
        self.assertTrue(old.exists())
        self.put(self.root / "platformio.ini", "[env:esp32-F8R0]\n")
        self.cli("-Apply")
        self.assertFalse(old.exists())
        self.assertEqual("same", active.read_text())
        self.assertEqual("local", changed.read_text())

    def test_tracked_file_rejected(self):
        tracked = self.put(self.cache / ".sconsign311.dblite")
        self.age(self.cache)
        self.git("add", "-f", str(tracked))
        self.cli("-Apply", "-HistoryOnly", fail=True)
        self.assertTrue(tracked.exists())

    def test_link_not_followed(self):
        outside = self.put(self.root / "outside" / ("ab" * 16))
        self.age(outside.parent)
        link = self.cache / "ab"
        if os.name == "nt":
            subprocess.run(["pwsh", "-NoProfile", "-Command",
                            "New-Item -Type Junction -Path $env:TEST_LINK -Target $env:TEST_SOURCE | Out-Null"],
                           check=True, env=dict(self.env, TEST_LINK=str(link), TEST_SOURCE=str(outside.parent)))
            self.addCleanup(link.rmdir)
        else:
            link.symlink_to(outside.parent, target_is_directory=True)
        self.cli("-Apply", "-HistoryOnly")
        self.assertTrue(outside.is_file())
