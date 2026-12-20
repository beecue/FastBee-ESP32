"""Offline checks for 08g. Never acquire a build lock, invoke an SDK or access a device."""

import gzip
import hashlib
import importlib
import io
import json
import os
from contextlib import redirect_stderr
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
IDF = ROOT / "scripts" / "idf"
TARGETS = ("esp32-F4R0", "esp32c3-F4R0", "esp32s3-F16R0", "esp32c6-F8R0",
           "esp32-F8R0", "esp32-F8R8", "esp32c6-F4R0", "esp32s3-F8R0", "esp32s3-F8R8", "esp32s3-F16R8")
MODES = ("build", "compare")


class OptionalIdfBuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Load the same top-level modules as the script entry. Keep imports local
        # to this suite, including on a host without the optional IDF packages.
        imports = patch.dict(sys.modules, {"elftools": None, "littlefs": None})
        imports.start()
        cls.addClassCleanup(imports.stop)
        for script in IDF.glob("*.py"):
            sys.modules.pop(script.stem, None)
        sys.path.insert(0, str(IDF))
        cls.addClassCleanup(sys.path.remove, str(IDF))
        cls.entry = importlib.import_module("entry")
        cls.build = importlib.import_module("build")
        cls.elf = importlib.import_module("compare_elf")
        cls.images = importlib.import_module("compare_images")
        cls.sdk = importlib.import_module("compare_sdk")
        cls.compare = importlib.import_module("compare")

    def test_baseline_isolates_factory_inputs(self):
        baseline = importlib.import_module("baseline")
        ctx = {"pio": ROOT / "tmp/p", "run": ROOT / "tmp/log",
               "tools": {"core": ROOT, "pio_python": Path(sys.executable)}}
        overrides = {"FASTBEE_DATA_SOURCE_DIR": "elsewhere", "FASTBEE_FS_STAGE_DIR": "other",
                     "FASTBEE_WEB_CAPABILITY_INPUT": "other", "FASTBEE_FIRMWARE_LOCK_ROOT": str(ROOT)}
        with patch.dict(os.environ, overrides):
            env = baseline._environment(ctx)
        self.assertEqual(env["FASTBEE_DATA_SOURCE_DIR"], str(ctx["pio"] / "data"))
        self.assertEqual(env["FASTBEE_FIRMWARE_LOCK_ROOT"], str(ROOT))
        self.assertNotIn("FASTBEE_FS_STAGE_DIR", env)
        self.assertNotIn("FASTBEE_WEB_CAPABILITY_INPUT", env)

    def test_isolated_build_job_limit(self):
        baseline = importlib.import_module("baseline")
        ctx = {"pio": ROOT / "tmp/p", "run": ROOT / "tmp/log",
               "tools": {"core": ROOT, "pio_python": Path(sys.executable)}}
        with patch.dict(os.environ, {"PATH": os.environ["PATH"]}, clear=True):
            self.assertIsNone(self.build.job_limit())
            self.assertNotIn("PLATFORMIO_RUN_JOBS", baseline._environment(ctx))
            os.environ.update(PLATFORMIO_RUN_JOBS="4", PLATFORMIO_BUILD_FLAGS="-DBAD")
            env = baseline._environment(ctx)
            self.assertEqual(self.build.job_limit(), 4)
            self.assertEqual(env["PLATFORMIO_RUN_JOBS"], "4")
            self.assertNotIn("PLATFORMIO_BUILD_FLAGS", env)
            for value in ("", "0", "-2", " 2", "2.5", "4;set(X)", "4\n", "１", "9999999999"):
                with self.subTest(value=value), self.assertRaisesRegex(ValueError, "PLATFORMIO_RUN_JOBS"):
                    os.environ["PLATFORMIO_RUN_JOBS"] = value
                    baseline._environment(ctx)

    def test_optional_npm_entries_and_default_matrix(self):
        scripts = json.loads((ROOT / "package.json").read_text(encoding="utf-8"))["scripts"]
        for mode in MODES:
            self.assertEqual(scripts[f"{mode}:idf"], f"node scripts/optional-idf.js {mode}")
        self.assertEqual("node scripts/run-firmware-tests.js", scripts["test:firmware"])
        standalone = re.compile(r"(?:build|compare|prepare):idf|optional-idf\.js|scripts[/\\]idf[/\\]")
        for name, command in scripts.items():
            if not name.endswith(":idf"):
                self.assertNotRegex(command, standalone, name)
        for filename in (".github/workflows/ci.yml", "scripts/test-all.ps1", "scripts/deploy.ps1",
                         "scripts/build-all-artifacts.ps1", "scripts/run-firmware-tests.js"):
            self.assertNotRegex((ROOT / filename).read_text(encoding="utf-8"), standalone, filename)
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        self.assertRegex(ini, r"(?m)^default_envs\s*=\s*esp32-F4R0\s*$")
        official = re.findall(r"(?m)^\[env:(esp32[\w-]*)\]", ini)
        self.assertEqual(10, len(set(official)))
        self.assertCountEqual(TARGETS, official)

    def test_no_historical_runtime_dependency(self):
        forbidden = re.compile(
            r"artifacts/idf-eval/\d{8}|fastbee-(?:x14|c0-resume)\b|"
            r"(?:[A-Z]:/|/Users/|/home/)[\w.-]+/|202612(?:14|15)-(?:resume|final|live)",
            re.IGNORECASE,
        )
        paths = [ROOT / "scripts" / "optional-idf.js"]
        paths.extend(p for p in IDF.rglob("*") if p.is_file() and p.suffix in {
            ".py", ".in", ".cmake", ".txt", ".json", ".yaml", ".yml", ".lock", ".ps1",
        })
        for path in paths:
            with self.subTest(path=path.name):
                text = path.read_text(encoding="utf-8").replace("\\", "/")
                self.assertNotRegex(text, forbidden)
        self.assertFalse(list(IDF.rglob("*.cpp")), "C0 must reuse the application sources")

    def test_pio_target_settings_reuse_current_partitions_and_capabilities(self):
        resolver = """
const {resolveBuildFlagsFromIni} = require('./scripts/web-profile');
const ini = require('node:fs').readFileSync('platformio.ini', 'utf8');
const matrix = process.argv.slice(1).map(env => resolveBuildFlagsFromIni(ini, env).buildFlags);
process.stdout.write(JSON.stringify(matrix));
"""
        result = subprocess.run(["node", "-e", resolver, *TARGETS], cwd=ROOT, check=True,
                                capture_output=True, text=True, encoding="utf-8", timeout=20)
        expected = dict(zip(TARGETS, json.loads(result.stdout)))
        for target in TARGETS:
            with self.subTest(target=target):
                flags, partition = self.build._settings(ROOT, target)
                mib = target.split("-F")[1].split("R")[0]
                self.assertEqual(ROOT / f"partitions/{mib}MB.csv", partition)
                self.assertEqual({x for x in expected[target] if x.startswith(("-D", "-U"))},
                                 {x for x in flags if x.startswith(("-D", "-U"))})
                self.assertIn(f"-DFASTBEE_USE_PSRAM={int(target.endswith('R8'))}", flags)
                self.assertEqual("-DBOARD_HAS_PSRAM" in flags, target.endswith("R8"))
                self.assertIn("-UASYNCWEBSERVER_REGEX", flags)
                self.assertIn("-flto=2", flags)
                self.assertNotIn("-Wl,--wrap=dns_clear_cache", flags)

    def test_node_dispatch_rejects_invalid_input_before_lock_and_propagates_failure(self):
        harness = r"""
const assert = require('node:assert/strict');
const path = require('node:path');
const targets = JSON.parse(process.argv[1]);
const calls = [];
let lockExit = null;
let missingPython = false;
const runner = require('./scripts/firmware-build-lock-runner.js');
runner.runNodeScriptUnderFirmwareLock = options => {
  calls.push(['lock', options.environment, options.scriptArguments]);
  return lockExit;
};
const python = path.resolve('tmp', 'unused python.exe');
process.env.FASTBEE_IDF_PYTHON = python;
require('node:child_process').spawnSync = (exe, args, options) => {
  assert.equal(exe, python);
  assert.equal(path.resolve(options.cwd), process.cwd());
  assert.ok(!options.shell);
  assert.equal(options.env.PYTHONPATH, '');
  assert.equal(options.env.PYTHONHOME, '');
  if (missingPython) return {error: new Error('ENOENT')};
  calls.push(['spawn', args]);
  return {status: 31};
};
const {main} = require('./scripts/optional-idf.js');
for (const mode of ['build', 'compare']) {
  for (const invalid of ['native', 'esp32-F4R8', 'common', '../esp32-F4R0', 'esp32-F4R0;exit']) {
    assert.throws(() => main([mode, invalid]), /Unsupported IDF target/);
  }
  assert.throws(() => main([mode]));
  assert.throws(() => main([mode, targets[0], '--upload']));
  assert.deepEqual(calls, []);
  for (const target of targets) {
    const args = [mode, target];
    lockExit = 17;
    assert.equal(main(args), 17);
    assert.deepEqual(calls.splice(0), [['lock', target, args]]);
    lockExit = null;
    assert.equal(main(args), 31);
    assert.deepEqual(calls.splice(0), [
      ['lock', target, args],
      ['spawn', ['-B', '-u', path.resolve('scripts/idf/entry.py'), mode, target]]
    ]);
  }
}
assert.throws(() => main(['upload', targets[0]]));
assert.deepEqual(calls, []);
assert.throws(() => main(['prepare', targets[0]]));
assert.deepEqual(calls, []);
missingPython = true;
assert.throws(() => main(['build', targets[0]]), /IDF Python unavailable/);
assert.deepEqual(calls, [['lock', targets[0], ['build', targets[0]]]]);
"""
        result = subprocess.run(["node", "-e", harness, json.dumps(TARGETS)], cwd=ROOT,
                                capture_output=True, text=True, encoding="utf-8", timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_python_dispatch_and_nonzero_errors(self):
        self.assertCountEqual(self.entry.TARGETS, TARGETS)
        with patch.object(self.entry, "run") as run, redirect_stderr(io.StringIO()):
            for args in ([], ["build"], ["compare", "native"], ["upload", TARGETS[0]],
                         ["build", TARGETS[0], "--upload"]):
                self.assertNotEqual(0, self.entry.main(args))
            run.assert_not_called()
        for mode in MODES:
            for target in TARGETS:
                with self.subTest(mode=mode, target=target), patch.object(self.entry, "run") as run:
                    run.return_value = None
                    self.assertEqual(0, self.entry.main([mode, target]))
                    run.assert_called_once_with(mode, target)
            for error in (RuntimeError("missing dependency"), ValueError("source mismatch"),
                          ValueError("artifact mismatch")):
                with self.subTest(mode=mode, error=error), patch.object(self.entry, "run", side_effect=error):
                    with redirect_stderr(io.StringIO()):
                        self.assertNotEqual(0, self.entry.main([mode, TARGETS[0]]))

    def test_missing_dependencies_never_fall_back_to_an_existing_sdk(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-tools-") as temp:
            with patch.dict(os.environ, {"PLATFORMIO_CORE_DIR": temp}):
                for target in TARGETS:
                    with self.subTest(target=target), self.assertRaisesRegex(RuntimeError, "missing dependency idf"):
                        self.entry.find_tools(target)
            with self.assertRaisesRegex(FileNotFoundError, "missing component"):
                self.build.verify_components(Path(temp))

    def test_source_inputs_are_compared_in_both_directions(self):
        frozen = {"src/main.cpp": "a" * 64, "platformio.ini": "b" * 64}
        self.entry.validate_inputs(frozen, dict(reversed(list(frozen.items()))))
        for candidate in ({"src/main.cpp": "a" * 64}, dict(frozen, extra="c" * 64),
                          {**frozen, "platformio.ini": "f" * 64}):
            with self.subTest(candidate=candidate), self.assertRaisesRegex(ValueError, "source mismatch"):
                self.entry.validate_inputs(frozen, candidate)
        with self.assertRaisesRegex(ValueError, "source mismatch"):
            self.compare.compare({"source": "a" * 64, "env": TARGETS[0]}, {"source": "b" * 64})

    def test_compare_rejects_wrong_target_stale_inputs_and_nonrepeatable_rebuild(self):
        ctx = {"source": "a" * 64, "env": TARGETS[0]}
        digest = {key: "b" * 64 for key in self.build.IMAGES}
        initial = dict(target=TARGETS[0], source=ctx["source"], changed=[], commands=[{"rc": 0}],
                       exit=0, build_sha256=digest, incremental_sha256=digest, cold=True,
                       boardProfile=self.build.board_profile(TARGETS[0]))
        missing = {key: value for key, value in digest.items() if key != "bootloader.bin"}
        for change in ({"target": TARGETS[1]}, {"changed": ["src/main.cpp"]}, {"exit": 1}, {"cold": False},
                       {"build_sha256": missing, "incremental_sha256": missing},
                       {"boardProfile": self.build.board_profile(TARGETS[1])},
                       {"incremental_sha256": {"firmware.bin": "c" * 64}}, {"commands": [{"rc": 1}]}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "inconsistent IDF build"):
                self.compare.compare(ctx, {**initial, **change})

    def test_source_filter_excludes_unbuilt_units_and_rejects_stale_objects(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-sources-") as temp:
            project = Path(temp)
            objects, deps, arduino = project / "obj", project / "deps", project / "arduino"
            (project / "include").mkdir()
            (deps / "ArduinoJson/src").mkdir(parents=True)

            def create(path):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()

            create(project / "src/main.cpp")
            create(project / "src/network/disabled.cpp")
            create(objects / "src/main.cpp.o")
            create(deps / "AsyncTCP/src/AsyncTCP.cpp")
            create(objects / "libabc/AsyncTCP/AsyncTCP.cpp.o")
            for lib in ("WiFi", "FS", "ESPmDNS", "LittleFS", "NetworkClientSecure", "Wire"):
                create(arduino / "libraries" / lib / "src/lib.cpp")
                create(objects / "lib123" / lib / "lib.cpp.o")
            args = (project, objects, deps, arduino)
            business, third, _, _ = self.build._sources(*args)
            self.assertEqual([project / "src/main.cpp"], business)
            self.assertEqual([deps / "AsyncTCP/src/AsyncTCP.cpp"], third)
            create(objects / "src/stale.cpp.o")
            with self.assertRaises(FileNotFoundError):
                self.build._sources(*args)

    def test_compiler_uses_final_macro_and_lto_options(self):
        expected = {"FASTBEE_ENABLE_MQTT": "1", "ARDUINO_USB_CDC_ON_BOOT": "0",
                    "NDEBUG": "1", "F_CPU": "160000000L"}
        command = (r'"C:\Espressif Tools\bin\g++.exe" -I"D:\PIO libs\include" '
                   r'-DARDUINO_BOARD=\"ESP32C6_DEV\" -DFASTBEE_ENABLE_MQTT=0 '
                   '-U FASTBEE_ENABLE_MQTT -DFASTBEE_ENABLE_MQTT=1 -DNDEBUG '
                   '-D ARDUINO_USB_CDC_ON_BOOT=0 -DF_CPU=160000000L '
                   '-DASYNCWEBSERVER_REGEX -UASYNCWEBSERVER_REGEX -fno-lto -flto=2 -std=gnu++20 -fexceptions')
        check = self.compare.check_options
        for unit in ("main.cpp", "AsyncTCP/src/AsyncTCP.cpp", "WiFi/src/WiFi.cpp"):
            check(command, unit, expected)
            for change in ("-UFASTBEE_ENABLE_MQTT", "-DFASTBEE_ENABLE_MQTT=0", "-DFASTBEE_ENABLE_MQTT=",
                           "-DFASTBEE_EXTRA=0", "-DASYNCWEBSERVER_REGEX", "-U NDEBUG", "-DF_CPU=1"):
                with self.subTest(unit=unit, change=change), self.assertRaisesRegex(ValueError, "definitions"):
                    check(command + " " + change, unit, expected)
            for change in ("-fno-lto", "-flto", "-flto=20"):
                with self.subTest(unit=unit, change=change), self.assertRaisesRegex(ValueError, "LTO"):
                    check(command + " " + change, unit, expected)
            for change in ("-std=gnu++17", "-fno-exceptions"):
                with self.subTest(change=change), self.assertRaisesRegex(ValueError, "GNU"):
                    check(command + " " + change, unit, expected)
        link = ("LINK_FLAGS = -Wl,--wrap=dns_clear_cache -flto=2 "
                "-fuse-linker-plugin -Werror=lto-type-mismatch")
        check(link, "firmware.elf")
        for change in ("-fno-lto", "-fno-use-linker-plugin", "-Wno-error=lto-type-mismatch"):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "LTO"):
                check(link + " " + change, "firmware.elf")

    def test_generated_sdk_rejects_reduced_or_asymmetric_tls(self):
        settings = ("AUTOSTART_ARDUINO 1", "FREERTOS_HZ 1000", "MBEDTLS_SSL_MAX_CONTENT_LEN 16384",
                    "COMPILER_CXX_EXCEPTIONS 1", "ESP_TASK_WDT_EN 1",
                    "ESPTOOLPY_FLASHMODE_DIO 1", "ESPTOOLPY_FLASHSIZE_4MB 1")
        header = "".join("#define CONFIG_" + key + "\n" for key in settings)
        with patch.object(self.build, "_read", return_value=header) as read:
            self.build._check_sdk(None, "DIO", "4MB")
            for changed in (header.replace("16384", "4096"),
                            header + "#define CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN 1\n"):
                read.return_value = changed
                with self.assertRaises(ValueError):
                    self.build._check_sdk(None, "DIO", "4MB")

    def test_loop_override_and_async_default_are_separate_from_arduino_macro(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8-sig")
        stack = "#define CONFIG_ASYNC_TCP_STACK_SIZE 8192 * 2\n"
        check = self.compare.source_stack_sizes
        self.assertEqual(check(main, stack, {"ARDUINO_LOOP_STACK_SIZE": "12288"}),
                         {"loopBytes": 24576, "asyncTCPBytes": 16384})
        for source, tcp, flags in (("", stack, {}), (main, stack.replace("8192", "4096"), {}),
                                   (main, stack, {"CONFIG_ASYNC_TCP_STACK_SIZE": "8192"})):
            with self.assertRaisesRegex(ValueError, "stack size"):
                check(source, tcp, flags)

    def test_sdk_comparison_limits_accepted_deltas_to_explicit_board_choices(self):
        for target in TARGETS:
            chip = target.split("-")[0]
            dual = chip in ("esp32", "esp32s3")
            profile = self.build.board_profile(target)

            def settings(stock):
                mhz = 40 if chip == "esp32" and not stock else 80
                mode = "DIO" if chip == "esp32" else "QIO"
                size = (16 if chip == "esp32s3" else 4) if stock else profile["flashMiB"]
                idle = (1024 if stock else 1536) if dual else 2304
                values = {
                    "IDF_TARGET": f'"{chip}"', "BOOTLOADER_APP_ROLLBACK_ENABLE": "1",
                    "BOOTLOADER_OFFSET_IN_FLASH": "0x1000" if chip == "esp32" else "0x0",
                    "PARTITION_TABLE_OFFSET": "0x8000", "PARTITION_TABLE_CUSTOM": "1",
                    "PARTITION_TABLE_FILENAME": '"partitions.csv"', "PARTITION_TABLE_MD5": "1",
                    "ESPTOOLPY_FLASHMODE": '"dio"', f"ESPTOOLPY_FLASHMODE_{mode}": "1",
                    "ESPTOOLPY_FLASHFREQ": f'"{mhz}m"', f"ESPTOOLPY_FLASHFREQ_{mhz}M": "1",
                    "ESPTOOLPY_FLASHSIZE": f'"{size}MB"', f"ESPTOOLPY_FLASHSIZE_{size}MB": "1",
                    "FREERTOS_IDLE_TASK_STACKSIZE": str(idle),
                    "ESP_IPC_TASK_STACK_SIZE": "1536" if dual and not stock else "1024",
                    "IPC_TASK_STACK_SIZE": "CONFIG_ESP_IPC_TASK_STACK_SIZE",
                    "ARDUINO_RUNNING_CORE": "1" if dual else "0",
                    "COMPILER_OPTIMIZATION_SIZE": "1", "ESP_DEFAULT_CPU_FREQ_MHZ": "240" if chip == "esp32s3" else "160",
                }
                if dual:
                    values.update({"SPIRAM": "1", "SPIRAM_SPEED": str(mhz), f"SPIRAM_SPEED_{mhz}M": "1"})
                    if target == "esp32s3-F16R8":
                        values.update(SPIRAM_MODE_OCT="1", TINYUSB_ENABLED="1", TINYUSB_CDC_ENABLED="1")
                    else:
                        values["SPIRAM_MODE_QUAD"] = "1"
                    if chip == "esp32" and stock:
                        values["SPIRAM_OCCUPY_HSPI_HOST"] = "1"
                return {"CONFIG_" + k: v for k, v in values.items()}

            pio, idf = settings(True), settings(False)

            def check(app, boot):
                return self.sdk.verify_sdk(target, profile, pio, app, boot, self.compare.diff(pio, app))

            self.assertEqual(check(idf, idf)["runtime"], "NOT_RUN")
            with self.subTest(target=target, key="unexpected IPC budget"), self.assertRaises(ValueError):
                check({**idf, "CONFIG_ESP_IPC_TASK_STACK_SIZE": "1024" if dual else "1536"}, idf)
            for key in ("ESPTOOLPY_FLASHFREQ", "ESPTOOLPY_FLASHMODE", "ESPTOOLPY_FLASHSIZE",
                        "BOOTLOADER_APP_ROLLBACK_ENABLE", "PARTITION_TABLE_OFFSET"):
                with self.subTest(target=target, key=key), self.assertRaises(ValueError):
                    check(idf, {**idf, "CONFIG_" + key: "0"})
            for key in ("FREERTOS_IDLE_TASK_STACKSIZE", "ESP_IPC_TASK_STACK_SIZE", "SPIRAM_SPEED",
                        "ESP_WIFI_RX_BA_WIN", "LWIP_TCP_WND_DEFAULT", "MBEDTLS_SSL_MAX_CONTENT_LEN",
                        "ESP_DEFAULT_CPU_FREQ_MHZ", "SPIRAM_MODE_OCT", "COMPILER_OPTIMIZATION_SIZE"):
                with self.subTest(target=target, key=key), self.assertRaises(ValueError):
                    check({**idf, "CONFIG_" + key: "0"}, idf)
            wrong_mode = "QIO" if chip == "esp32" else "DIO"
            with self.assertRaisesRegex(ValueError, "Ambiguous"):
                check(idf, {**idf, "CONFIG_ESPTOOLPY_FLASHMODE_" + wrong_mode: "1"})

    def test_artifact_digest_rejects_equal_size_corruption_and_missing_file(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-verify-") as temp:
            directory = Path(temp)
            app = directory / "firmware.bin"
            app.write_bytes(b"abcd")
            hashes = {app.name: hashlib.sha256(app.read_bytes()).hexdigest()}
            self.entry.verify_files(directory, hashes)
            nested = directory / "nested"
            nested.mkdir()
            with self.assertRaisesRegex(ValueError, "artifact mismatch"):
                self.entry.verify_files(nested, {"../firmware.bin": hashes[app.name]})
            app.write_bytes(b"abce")
            with self.assertRaisesRegex(ValueError, "artifact mismatch"):
                self.entry.verify_files(directory, hashes)
            app.unlink()
            with self.assertRaisesRegex(ValueError, "artifact mismatch"):
                self.entry.verify_files(directory, hashes)

    def test_archive_records_real_idf_component_and_native_usb_linkage(self):
        pio = "/libFrameworkArduino.a(main.cpp.o)"
        idf = "/libframework-arduinoespressif32.a(main.cpp.obj)\n/libmain.a(main.cpp.obj)"
        check = self.compare.check_framework_linkage
        check(pio, idf)
        for maps in ((pio, pio), (idf, idf), (pio, "/libmain.a(main.cpp.obj)")):
            with self.assertRaisesRegex(ValueError, "framework"):
                check(*maps)
        for label, link in (("pio", pio), ("idf", idf)):
            usb = link.replace("main.cpp.", "USBCDC.cpp.")
            members = {"libarduino_tinyusb.a": ["usbd.c.obj", "cdc_device.c.obj"]}
            self.compare.check_native_usb(label, usb, members)
            with self.assertRaises(ValueError):
                self.compare.check_native_usb(label, link, members)
            with self.assertRaises(ValueError):
                self.compare.check_native_usb(label, usb, {"libarduino_tinyusb.a": ["usbd.c.obj"]})

    def test_factory_ota_initial_sector_crc_fallback_and_padding(self):
        pio = bytearray(b"\xff" * 8192)
        pio[:4] = b"\x01\0\0\0"
        pio[28:32] = bytes.fromhex("9a984347")
        pio[4096:4100] = bytes(4)
        idf = b"\xff" * 8192
        for label, blob, seq in (("pio", pio, 1), ("idf", idf, None)):
            for slots in (1, 2):
                result = self.images.factory_ota(blob, label, slots)
                self.assertEqual(result["sequence"], seq)
                self.assertEqual(result["expectedFirstSlot"], "app0")
                self.assertEqual(result["fieldSlot"], "NOT_RUN")
                self.assertEqual(result["initializeOnFirstBoot"], seq is None)
                for index in (0, 24, 28, 4096, 4096 + 28, 8191):
                    changed = bytearray(blob)
                    changed[index] ^= 1
                    with self.subTest(label=label, index=index), self.assertRaisesRegex(ValueError, "OTA"):
                        self.images.factory_ota(changed, label, slots)
                with self.assertRaises(ValueError):
                    self.images.factory_ota(blob[:4096], label, slots)
                with self.assertRaises(ValueError):
                    self.images.factory_ota(blob, "pio" if label == "idf" else "idf", slots)

    def test_candidate_factory_export_uses_checked_artifacts_and_preserves_baseline(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-merge-") as temp:
            run = Path(temp)
            base = run / "source"
            (base / "pio").mkdir(parents=True)
            (base / "idf").mkdir()
            offsets = {"bootloader.bin": 4, "partitions.bin": 12, "boot_app0.bin": 20,
                       "firmware.bin": 28, "littlefs.bin": 36}
            files = dict(zip(offsets, (b"boot", b"part", b"data", b"main", b"file")))
            expected = b"".join(b"\xff" * 4 + blob for blob in files.values())
            for key, payload in files.items():
                path = (base / ("pio" if key == "littlefs.bin" else "idf") /
                        ("ota_data_initial.bin" if key == "boot_app0.bin" else key))
                path.write_bytes(payload)
            fallback = base / "pio/factory-with-fs.bin"
            fallback.write_bytes(b"original")
            ctx = {"run": run, "build_run": base}
            candidate = {"mergedSHA256": hashlib.sha256(expected).hexdigest()}
            report = {"images": {"offsets": offsets, "capacity": len(expected), "idf": candidate}}
            export = self.images.write_candidate
            app = base / "idf/firmware.bin"
            app.write_bytes(b"fake")
            with self.assertRaisesRegex(ValueError, "inputs changed"):
                export(ctx, report)
            app.write_bytes(b"main")
            export(ctx, report)
            self.assertEqual((run / candidate["file"]).read_bytes(), expected)
            with self.assertRaises(FileExistsError):
                export(ctx, report)
            self.assertEqual(fallback.read_bytes(), b"original")
            for bad in ({}, {**files, "firmware.bin": b""}, {**files, "partitions.bin": b"x" * 9},
                        {**files, "littlefs.bin": b"x"}):
                with self.assertRaises(ValueError):
                    self.images.factory_image(len(expected), offsets, bad)

    def test_partition_csv_and_ota_layout_independent_of_matching_toolchains(self):
        types = {"nvs": (1, 2), "otadata": (1, 0), "phy_init": (1, 1),
                 "app0": (0, 16), "app1": (0, 17), "spiffs": (1, 130)}
        for mib in (4, 8, 16):
            source = (ROOT / f"partitions/{mib}MB.csv").read_text(encoding="utf-8-sig")
            parts = {}
            for line in source.splitlines():
                if not line.strip() or line.startswith("#"):
                    continue
                name, _, _, offset, size, _ = [part.strip() for part in line.split(",")]
                kind, subtype = types[name]
                parts[name] = dict(type=kind, subtype=subtype, offset=int(offset, 0), size=int(size, 0))
            self.assertEqual(self.images.check_layout(parts, source, mib), 1 if mib == 4 else 2)
            for key in parts:
                changed = {**parts, key: {**parts[key], "offset": parts[key]["offset"] + 4096}}
                with self.subTest(mib=mib, key=key), self.assertRaises(ValueError):
                    self.images.check_layout(changed, source, mib)
            ota = "0xD000" if mib == 16 else "0xe000"
            self.assertIn(ota, source)
            parts["otadata"]["offset"] = 0xf000
            with self.assertRaises(ValueError):
                self.images.check_layout(parts, source.replace(ota, "0xf000"), mib)

    def test_partition_md5_offsets_overlap_and_flash_size(self):
        decode = self.images.decode_partitions

        def table(ota):
            rows = struct.pack("<HBBII16sI", 0x50aa, 1, 0, ota, 8192, b"otadata", 0)
            rows += struct.pack("<HBBII16sI", 0x50aa, 0, 16, 0x10000, 0x340000, b"app0", 0)
            options = {"usedforsecurity": False} if sys.version_info >= (3, 9) else {}
            digest = hashlib.md5(rows, **options).digest()
            return (rows + b"\xeb\xeb" + b"\xff" * 14 + digest).ljust(0xc00, b"\xff")

        for offset in (0xd000, 0xe000):
            self.assertEqual(offset, decode(table(offset), 4 << 20)["otadata"]["offset"])
        corrupt = bytearray(table(0xe000))
        corrupt[80] ^= 1
        for blob, mib in ((corrupt, 4), (table(0xf000), 4), (table(0xe000), 2), (b"", 4)):
            with self.assertRaises(ValueError):
                decode(blob, mib << 20)

    def test_all_flasher_sections_must_name_the_exact_partition_and_file(self):
        offsets = {"bootloader.bin": 0, "partitions.bin": 0x8000, "boot_app0.bin": 0xd000,
                   "firmware.bin": 0x10000, "littlefs.bin": 0xe10000}
        manifest = dict(appOffset="0x10000", filesystemOffset="0xe10000",
                        flashImages=[dict(file=k, offset=hex(v)) for k, v in offsets.items()])
        args = {"flash_files": {}}
        for role, file, offset in (("bootloader", "bootloader/bootloader.bin", "0x0"),
                                   ("partition-table", "partition_table/partition-table.bin", "0x8000"),
                                   ("otadata", "ota_data_initial.bin", "0xd000"),
                                   ("app", "firmware.bin", "0x10000")):
            args[role] = dict(file=file, offset=offset, encrypted="false")
            args["flash_files"][offset] = file
        check = self.images.check_flash_offsets
        check(manifest, args, offsets)
        for key, changed in (("otadata", {"offset": "0xe000"}), ("app", {"encrypted": "true"}),
                             ("flash_files", {"0xd000": "old/ota_data_initial.bin"}),
                             ("bootloader", {"file": "firmware.bin"})):
            with self.assertRaises(ValueError):
                check(manifest, {**args, key: {**args[key], **changed}}, offsets)
        with self.assertRaises(ValueError):
            check({**manifest, "flashImages": manifest["flashImages"][:-1]}, args, offsets)

    @staticmethod
    def image(chip=0, encoded=0x20, revision=(0, 0, 0xffff), efuse=(0, 99)):
        header = bytearray(224)
        header[:4] = bytes((0xe9, 1, 2, encoded))
        header[12] = chip
        struct.pack_into("<BHH", header, 14, *revision)
        header[23] = 1
        struct.pack_into("<I", header, 28, 180)
        header[32:36] = bytes.fromhex("3254cdab")
        header[176:208] = hashlib.sha256(b"expected ELF").digest()
        struct.pack_into("<HH", header, 208, *efuse)
        header[-1] = 0xef
        for byte in header[32:212]:
            header[-1] ^= byte
        return header + hashlib.sha256(header).digest()

    def test_image_header_frequency_chip_and_elf_binding(self):
        image = self.image()
        verify = self.images.image_header
        self.assertEqual("40", verify(image, "esp32", 4, image[176:208].hex())["frequencyMHz"])
        with self.assertRaisesRegex(ValueError, "ELF SHA-256"):
            verify(image, "esp32", 4, "a" * 64)
        for blob, chip, mib in ((image, "esp32c3", 4), (image, "esp32", 8), (image[:-1], "esp32", 4)):
            with self.assertRaises(ValueError):
                verify(blob, chip, mib)
        for offset in (1, 28, 100, 208, 223):
            body = image[:-32]
            body[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                verify(body + hashlib.sha256(body).digest(), "esp32", 4)

    @staticmethod
    def revision_sdk(chip, low, high, block):
        return {"CONFIG_IDF_TARGET": f'"{chip}"', "CONFIG_ESP_REV_MIN_FULL": str(low),
                "CONFIG_ESP_REV_MAX_FULL": str(high), f"CONFIG_{chip.upper()}_REV_MIN_FULL": str(low),
                f"CONFIG_{chip.upper()}_REV_MAX_FULL": str(high), "CONFIG_ESP_EFUSE_BLOCK_REV_MIN_FULL": "0",
                "CONFIG_ESP_EFUSE_BLOCK_REV_MAX_FULL": str(block)}

    def revision_headers(self, chip, number, revision, block):
        image = self.image(number, revision=revision, efuse=(0, block))
        return dict(app=self.images.image_header(image, chip, 4, image[176:208].hex()),
                    boot=self.images.image_header(image, chip, 4))

    def test_chip_revision_admission_uses_sdk_even_for_unrestricted_pio_headers(self):
        for chip, number, low, high, block in (("esp32", 0, 0, 399, 99), ("esp32c3", 5, 3, 199, 199),
                                                ("esp32s3", 9, 0, 99, 199), ("esp32c6", 13, 0, 99, 99)):
            settings = self.revision_sdk(chip, low, high, block)
            for label, revision in (("pio", (0, 0, 0xffff)), ("idf", (low, low, high))):
                with self.subTest(chip=chip, label=label):
                    pair = self.revision_headers(chip, number, revision, block)
                    result = self.images.check_revisions(label, chip, pair, settings,
                                                         settings if label == "idf" else None)
                    self.assertEqual(result["fieldCheck"], "NOT_RUN")
                    self.assertEqual(result["requiredChip"], dict(minFull=low, maxFull=high))
                    self.assertEqual(result["requiredEfuseBlock"],
                                     None if chip == "esp32" else dict(minFull=0, maxFull=block))
                    self.assertEqual(result["bootSdk"], result["appSdk"] if label == "idf" else None)

    def test_revision_rejects_rehashed_wrong_headers_and_wrong_sdk(self):
        check = self.images.check_revisions
        sdk = self.revision_sdk("esp32c3", 3, 199, 199)
        good = self.revision_headers("esp32c3", 5, (3, 3, 199), 199)
        for role in ("app", "boot"):
            for revision in ((0, 0, 0xffff), (0, 3, 199), (3, 0, 199), (3, 3, 65535), (3, 3, 2)):
                changed = self.revision_headers("esp32c3", 5, revision, 199)
                pair = {**good, role: changed[role]}
                with self.subTest(role=role, revision=revision):
                    with self.assertRaisesRegex(ValueError, role):
                        check("idf", "esp32c3", pair, sdk, sdk)
                    if revision != (0, 0, 0xffff):
                        with self.assertRaisesRegex(ValueError, role):
                            check("pio", "esp32c3", pair, sdk)
        for wrong in (dict(sdk, CONFIG_IDF_TARGET='"esp32"'), dict(sdk, CONFIG_ESP32C3_REV_MIN_FULL="0"),
                      dict(sdk, CONFIG_ESP_REV_MAX_FULL="65535"), self.revision_sdk("esp32c3", 0, 199, 199),
                      {k: v for k, v in sdk.items() if k != "CONFIG_ESP_REV_MIN_FULL"}, None):
            with self.assertRaises(ValueError):
                check("idf", "esp32c3", good, sdk, wrong)
        with self.assertRaisesRegex(ValueError, "eFuse"):
            check("idf", "esp32c3", self.revision_headers("esp32c3", 5, (3, 3, 199), 99), sdk, sdk)

    def test_boot_and_app_revision_ranges_are_checked_independently(self):
        check = self.images.check_revisions
        app = self.revision_sdk("esp32", 100, 399, 99)
        pair = self.revision_headers("esp32", 0, (1, 100, 399), 99)
        for high in (299, 99):
            boot = self.revision_sdk("esp32", 0, high, 99)
            pair["boot"] = self.revision_headers("esp32", 0, (0, 0, high), 99)["boot"]
            if high == 299:
                result = check("idf", "esp32", pair, app, boot)
                self.assertEqual(result["requiredChip"], dict(minFull=100, maxFull=299))
            else:
                with self.assertRaisesRegex(ValueError, "Disjoint"):
                    check("idf", "esp32", pair, app, boot)

    def test_idf_flash_settings_match_both_image_headers_and_write_options(self):
        def args(mode="dio", size="8MB", freq="80m"):
            return dict(flash_settings=dict(flash_mode=mode, flash_size=size, flash_freq=freq),
                        write_flash_args=["--flash_mode", mode, "--flash_size", size, "--flash_freq", freq])

        def check(opts, pair, mib, chip="esp32s3"):
            self.images.check_idf_flash_settings(opts, pair, mib, chip)

        typical = dict(mode="dio", frequencyMHz="80")
        headers = {"boot": typical, "app": typical}
        check(args(), headers, 8)
        for bad in (args(mode="qio"), args(size="4MB"), args(freq="40m"), args(freq="20m"),
                    dict(args(), write_flash_args=args(freq="40m")["write_flash_args"])):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check(bad, headers, 8)
        for key in headers:
            for changed in (dict(typical, mode="qio"), dict(typical, frequencyMHz="40")):
                with self.subTest(key=key, changed=changed), self.assertRaisesRegex(ValueError, key):
                    check(args(), {**headers, key: changed}, 8)
        classic = dict(mode="dio", frequencyMHz="40")
        check(args(freq="40m"), {"boot": classic, "app": classic}, 8, "esp32")
        with self.assertRaises(ValueError):
            check(args(), headers, 8, "esp32")
        # C6 uses the same encoded nibble for either clock. Both the SDK and
        # flasher settings must additionally prove selection of 80 MHz.
        c6 = self.images.image_header(self.image(13, 0x30), "esp32c6", 8)
        self.assertEqual(c6["frequencyMHz"], "40/80")
        check(args(), {"boot": c6, "app": c6}, 8, "esp32c6")
        with self.assertRaises(ValueError):
            check(args(freq="40m"), {"boot": c6, "app": c6}, 8, "esp32c6")
        with self.assertRaises(ValueError):
            self.images.image_header(self.image(13, 0x3f), "esp32c6", 8)

    def test_web_manifest_alone_cannot_hide_corrupt_gzip_or_stale_capabilities(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-web-") as temp:
            archive = Path(temp)
            web = archive / "www"
            web.mkdir()
            flags, _ = self.build._settings(ROOT, TARGETS[0])
            script = """
const {resolveWebBuildContext} = require('./scripts/web-profile');
process.stdout.write(JSON.stringify(resolveWebBuildContext(JSON.parse(process.argv[1]))));
"""
            context = json.dumps({"environment": TARGETS[0], "buildFlags": flags})
            result = subprocess.run(["node", "-e", script, context], cwd=ROOT, capture_output=True,
                                    check=True, text=True, encoding="utf-8", timeout=20)
            manifest = json.loads(result.stdout)
            manifest["resources"] = ["index.html"]
            (web / "web-resource-manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
            page = web / "index.html.gz"
            page.write_bytes(gzip.compress(b"<html></html>"))
            check = self.images.check_web
            files, _ = check(ROOT, archive, TARGETS[0], flags)
            self.assertEqual(files["www/index.html.gz"], page.read_bytes())
            with self.assertRaisesRegex(ValueError, "Web build mismatch"):
                check(ROOT, archive, TARGETS[0], [*flags, "-DFASTBEE_ENABLE_SCREEN_PANEL=1"])
            page.write_bytes(b"invalid gzip")
            with self.assertRaises(gzip.BadGzipFile):
                check(ROOT, archive, TARGETS[0], flags)

    def test_littlefs_mdns_override_only_applies_to_non_psram_factory_images(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-mdns-") as temp:
            root = Path(temp)
            config = root / "data/config"
            config.mkdir(parents=True)
            files = {"features.json": b'{"features":{"mdns":{"enabled":true}}}',
                     "network.json": b'{"enableMDNS":true}'}
            for key, value in files.items():
                (config / key).write_bytes(value)
            fs = SimpleNamespace(context=SimpleNamespace(), mount=lambda: None, unmount=lambda: None,
                                 used_block_count=1, walk=lambda _: [("/config", [], list(files))],
                                 open=lambda key, _: io.BytesIO(files[key.rsplit("/", 1)[-1]]))
            module = SimpleNamespace(LittleFS=lambda **options: fs)
            with patch.dict(sys.modules, {"littlefs": module}), patch.object(
                    self.images, "check_web", side_effect=lambda *args: ({}, {})):
                for target in ("esp32-F8R8", "esp32-F8R0"):
                    ctx = dict(env=target, pio=root, artifacts=root)
                    result = self.images.filesystem(ctx, bytes(4096), [])
                    self.assertEqual(len(result["files"]), 2)
                    for key, value in files.items():
                        files[key] = value.replace(b"true", b"false") if b"true" in value else value.replace(
                            b"false", b"true")
                    with self.assertRaisesRegex(ValueError, "payload mismatch"):
                        self.images.filesystem(ctx, bytes(4096), [])

    def test_hybrid_ipc_requires_a_single_pinned_constructor_and_distinct_linked_functions(self):
        class Symbol(dict):
            def __init__(self, name, address):
                super().__init__(st_info={"type": "STT_FUNC"}, st_size=64, st_value=address, st_shndx=5)
                self.name = name

        check = self.elf.verify_ipc_creation
        path = "D:/idf/components/esp_system/esp_ipc.c"
        inputs = {path: self.elf.IPC_SOURCE_SHA}
        redirect = "-DxTaskCreatePinnedToCore=fastbeeCreateIpcTask"
        commands = [dict(file=path.replace("/", "\\"), command="gcc " + redirect)]
        commands += [dict(file="src/" + unit + ".cpp", command="g++ -DFB_IDF_IPC_CREATION=1")
                     for unit in ("TaskStackSnapshot", "TaskStackIpcOwners", "TaskStackSnapshotRoute")]
        symbols = [Symbol("fastbeeCreateIpcTask", 0x1000), Symbol("xTaskCreatePinnedToCore", 0x2000),
                   Symbol("esp_ipc_init", 0x3000)]
        table = """Cross Reference Table
fastbeeCreateIpcTask           project.ltrans.o
                               TaskStackSnapshot.cpp.obj (symbol from plugin)
                               esp-idf/esp_system/libesp_system.a(esp_ipc.c.obj)
xTaskCreatePinnedToCore        esp-idf/freertos/libfreertos.a(tasks.c.obj)
                               TaskStackSnapshot.cpp.obj (symbol from plugin)
"""
        self.assertEqual(check(commands, inputs, table, symbols)["sourceSHA256"], inputs[path])
        for bad in (commands[1:], commands[:-1], commands + commands[:1],
                    commands + [dict(file="other.c", command=redirect)],
                    [dict(file=path, command=redirect + " -UxTaskCreatePinnedToCore"), *commands[1:]]):
            with self.assertRaises(ValueError):
                check(bad, inputs, table, symbols)
        with self.assertRaises(ValueError):
            check(commands, {path: "0" * 64}, table, symbols)
        for bad in (symbols[:-1], symbols + [symbols[0]], symbols + [Symbol("ipcContexts", 0x4000)],
                    [*symbols[:2], Symbol("esp_ipc_init", 0x1000)]):
            with self.assertRaises(ValueError):
                check(commands, inputs, table, bad)
        for bad in (table.replace("esp_ipc.c.obj", "unrelated.c.obj"),
                    table.replace("\nxTaskCreate", "\n    second.c.obj\nxTaskCreate"),
                    table.replace("libfreertos.a", "libmain.a"), table.rsplit("TaskStackSnapshot", 1)[0]):
            with self.assertRaises(ValueError):
                check(commands, inputs, bad, symbols)

    def test_linked_xtensa_helpers_require_hardware_and_no_reverse_call(self):
        symbols, lines = {}, []
        for i, operation in enumerate(("exchange_4", "compare_exchange_4", "fetch_add_4")):
            address = 0x1000 + 0x20 * i
            symbols["__atomic_" + operation] = (address, 16)
            symbols["__atomic_s32c1i_" + operation] = (address + 16, 16)
            lines.append(f"{address:x}: 123456 call8 {address + 16:x}")
            lines.append(f"{address + 16:x}: 123456 s32c1i a2, a3, 0")
        valid = "\n".join(lines)
        for chip in ("esp32", "esp32s3"):
            check = self.elf.verify_atomic_calls
            self.assertEqual(0, check(chip, symbols, valid)["directCycles"])
            with self.assertRaisesRegex(ValueError, "atomic cycle"):
                check(chip, symbols, valid + "\n1014: 123456 call8 1000")
            with self.assertRaisesRegex(ValueError, "Non-entry"):
                check(chip, symbols, valid + "\n1014: 123456 j 1004 <__atomic_exchange_4+0x4>")
            with self.assertRaisesRegex(ValueError, "Ambiguous"):
                check(chip, {**symbols, "__atomic_alias": (0x1010, 16)}, valid)
            with self.assertRaisesRegex(ValueError, "hardware dispatch"):
                check(chip, symbols, valid.replace("s32c1i", "nop", 1))
            with self.assertRaises(ValueError):
                check(chip, symbols, "")
        for chip in ("esp32c3", "esp32c6"):
            with self.assertRaises(ValueError):
                self.elf.verify_atomic_calls(chip, symbols, valid)
            riscv = {"__atomic_fetch_or_8": (0x1000, 16), "__atomic_fetch_and_8": (0x1010, 16)}
            direct = "1000: 0001 jal ra,1010\n1010: 0001 ret"
            self.assertEqual(self.elf.verify_atomic_calls(chip, riscv, direct)["directCycles"], 0)
            with self.assertRaisesRegex(ValueError, "atomic cycle"):
                self.elf.verify_atomic_calls(chip, riscv, direct.replace("ret", "c.j 1000"))


if __name__ == "__main__":
    unittest.main()
