"""Run the production transport against an isolated, fault-injecting Jazzy API double."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / "test/unit/cpp"
SOURCE = ROOT / "src/robot"


class RobotRosClientTests(unittest.TestCase):
    def check_transport(self, ram=None, negative=None):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("Host C++17 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-ros-client-", dir=ROOT / "tmp") as folder:
            root = Path(folder)
            args = [compiler, "-std=c++17", "-DUNIT_TEST", "-DCONFIG_IDF_TARGET_ESP32S3=1",
                    f"-I{root}", f"-I{CPP}", f"-I{CPP / 'mocks'}", f"-I{ROOT / 'include'}", f"-I{SOURCE}"]
            if ram is None:
                flags = ["ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS", "MICRO_ROS_SCALAR", "MICRO_ROS_UDP",
                         "MICRO_ROS_ODOMETRY", "DC_MOTOR", "CHASSIS", "PCNT", "ODOMETRY"]
                args += ["-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_ROBOT_PROFILE=4", "-DFASTBEE_USE_PSRAM=1",
                         "-DFASTBEE_ROBOT_DEVELOPMENT=1", *("-DFASTBEE_ENABLE_" + flag + "=1" for flag in flags)]
            else:
                args += ["-DESP_PLATFORM=1", f"-DFASTBEE_ROS_STANDALONE_RAM_MB={ram}"]

            def header(name, source=""):
                path = root / name
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_text(source, encoding="utf-8")

            header("sdkconfig.h", """#pragma once
#if defined(FASTBEE_ROS_STANDALONE_RAM_MB)
#define CONFIG_ESPTOOLPY_FLASHSIZE_4MB 1
#define CONFIG_ESP_CONSOLE_NONE 1
#define CONFIG_ESP_SYSTEM_PANIC_SILENT_REBOOT 1
#if FASTBEE_ROS_STANDALONE_RAM_MB == 2
#define CONFIG_SPIRAM 1
#define CONFIG_SPIRAM_BOOT_INIT 1
#define CONFIG_SPIRAM_MODE_QUAD 1
#endif
#else
#define CONFIG_ESPTOOLPY_FLASHSIZE_16MB 1
#define CONFIG_SPIRAM 1
#endif
""")
            header("esp_arduino_version.h", """#define ESP_ARDUINO_VERSION_VAL(a,b,c) ((a)*10000+(b)*100+(c))
#define ESP_ARDUINO_VERSION 30308
""")
            # Only the mock SDK header region presents the pinned compiler version.
            header("esp_idf_version.h", """#include "robot_ros_client_sdk.h"
#pragma push_macro("__GNUC__")
#pragma push_macro("__GNUC_MINOR__")
#undef __GNUC__
#undef __GNUC_MINOR__
#define __GNUC__ 14
#define __GNUC_MINOR__ 2
""")
            header("std_msgs/msg/bool.h", '#pragma pop_macro("__GNUC_MINOR__")\n#pragma pop_macro("__GNUC__")\n')
            for name in ("esp_random.h", "esp_timer.h", "rcutils/allocator.h", "rmw/init.h", "rmw/qos_profiles.h",
                         "rmw_microros/rmw_microros.h", "rosidl_runtime_c/message_type_support_struct.h",
                         "std_msgs/msg/float32.h", "std_msgs/msg/int32.h", "std_msgs/msg/u_int16.h"):
                header(name)
            if ram is None:
                header("nav_msgs/msg/odometry.h")
            args.append(str(SOURCE / "MicroRosTransport.cpp"))
            exe = root / ("client.exe" if os.name == "nt" else "client")
            if negative:
                args += ["-fsyntax-only", "-D" + negative]
            else:
                args += [str(SOURCE / "MicroRosClient.cpp"), str(SOURCE / "MicroRosValidation.cpp"),
                         str(CPP / "robot_ros_client_harness.cpp"), "-o", str(exe)]
            result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
                                    errors="replace", timeout=90)
            log = result.stdout + result.stderr
            if negative:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn({"OLD_ROSIDL": "get_type_hash_func",
                               "UNFRAMED": "Expected the framed custom transport Jazzy package"}[negative], log)
                return
            self.assertEqual(result.returncode, 0, log)
            result = subprocess.run([str(exe)], cwd=root, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_udp_odometry_time_sync_and_rmw_cleanup(self):
        self.check_transport()

    def test_serial_telemetry_rejects_input_and_detects_partial_io(self):
        for ram in (0, 2):
            with self.subTest(ram=ram):
                self.check_transport(ram)

    def test_stale_rosidl_and_unframed_headers_rejected(self):
        for fault in ("OLD_ROSIDL", "UNFRAMED"):
            with self.subTest(fault=fault):
                self.check_transport(0, fault)
