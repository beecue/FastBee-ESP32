#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "robot/RobotAux.h"
#include <cstdint>
#include <cstring>

namespace FastBee::Robot::Yahboom {

// Read-only comparison data, not a pin assignment or a drive configuration.
// https://www.yahboom.net/study/MicroROS-ESP32/10485 (GPIO table)
// https://www.yahboom.net/study/MicroROS-ESP32/10585 (module)
// https://www.yahboom.net/study/MicroROS-ESP32/10579 (wheel order)
struct FourMotorReference {
    static constexpr char model[] = "yahboom-microros-robot";
    static constexpr char module[] = "ESP32-S3-WROOM-1U-N4R2";
    // Mirco-Ros-Car_VM, 01.Introduction/4 (pp. 1-2), 16.ESP32 basic
    // course/17 (p. 1). A marking in the four-motor photos only. It does
    // not identify the separate two-motor MicroROS V2 product or our unit.
    static constexpr char photographedPcb[] = "YB-EET01-V2.0";
    static constexpr uint8_t flashMiB = 4, psramMiB = 2;
    // Espressif module datasheet, ordering table, distinct from N4 and N4R8.
    // https://documentation.espressif.com/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf
    static constexpr uint8_t flashDataLines = 4, psramDataLines = 4;
    static constexpr bool matchesMemory(uint32_t flashBytes, uint32_t psramBytes,
                                        uint8_t flashWidth, uint8_t psramWidth) {
        return flashBytes == flashMiB * 1048576UL && psramBytes == psramMiB * 1048576UL &&
               flashWidth == flashDataLines && psramWidth == psramDataLines;
    }
    struct MotorPins { uint8_t pwmA, pwmB, encoderA, encoderB; };
    static constexpr MotorPins motors[4] = {
        {4, 5, 6, 7}, {15, 16, 47, 48}, {9, 10, 11, 12}, {13, 14, 1, 2}
    };  // M1 front left, M2 rear left, M3 front right, M4 rear right
    // Component labels read left to right on the *back*, with M1 at top
    // left. M+ and M- are motor terminals, never MCU logic or inhibit pins.
    enum class MotorContact : uint8_t { MotorPlus, MotorMinus, Ground, V3V3, HallA, HallB };
    static constexpr MotorContact upperRow[6] = {  // M1 / M2
        MotorContact::MotorPlus, MotorContact::MotorMinus, MotorContact::Ground,
        MotorContact::V3V3, MotorContact::HallA, MotorContact::HallB
    };
    static constexpr MotorContact lowerRow[6] = {  // M3 / M4
        MotorContact::HallB, MotorContact::HallA, MotorContact::V3V3,
        MotorContact::Ground, MotorContact::MotorMinus, MotorContact::MotorPlus
    };
    // Samples.zip / esp32_samples/pwm_motor/components/pwm_motor/pwm_motor.h.
    // An example frequency is neither a bridge identification nor a power gate.
    static constexpr uint32_t exampleMotorHz = 25000;
    // https://www.yahboom.net/study/MicroROS-ESP32/10578
    // Vendor example, not mechanical limits, centre, direction or pan/tilt order.
    static constexpr uint8_t s1 = 8, s2 = 21, servoHz = 50;
    static constexpr uint16_t exampleMinUs = 500, exampleMaxUs = 2500;
    static constexpr int8_t exampleMinDeg = -90, exampleMaxDeg = 90;
    // https://www.yahboom.net/study/MicroROS-ESP32/10593 documents the
    // original controller's PTZ limits and boot pose (servo_subscriber/servo.h).
    // https://www.yahboom.net/study/MicroROS-ESP32/11346 uses control_servo.py
    // for alignment. That program centres S1/X and S2/Y at 0, not the boot pose.
    static constexpr int16_t s1BootDeg = 0, s2BootDeg = -60;
#if FASTBEE_ENABLE_CHASSIS
    static constexpr RobotAuxAxis s1Command{-90, 0, 90};
    static constexpr RobotAuxAxis s2Command{-90, 0, 20};
#endif
    static constexpr uint16_t pulseUs(int16_t degrees) {
        if (degrees < exampleMinDeg || degrees > exampleMaxDeg) return 0;
        return exampleMinUs + (int32_t(degrees) - exampleMinDeg) * (exampleMaxUs - exampleMinUs) /
            (exampleMaxDeg - exampleMinDeg);
    }
    // https://www.yahboom.net/study/MicroROS-ESP32/10575
    static constexpr uint8_t activeBuzzer = 46, buzzerHigh = 1;
    // https://www.yahboom.net/study/MicroROS-ESP32/10577
    // The sample uses 4.03 after ADC calibration. Not a measured scale.
    static constexpr uint8_t battery = 3, adcUnit = 1, adcChannel = 2;
    static constexpr uint8_t imuSda = 40, imuScl = 39, imuInt = 41;
    static constexpr uint8_t lidarTx = 17, lidarRx = 18, consoleTx = 43, consoleRx = 44;
    static constexpr uint8_t boot = 0, key = 42, led = 45, expansionA = 35, expansionB = 36;
    // Photograph viewed from the front with the antenna connector bottom
    // right. Top to bottom beside S1/S2. Neither signal direction nor the
    // availability of a spare pin for an external cutoff is established.
    static constexpr const char* cameraHeader[4] = {"5V", "GND", "IO36", "IO35"};
    static constexpr bool cameraSignal(uint8_t pin) {
        return pin == expansionA || pin == expansionB;
    }
    // Negative preflight only. A false result is not permission to use a pin.
    static constexpr bool conflictsWithWiring(uint8_t pin) {
        for (const auto& m : motors) {
            if (pin == m.pwmA || pin == m.pwmB || pin == m.encoderA || pin == m.encoderB) return true;
        }
        return cameraSignal(pin) || pin == s1 || pin == s2 || pin == activeBuzzer || pin == battery ||
               pin == imuSda || pin == imuScl || pin == imuInt || pin == lidarTx || pin == lidarRx ||
               pin == consoleTx || pin == consoleRx || pin == boot || pin == key || pin == led;
    }
    // The control board guide (10485) identifies the main power switch and
    // ESP32-S3 reset button. Neither provides evidence of a separate motor
    // cutoff or a local interlock reset edge. BOOT and KEY1 cannot attest it.
    // All four below are strapping pins. Check external loads during power-up and
    // reset separately from runtime polarity. No proposed safety gate here.
    // https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html
    static constexpr uint8_t straps[4] = {boot, battery, led, activeBuzzer};
};

#if FASTBEE_ENABLE_CHASSIS
// The independent ROS-WiFi camera may be paired to a supported controller.
// https://www.yahboom.net/study/MicroROS-ESP32/11341 documents HTTP in AP mode.
// https://www.yahboom.net/study/ROS-WiFi/11372 documents sta_ip and mode.
// https://www.yahboom.net/study/ROS-WiFi/11395 confirms viewing by STA IP
// in YahboomCam. The app tutorial does not specify its HTTP or CORS contract.
// No AP address, credential, serial action, or inferred browser compatibility.
// Only use after commissioning the exact module, STA endpoint, CORS and
// multipart JPEG response. The ROS2 proxy port (11373) is not an HTTP port.
struct CameraReference {
    // https://github.com/YahboomTechnology/ROS-WiFi-CAM-Module
    // https://category.yahboom.net/products/ros-wifi (catalogue only)
    static constexpr char sku[] = "6000301608";
    static constexpr char chip[] = "ESP32-S3";
    static constexpr uint8_t megapixels = 2;  // sensor, not the negotiated frame size
    // USB-TTL setup only. No parity, flow control or appended newlines.
    static constexpr uint32_t setupBaud = 115200;
    static constexpr uint8_t stopBits = 1, apMode = 0, stationMode = 1, dualMode = 2;
    // ROS-WiFi-CAM-Module / 1.Basic usage / 1.Serial port configuration
    // WiFi instructions (ROS), p. 1. Camera side left to right as photographed.
    // No continuity evidence connects these positions to board IO35/IO36.
    static constexpr const char* setupHeader[4] = {"5V", "GND", "TX", "RX"};
    // https://www.yahboom.net/study/ROS-WiFi/11373
    static constexpr uint16_t proxyUdpPort = 9999;
    // SET_Camera.py linked by the vendor, image orientation only, never video.
    static constexpr uint16_t orientationTcpPort = 8888;
    static constexpr uint16_t httpPort = 81;
    static constexpr char path[] = "/stream";
};

// One bounded response from the local setup link (11372). Neither send
// commands nor retain the line. Reject extra records and noncanonical bytes.
namespace detail {
template <size_t P, size_t N>
inline bool readDotted(const char* record, size_t length, const char (&prefix)[P], uint8_t (&out)[N]) {
    constexpr size_t start = P - 1;
    if (!record || length < start + 2 * N - 1 || length > start + 4 * N + 1 ||
        std::memcmp(record, prefix, start))
        return false;
    if (record[length - 1] == '\n') --length;
    if (record[length - 1] == '\r') --length;
    size_t pos = start;
    for (size_t i = 0; i < N; ++i) {
        const size_t first = pos;
        unsigned value = 0;
        while (pos < length && record[pos] >= '0' && record[pos] <= '9') {
            value = value * 10 + (record[pos++] - '0');
            if (value > 255 || (pos > first + 1 && record[first] == '0')) return false;
        }
        if (pos == first || (i + 1 < N && (pos == length || record[pos++] != '.'))) return false;
        out[i] = uint8_t(value);
    }
    return pos == length;
}
}  // namespace detail

// On failure always invalidate the previous address or version, including
// after a partial parse. These records cannot identify a module or prove CORS.
inline bool readStaIp(const char* record, size_t length, uint8_t (&ip)[4]) {
    if (detail::readDotted(record, length, "sta_ip:", ip) && ip[3] && ip[3] != 255 &&
        (ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
         (ip[0] == 192 && ip[1] == 168))) return true;
    std::memset(ip, 0, sizeof(ip));
    return false;
}

// The ROS and ordinary camera manuals both show 1.8.3 for wifi_ver.
// https://www.yahboom.net/public/upload/upload-html/1713514117/Serial%20port%20configuration%20WiFi%20instructions.html
inline bool readCameraVersion(const char* record, size_t length, uint8_t (&version)[3]) {
    if (detail::readDotted(record, length, "YAHBOOM VerSion:", version) &&
        (version[0] || version[1] || version[2])) return true;
    std::memset(version, 0, sizeof(version));
    return false;
}

// Endpoint only. For the original module the managed adapter also needs
// cameraFirmware at commissioning and fresh moduleFirmware, staStreamVerified
// and staCorsVerified observations. A version string never enables viewing.
inline void setReviewedStream(RobotAuxBoard& b, const uint8_t (&sta)[4]) {
    for (uint8_t i = 0; i < 4; ++i) b.cameraIp[i] = sta[i];
    b.video = RobotAuxVideo::YahboomStream;
    b.cameraTls = false;
    b.cameraPort = CameraReference::httpPort;
    std::memset(b.jpegPath, 0, sizeof(b.jpegPath));
    std::memcpy(b.jpegPath, CameraReference::path, sizeof(CameraReference::path));
}

// https://www.yahboom.net/study/MicroROS-V2/20140 explicitly documents
// LAN MJPEG on a different camera. No V2 controller or UART binding here.
// 640 x 480 is downstream resizing, not a fixed native stream resolution.
inline void setReviewedV2Stream(RobotAuxBoard& b, const uint8_t (&sta)[4]) {
    setReviewedStream(b, sta);
    b.video = RobotAuxVideo::YahboomV2Stream;
}

inline bool matchesStream(const RobotAuxBoard& b) {
    return (b.video == RobotAuxVideo::YahboomStream || b.video == RobotAuxVideo::YahboomV2Stream) &&
           !b.cameraTls &&
           b.cameraPort == CameraReference::httpPort &&
           !std::memcmp(b.jpegPath, CameraReference::path, sizeof(CameraReference::path));
}

#endif
}  // namespace FastBee::Robot::Yahboom
#endif
