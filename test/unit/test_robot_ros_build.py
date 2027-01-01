"""Dependency selection and negative package checks. The tiny inputs here are parser fixtures only."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
ROS = runpy.run_path(str(ROOT / "scripts/robot-ros/integration.py"))
TARGET = "esp32s3-F16R8"
DEFINES = {name: "1" for name in ("FASTBEE_CUSTOM_FEATURES", "FASTBEE_USE_PSRAM", "FASTBEE_ROBOT_DEVELOPMENT",
                                 "FASTBEE_ENABLE_ROBOT_CONSOLE", "FASTBEE_ENABLE_ROBOT_PREVIEW",
                                 "FASTBEE_ENABLE_MICRO_ROS", "FASTBEE_ENABLE_MICRO_ROS_UDP",
                                 "FASTBEE_ENABLE_MICRO_ROS_SCALAR")}
DEFINES["FASTBEE_ROBOT_PROFILE"] = "4"


class Environment(dict):
    def subst(self, key):
        return {"$PIOENV": TARGET, "$BOARD": "esp32-s3-devkitc1-n16r8"}[key]

    def File(self, name):
        return Path(name)

    def AppendUnique(self, **updates):
        for key, values in updates.items():
            self.setdefault(key, []).extend(values)

    def Replace(self, **updates):
        self.update(updates)


def flags():
    return [f"-D{k}={v}" for k, v in DEFINES.items()]


def archive(machine=94):
    obj = b"\x7fELF\x01\x01\x01" + bytes(9) + b"\x01\x00" + machine.to_bytes(2, "little") + bytes(32)
    return b"!<arch>\n" + b"test.obj/".ljust(48) + b"52".ljust(10) + b"\x60\n" + obj


def fixture(root):
    plan = ROS["profile"]("udp", ["scalar"])
    rmw = root / "include/rmw_microxrcedds_c/config.h"
    xrce = root / "include/uxr/client/config.h"
    rmw.parent.mkdir(parents=True)
    xrce.parent.mkdir(parents=True)
    rmw.write_text("#define RMW_UXRCE_TRANSPORT_UDP\n#define RMW_UXRCE_TRANSPORT_IPV4\n" +
                   "".join(f"#define {k} {v}\n" for k, v in plan["rmw"].items() if isinstance(v, int)))
    xrce.write_text("#define UCLIENT_PROFILE_UDP\n" +
                    "".join(f"#define {k.replace('UCLIENT_', 'UXR_CONFIG_')} {v}\n"
                            for k, v in plan["xrce"].items() if isinstance(v, int)))
    (root / "libmicroros.a").write_bytes(archive())
    manifest = root / "manifest.json"
    manifest.write_text(json.dumps({**ROS["identity"](plan), "profile": plan, "files": ROS["contents"](root)}))
    return ROS["sha"](manifest)


class RobotRosBuildTests(unittest.TestCase):
    def folder(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-ros-package-")
        self.addCleanup(temp.cleanup)
        return Path(temp.name).resolve()

    @staticmethod
    def script(name):
        with patch.object(sys, "path", [str(ROOT / "scripts/robot-ros"), *sys.path]), patch.dict(sys.modules):
            sys.modules.pop("integration", None)
            return runpy.run_path(str(ROOT / "scripts/robot-ros" / name))

    def test_only_jazzy_lock_and_exact_sources(self):
        locks = list(ROS["HERE"].glob("*.lock.json"))
        self.assertEqual(locks, [ROS["HERE"] / "jazzy.lock.json"])
        lock = ROS["locked"]()
        self.assertEqual(lock["sdk"]["idf"], "5.5.4")
        self.assertEqual(len(lock["sources"]), 29)
        self.assertEqual(lock["treeSha256"].keys(), lock["sources"].keys())
        for repo in ("rosidl_dynamic_typesupport", "rosidl_core", "ros2_tracing"):
            self.assertIn("https://github.com/ros2/" + repo, lock["sources"])
        for target in (None, *ROS["STANDALONE"]):
            plan = ROS["profile"]("serial" if target else "udp", ["scalar"], target)
            self.assertEqual(ROS["identity"](plan), dict(
                distribution="jazzy", componentVersion="24.0.0",
                componentCommit="5cd71f525eedc1e59a48e3a12184ba75b60b05b7", lockSha256=ROS["sha"](locks[0])))
        edited = self.folder() / "changed.json"
        with patch.dict(ROS["locked"].__globals__, LOCK=edited):
            for part, key, wrong in (("component", "distribution", "humble"), ("component", "version", "22.0.0"),
                                     ("sdk", "idf", "5.4.0"), ("sources", next(iter(lock["sources"])), "jazzy"),
                                     ("treeSha256", next(iter(lock["sources"])), "bad")):
                with patch.dict(lock[part], {key: wrong}), self.subTest(key=key):
                    edited.write_text(json.dumps(lock), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        ROS["locked"]()

    def test_checkout_verifies_content_and_path_without_a_network(self):
        prepare = self.script("prepare.py")
        root = self.folder()
        src = root / "file"
        src.write_bytes(b"contents\n")
        oid = b"0" * 40
        tree = b"100644 blob " + oid + b"\tfile\0"
        expected = hashlib.sha256(tree + oid + b" blob 9\ncontents\n\n").hexdigest()
        with patch.object(prepare["subprocess"], "check_output", return_value=tree) as inspect:
            self.assertEqual(prepare["source_digest"](root, "0" * 40), expected)
            src.write_bytes(b"changed!\n")
            self.assertNotEqual(prepare["source_digest"](root, "0" * 40), expected)
            inspect.return_value = tree.replace(b"100644", b"120000")
            with self.assertRaisesRegex(ValueError, "unsupported source"):
                prepare["source_digest"](root, "0" * 40)
        with patch.object(prepare["subprocess"], "run") as run:
            for url, commit, digest in (("https://other.invalid/a/b", "0" * 40, expected),
                                        ("https://github.com/a/b", "jazzy", expected),
                                        ("https://github.com/a/b", "0" * 40, "")):
                with self.assertRaises(ValueError):
                    prepare["checkout"](root / "invalid", url, commit, digest)
            run.assert_not_called()

    def test_wrong_distribution_and_receipt_rejected_even_with_recomputed_package_pin(self):
        root = self.folder()
        fixture(root)
        path = root / "manifest.json"
        original = path.read_text()
        for field, value in (("distribution", "humble"), ("componentVersion", "22.0.0"),
                             ("componentCommit", "1" * 40), ("lockSha256", "2" * 64),
                             ("profile", ROS["profile"]("serial", ["scalar"], "esp32s3-F4R0-ros"))):
            bad = json.loads(original)
            bad[field] = value
            path.write_text(json.dumps(bad))
            with self.subTest(field=field), patch.dict(os.environ, FASTBEE_MICRO_ROS_DIR=str(root),
                                                      FASTBEE_MICRO_ROS_SHA256=ROS["sha"](path)):
                with self.assertRaisesRegex(ValueError, "profile mismatch"):
                    ROS["configure_idf"](TARGET, DEFINES)
                with self.assertRaisesRegex(ValueError, "profile mismatch"):
                    ROS["configure_platformio"](Environment(), flags())

    def test_jazzy_recipe_uses_only_pinned_sources_and_existing_ignored_packages(self):
        prepare = self.script("prepare.py")
        plan = ROS["profile"]("udp", ["scalar"])
        component = self.folder() / "component"
        lock = plan["lock"]
        commands = []
        for url in lock["sources"]:
            branch = "ros2" if "/eProsima/" in url else "jazzy"
            commands.append(f"git clone -b {branch} {url} src/{url.split('/')[-1]};")
        make = "\n".join(["$(EXTENSIONS_DIR)/micro_ros_dev/install:", *commands[:6],
                           "$(EXTENSIONS_DIR)/micro_ros_src/src:", *commands[6:],
                           "touch src/rcl_logging/rcl_logging_log4cxx/COLCON_IGNORE;",
                           "touch src/rcl_logging/rcl_logging_spdlog/COLCON_IGNORE;",
                           "$(EXTENSIONS_DIR)/micro_ros_src/install:", "\tcolcon build -DTHIRDPARTY=ON"])
        component.mkdir()
        (component / "libmicroros.mk").write_text(make)
        (component / "CMakeLists.txt").write_text("make -j -f libmicroros.mk")
        packages = {name: {"cmake-args": []} for name in ("microxrcedds_client", "rmw_microxrcedds")}
        (component / "colcon.meta").write_text(json.dumps({"names": packages}))
        lock["component"]["sha256"] = {file.name: ROS["sha"](file) for file in component.iterdir()}
        logging = component / "micro_ros_src/src/rcl_logging"
        (logging / "rcl_logging_spdlog").mkdir(parents=True)
        stage = prepare["stage"]
        with patch.dict(stage.__globals__, checkout=lambda *args: self.assertEqual(
                args[3], lock["component"]["treeSha256"] if args[0] == component else lock["treeSha256"][args[1]])):
            stage(component, plan)
        recipe = (component / "libmicroros.mk").read_text()
        self.assertNotIn("git clone", recipe)
        self.assertIn("-DTHIRDPARTY=OFF", recipe)
        self.assertTrue((logging / "rcl_logging_spdlog/COLCON_IGNORE").exists())
        self.assertFalse((logging / "rcl_logging_log4cxx").exists())
        settings = json.loads((component / "colcon.meta").read_text())["names"]
        self.assertIn("-DUCDR_SUPERBUILD=OFF", settings["microcdr"]["cmake-args"])
        self.assertIn("-DUCLIENT_SUPERBUILD=OFF", settings["microxrcedds_client"]["cmake-args"])

    def test_standalone_sources_preserve_chip_and_robot_include_paths(self):
        fw = self.script("firmware.py")
        main = self.folder() / "main"
        fw["copy_sources"](main)
        inputs = fw["inputs"]()
        for header in ("core/ChipConfig.h", "robot/MicroRosClient.h"):
            self.assertEqual(ROS["sha"](main / header), inputs["include/" + header])
        self.assertEqual(ROS["sha"](main / "MicroRosTransport.cpp"), inputs["src/robot/MicroRosTransport.cpp"])

    def test_standalone_separate_from_product_and_other_psram_size(self):
        fw = self.script("firmware.py")
        self.assertEqual(fw["inputs"]()["scripts/robot-ros/jazzy.lock.json"], ROS["sha"](ROS["LOCK"]))
        chip = "include/core/ChipConfig.h"
        self.assertEqual(fw["inputs"]()[chip], ROS["sha"](ROOT / chip))
        plans = []
        for ram in (0, 2):
            target = f"esp32s3-F4R{ram}-ros"
            plan = ROS["profile"]("serial", ["scalar"], target)
            plans.append(plan)
            self.assertNotIn("arduino", plan["lock"]["sdk"])
            self.assertEqual(plan["lock"]["sdk"]["psramMiB"], ram)
            with self.assertRaisesRegex(ValueError, "F4 control"):
                ROS["selected"](target, DEFINES)
            root = self.folder()
            fw["configure"](root, plan)
            settings = (root / "sdkconfig.defaults").read_text(encoding="utf-8")
            self.assertIn("CONFIG_ESP_CONSOLE_NONE=y", settings)
            self.assertEqual("CONFIG_SPIRAM_MODE_QUAD=y" in settings, ram == 2)
            self.assertEqual("# CONFIG_SPIRAM is not set" in settings, ram == 0)
            self.assertEqual(ROS["sha"](root / "4MB.csv"), plan["lock"]["sdk"]["partitionSha256"])
        self.assertNotEqual(plans[0], plans[1])
        self.assertIn("arduino", ROS["profile"]("serial", ["scalar"])["lock"]["sdk"])
        with self.assertRaises(ValueError):
            fw["configure"](self.folder(), {**plans[0], "target": plans[1]["target"]})
        for mode, groups, target in (("udp", ["scalar"], plans[0]["target"]),
                                     ("serial", ["motion"], plans[1]["target"]),
                                     ("serial", ["scalar"], "esp32s3-F4R4-ros"),
                                     ("serial", ["scalar"], "esp32s3-F4R0")):
            with self.assertRaisesRegex(ValueError, "standalone"):
                ROS["profile"](mode, groups, target)

    def test_standalone_image_checks_segments_and_filesystem_boundary(self):
        fw = self.script("firmware.py")
        root = self.folder()
        table = {"0x0": "boot.bin", "0x8000": "partition.bin", "0xe000": "ota.bin", "0x10000": "fastbee_ros.bin"}
        path = root / "flasher_args.json"
        path.write_text(json.dumps({"flash_files": table}), encoding="utf-8")
        data = bytearray(b"\xff" * (0x10000 + 4))
        for key, name in table.items():
            pos = int(key, 0)
            record = b"\xe9" + pos.to_bytes(3, "little")
            data[pos:pos + 4] = record
            (root / name).write_bytes(record)
        merged = root / "merged.bin"
        merged.write_bytes(data)
        self.assertEqual(fw["verify_image"](root, merged), 4)
        data[0x10001] ^= 1
        merged.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "segment mismatch"):
            fw["verify_image"](root, merged)
        with merged.open("wb") as out:
            out.truncate(0x350001)
        with self.assertRaisesRegex(ValueError, "filesystem"):
            fw["verify_image"](root, merged)

    def test_disabled_hooks_never_require_package(self):
        with patch.dict(os.environ, {"FASTBEE_MICRO_ROS_DIR": "", "FASTBEE_MICRO_ROS_SHA256": ""}):
            env = Environment()
            self.assertIsNone(ROS["configure_platformio"](env, []))
            self.assertFalse(env)
            self.assertEqual(ROS["configure_idf"]("esp32c3-F4R0", {}), {"cmake": "", "folders": [], "sha256": None})
            with self.assertRaisesRegex(ValueError, "FASTBEE_MICRO_ROS"):
                ROS["configure_idf"](TARGET, DEFINES)

    def test_forbidden_targets_and_incomplete_flags_fail_before_dependency_access(self):
        for target in ("esp32-F8R8", "esp32c3-F4R0", "esp32c6-F8R0", "esp32s3-F8R8", "esp32p4-F16R32"):
            with self.assertRaisesRegex(ValueError, "S3-F16R8"):
                ROS["selected"](target, DEFINES)
        for key, value in (("FASTBEE_ENABLE_MICRO_ROS", "0"), ("FASTBEE_ENABLE_MICRO_ROS_SERIAL", "1"),
                           ("FASTBEE_ENABLE_MICRO_ROS_SCALAR", "0"), ("FASTBEE_ENABLE_MICRO_ROS_UDP", "0"),
                           ("FASTBEE_ENABLE_MICRO_ROS_UNKNOWN", "1"), ("FASTBEE_ROBOT_DEVELOPMENT", "0"),
                           ("FASTBEE_BOARD_OSPTEK_4PRO", "1"), ("FASTBEE_ROBOT_PROFILE", "2")):
            with self.assertRaises(ValueError):
                ROS["selected"](TARGET, {**DEFINES, key: value})
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            ROS["configure_platformio"](Environment(), flags() + ["-DFASTBEE_ENABLE_MICRO_ROS=1"])

    def test_same_pinned_archive_for_idf_and_platformio(self):
        root = self.folder()
        pin = fixture(root)
        with patch.dict(os.environ, FASTBEE_MICRO_ROS_DIR=str(root), FASTBEE_MICRO_ROS_SHA256=pin):
            env = Environment()
            for _ in range(2):
                self.assertEqual(ROS["configure_platformio"](env, flags()), pin)
            self.assertEqual(env["LIBS"], [root / "libmicroros.a"])
            result = ROS["configure_idf"](TARGET, DEFINES)
            self.assertEqual(result["sha256"], pin)
            self.assertIn((root / "libmicroros.a").as_posix(), result["cmake"])
            self.assertIn("REQUIRES lwip", result["cmake"])
            self.assertIn(root, result["folders"])
            for k in ("FASTBEE_ENABLE_MICRO_ROS_SCAN", "FASTBEE_ENABLE_MICRO_ROS_MOTION"):
                with self.assertRaisesRegex(ValueError, "profile mismatch"):
                    ROS["configure_idf"](TARGET, {**DEFINES, k: "1"})
            serial = {**DEFINES, "FASTBEE_ENABLE_MICRO_ROS_UDP": "0", "FASTBEE_ENABLE_MICRO_ROS_SERIAL": "1"}
            with self.assertRaisesRegex(ValueError, "profile mismatch"):
                ROS["configure_idf"](TARGET, serial)
            with patch.dict(os.environ, FASTBEE_MICRO_ROS_SHA256="1" * 64):
                with self.assertRaisesRegex(ValueError, "untrusted"):
                    ROS["configure_idf"](TARGET, DEFINES)
            (root / "include/rogue.h").write_text("unexpected")
            with self.assertRaisesRegex(ValueError, "files changed"):
                ROS["configure_platformio"](env, flags())

    def test_archive_target_and_generated_limits(self):
        root = self.folder()
        fixture(root)
        path = root / "libmicroros.a"
        for bad in (b"!<arch>\n", archive(243), archive()[:-1], b"!<thin>\n"):
            path.write_bytes(bad)
            with self.assertRaises(ValueError):
                ROS["archive_check"](path)
        plan = ROS["profile"]("udp", ["scalar"])
        header = root / "include/rmw_microxrcedds_c/config.h"
        original = header.read_text()
        header.write_text(original + "\n#define RMW_UXRCE_ALLOW_DYNAMIC_ALLOCATIONS 1\n")
        with self.assertRaisesRegex(ValueError, "DYNAMIC_ALLOCATIONS"):
            ROS["verify_config"](root / "include", plan)
        header.write_text(original)
        header.write_text(header.read_text().replace("MAX_HISTORY 2", "MAX_HISTORY 1"))
        with self.assertRaisesRegex(ValueError, "MAX_HISTORY"):
            ROS["verify_config"](root / "include", plan)
        full = ROS["profile"]("udp", list(ROS["GROUPS"]))
        self.assertEqual(full["rmw"]["RMW_UXRCE_STREAM_HISTORY_OUTPUT"], 8)
        self.assertEqual(full["rmw"]["RMW_UXRCE_MAX_PUBLISHERS"], 4)
        serial = ROS["profile"]("serial", ["scalar"])
        self.assertEqual(serial["rmw"]["RMW_UXRCE_TRANSPORT"], "custom")
        self.assertEqual(serial["xrce"]["UCLIENT_PROFILE_STREAM_FRAMING"], "ON")
        self.assertEqual(serial["xrce"]["UCLIENT_PROFILE_UDP"], "OFF")


if __name__ == "__main__":
    unittest.main()
