"""Compare actual U8g2 output before and after compacting the installed WQY faces."""
from itertools import zip_longest
import hashlib
import os
from pathlib import Path
import runpy
from unittest import mock
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HARNESS = Path(__file__).with_name("cpp") / "compact_wqy_harness.c"
SUPPORT = ("u8g2_setup.c", "u8g2_hvline.c", "u8g2_intersection.c", "u8g2_ll_hvline.c",
           "u8g2_kerning.c", "u8x8_8x8.c")
WQY = ("wqy12_t_gb2312a", "wqy15_t_gb2312a", "wqy12_t_gb2312")


def clib_path():
    reference = os.environ.get("FASTBEE_U8G2_REFERENCE")
    if reference:
        base = Path(reference).resolve()
        candidates = (base, base / "clib", base / "src/clib")
    else:
        candidates = sorted((ROOT / ".pio/libdeps").glob("*/U8g2/src/clib"))
    for directory in candidates:
        if all((directory / name).is_file() for name in ("u8g2.h", "u8g2_font.c", "u8g2_fonts.c", *SUPPORT)):
            return directory
    if reference:
        raise FileNotFoundError(f"Incomplete FASTBEE_U8G2_REFERENCE at {reference}")
    raise unittest.SkipTest("Install U8g2 2.36.18 or set FASTBEE_U8G2_REFERENCE")


def selected_fonts(source, compact):
    # Compile only the needed definitions. Keep the upstream C literals intact,
    # including their implicit terminators and the original section attributes.
    source = source.replace(b"\r\n", b"\n")
    parts = [b'#include "u8g2.h"']
    if compact:
        include = b'#include "fastbee_wqy_data.inc"'
        if include not in source:
            raise AssertionError("Missing compact font include")
        parts.append(include)
    for name in (("5x7_tf",) if compact else ("5x7_tf", *WQY)):
        start = source.index(b"const uint8_t u8g2_font_" + name.encode("ascii") + b"[")
        end = source.index(b'";\n', start) + 2
        parts.append(source[start:end])
    # Check in this translation unit so sizeof sees the array definition.
    parts.append(b"int font_sizes_match(void) { return 1")
    for name in WQY:
        face = b"u8g2_font_" + name.encode("ascii")
        parts.append(b" && u8g2_GetFontSize(" + face + b") == sizeof(" + face + b")")
    parts.append(b"; }")
    return b"\n".join(parts) + b"\n"


class CompactWqyTests(unittest.TestCase):
    def test_shared_directory_matches_only_the_three_four_mib_profiles(self):
        codec = runpy.run_path(str(ROOT / "scripts/compact_wqy.py"))
        self.assertEqual(codec["SHARED_TARGETS"], {"esp32-F4R0", "esp32c3-F4R0", "esp32c6-F4R0"})
        self.assertLess(codec["SHARED_TARGETS"], codec["TARGETS"])
        malformed = [bytearray() for _ in range(256)]
        with self.assertRaisesRegex(ValueError, "shared index layout"):
            codec["_shared_index"](malformed)

    def test_hook_is_limited_to_pinned_library_and_eight_capacity_profiles(self):
        hook = runpy.run_path(str(ROOT / "scripts/apply-libdeps-patches.py"))["apply_to_wqy_library"]
        with tempfile.TemporaryDirectory(prefix="fastbee-wqy-hook-") as folder:
            lib = Path(folder)
            (lib / "library.properties").write_text("version=2.36.19\n", encoding="utf-8")
            for excluded in ("esp32s3-F16R8", "esp32s3-F16R0", "esp32p4-F16R32",
                             "esp32p4-F32R32", "native", "custom-F4R0"):
                self.assertFalse(hook(lib, ROOT, excluded))
            for target in ("esp32-F4R0", "esp32-F8R0", "esp32-F8R8", "esp32c3-F4R0",
                           "esp32c6-F4R0", "esp32c6-F8R0", "esp32s3-F8R0", "esp32s3-F8R8"):
                with self.assertRaisesRegex(RuntimeError, "U8g2 2.36.18"):
                    hook(lib, ROOT, target)

    def test_all_glyphs_match_original_metrics_and_rasters(self):
        clib = clib_path()
        compiler = shutil.which("gcc")
        if compiler is None and os.name == "nt":
            compiler = next((f"{drive}:/msys64/ucrt64/bin/gcc.exe" for drive in "CD"
                             if Path(f"{drive}:/msys64/ucrt64/bin/gcc.exe").is_file()), None)
        if compiler is None:
            self.skipTest("Requires host GCC")
        patch = runpy.run_path(str(ROOT / "scripts/compact_wqy.py"))
        decoder, fonts = patch["restore_original"](clib)

        with tempfile.TemporaryDirectory(prefix="fastbee-wqy-") as temporary:
            lib = Path(temporary)
            (lib / "library.properties").write_text("version=2.36.18\n", encoding="utf-8")
            hook = runpy.run_path(str(ROOT / "scripts/apply-libdeps-patches.py"))["apply_to_wqy_library"]
            directory = lib / "src/clib"
            directory.mkdir(parents=True)
            (directory / "u8g2_font.c").write_bytes(decoder)
            (directory / "u8g2_fonts.c").write_bytes(fonts)
            env = os.environ.copy()
            env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH", "")

            def render(stem, source, compact):
                (directory / "selected.c").write_bytes(selected_fonts(source, compact))
                exe = directory / (stem + ".exe" if os.name == "nt" else stem)
                command = [compiler, "-std=c11", "-O2", "-DU8G2_USE_LARGE_FONTS", "-ffunction-sections",
                           "-fdata-sections", "-Wl,--gc-sections", f"-I{clib}", str(HARNESS),
                           "u8g2_font.c", "selected.c", *[str(clib / unit) for unit in SUPPORT], "-o", str(exe)]
                for args in (command, [str(exe)]):
                    result = subprocess.run(args, cwd=directory, env=env, capture_output=True, timeout=60)
                    self.assertEqual(result.returncode, 0, f"{stem}: {result.stderr[-4096:].decode(errors='replace')}")
                return result.stdout.splitlines()

            original = render("original", fonts, False)
            self.assertTrue(patch["apply"](directory))
            self.assertFalse(patch["apply"](directory))
            self.assertEqual(patch["restore_original"](directory), (decoder, fonts))
            # A failed second output must roll the first change back.
            data = directory / "fastbee_wqy_data.inc"
            include = directory / "fastbee_wqy_decode.inc"
            previous = data.read_bytes()
            data.write_bytes(b"stale")
            include.write_bytes(b"stale")
            replace = os.replace

            def fail_second(src, dest):
                if Path(dest) == include:
                    raise OSError("injected")
                replace(src, dest)

            with mock.patch.object(os, "replace", side_effect=fail_second):
                with self.assertRaisesRegex(OSError, "injected"):
                    patch["apply"](directory)
            self.assertEqual(data.read_bytes(), b"stale")
            self.assertTrue(patch["apply"](directory))
            self.assertEqual(data.read_bytes(), previous)
            compact = render("compact", (directory / "u8g2_fonts.c").read_bytes(), True)
            # One diagnostic per codepoint, containing the advance and frame
            # digest for each paint mode. Report just the first differing pair.
            self.assertGreaterEqual(len(original), 4041 * 2 + 7539 + 191)
            for before, after in zip_longest(original, compact):
                self.assertEqual(before, after)
            src = directory / "u8g2_font.c"
            faces = directory / "u8g2_fonts.c"

            def snapshot():
                return {path: hashlib.sha256(path.read_bytes()).hexdigest()
                        for path in (src, faces, include, data)}

            legacy = snapshot()
            self.assertEqual(legacy[include], "22375af90c761e40372f48e624ebf85c61a77dafd777a136ac397e526a560980")
            self.assertEqual(legacy[data], patch["DATA_SHA256"])

            # Even a last-file failure cannot leave a mixed-format cache.
            def fail_last(src_file, dest):
                if Path(dest) == faces:
                    raise OSError("injected switch")
                replace(src_file, dest)

            with mock.patch.object(os, "replace", side_effect=fail_last):
                with self.assertRaisesRegex(OSError, "injected switch"):
                    patch["apply"](directory, shared=True)
            self.assertEqual(snapshot(), legacy)
            self.assertTrue(hook(lib, ROOT, "esp32-F4R0"))
            for target in ("esp32-F4R0", "esp32c3-F4R0", "esp32c6-F4R0"):
                self.assertFalse(hook(lib, ROOT, target))
            shared = snapshot()
            self.assertEqual(shared[data], patch["SHARED_SHA256"])
            self.assertTrue(all(shared[path] != legacy[path] for path in legacy))
            for declaration in (b"fb_wqy_keys[2872]", b"wqy12_t_gb2312a[47809]", b"wqy15_t_gb2312a[61002]"):
                self.assertEqual(data.read_bytes().count(declaration), 1)
            self.assertEqual(patch["restore_original"](directory), (decoder, fonts))
            paired = render("shared", faces.read_bytes(), True)
            for before, after in zip_longest(original, paired):
                self.assertEqual(before, after)
            self.assertTrue(hook(lib, ROOT, "esp32s3-F8R8"))
            self.assertEqual(snapshot(), legacy)
            self.assertFalse(hook(lib, ROOT, "esp32c6-F8R0"))
            self.assertEqual(patch["restore_original"](directory), (decoder, fonts))
            src.write_bytes(decoder + b"/* upstream change */")
            with self.assertRaisesRegex(ValueError, "Unexpected U8g2"):
                patch["apply"](directory)
            self.assertEqual(src.read_bytes(), decoder + b"/* upstream change */")


if __name__ == "__main__":
    unittest.main()
