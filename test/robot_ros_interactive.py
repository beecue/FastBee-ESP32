"""Build the host-only interactive proof receiver for the Jazzy loopback."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess


def isolated_fixture():
    """Use the companion test-only CA, never package credentials in the robot client."""
    import fastbee_robot_command_link
    repo = os.environ.get("FASTBEE_ROBOT_REPO")
    package = (Path(repo) / "src/fastbee_robot_command_link" if repo else
               Path(fastbee_robot_command_link.__file__).resolve().parents[1])
    if not package.is_absolute():
        raise ValueError("absolute robot test checkout required")
    return runpy.run_path(str(package / "test/loopback_fixture.py"))


def build(exe):
    root = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[1]))
    support = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", root))
    cpp = root / "test/unit/cpp"
    compiler = shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        raise RuntimeError("C++ compiler required")
    headers = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE") or next(
        path for path in (support / ".pio/libdeps").glob("*/ArduinoJson/src")
        if (path / "ArduinoJson.h").is_file())
    flags = ["CONFIG_IDF_TARGET_ESP32S3", "FASTBEE_CUSTOM_FEATURES", "FASTBEE_USE_PSRAM",
             "FASTBEE_ROBOT_DEVELOPMENT"]
    flags += ["FASTBEE_ENABLE_" + name for name in (
        "ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS", "MICRO_ROS_SCALAR", "MICRO_ROS_SERIAL",
        "MICRO_ROS_MOTION", "DC_MOTOR", "CHASSIS")]
    subprocess.run([compiler, "-std=c++17", "-DUNIT_TEST", "-DFASTBEE_ROBOT_PROFILE=4",
                    *("-D" + flag + "=1" for flag in flags), f"-I{headers}",
                    f"-I{cpp / 'robot_cache_mock'}", f"-I{root / 'include'}",
                    str(cpp / "robot_ros_interactive.cpp"), str(root / "src/robot/RobotRosGateway.cpp"),
                    str(root / "src/robot/MicroRosValidation.cpp"), "-o", str(exe)],
                   check=True, cwd=root, timeout=90)
