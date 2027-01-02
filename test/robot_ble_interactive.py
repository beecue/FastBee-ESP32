"""Build only the header-only preview candidate and the pipe fixture, never a BLE stack."""
import os
from pathlib import Path
import shutil
import subprocess


def build(target):
    root = Path(__file__).resolve().parents[1]
    compiler = shutil.which('g++') or shutil.which('clang++')
    if not compiler:
        raise RuntimeError('host C++17 compiler required')
    explicit = os.environ.get('FASTBEE_TEST_ARDUINOJSON_INCLUDE')
    support = Path(os.environ.get('FASTBEE_TEST_SUPPORT_ROOT', root))
    candidates = [Path(explicit)] if explicit else sorted((support / '.pio/libdeps').glob('*/ArduinoJson/src'))
    headers = next((p for p in candidates if (p / 'ArduinoJson.h').is_file()), None)
    if headers is None:
        raise RuntimeError('ArduinoJson include directory required')
    features = ('ROBOT_PREVIEW', 'ROBOT_CONSOLE', 'DC_MOTOR', 'CHASSIS', 'PCNT', 'PID_CONTROL',
                'MOTOR_CLOSED_LOOP', 'ODOMETRY', 'IMU_ICM42670P', 'LIDAR_MS200', 'ROBOT_BATTERY',
                'I2C_SENSORS', 'MICRO_ROS', 'MICRO_ROS_SERIAL', 'MICRO_ROS_SCALAR',
                'MICRO_ROS_MOTION', 'MICRO_ROS_SENSORS', 'MICRO_ROS_ODOMETRY')
    subprocess.run([compiler, '-std=c++17', '-DUNIT_TEST', '-DCONFIG_IDF_TARGET_ESP32S3=1',
                    '-DCONFIG_SPIRAM_MODE_QUAD=1', '-DBOARD_HAS_PSRAM=1', '-DFASTBEE_USE_PSRAM=1',
                    '-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ROBOT_PROFILE=6',
                    '-DFASTBEE_ROBOT_DEVELOPMENT=1', '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0',
                    *('-DFASTBEE_ENABLE_' + feature + '=1' for feature in features),
                    '-I', headers, '-I', root / 'include',
                    root / 'test/unit/cpp/robot_ble_interactive.cpp', '-o', target],
                   check=True, cwd=root, timeout=60)
