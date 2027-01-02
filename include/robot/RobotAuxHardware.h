#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAux.h"
#include "robot/RobotConfig.h"

class AuthManager;

namespace FastBee::Robot {

// Local commissioning only. A motor profile is a reviewed RT speed axis, not
// a pin pair or an uncalibrated duty. The Web may never create these objects.
enum class RobotAuxServoPort : uint8_t { Custom, YahboomS1, YahboomS2 };

struct RobotAuxServo {
    char id[41]{};
    int16_t centerDeg = -1;  // PM logical angle at the reviewed mechanical centre
    int8_t sign = 0;         // -1 or +1, relative to PM logical angle
    RobotAuxServoPort port = RobotAuxServoPort::Custom;  // explicit PTZ harness mapping, never auto-detect
};

enum class RobotAuxController : uint8_t { Unspecified, ReviewedS3, YahboomMicroRosN4R2 };

// Original ROS-WiFi only. The trusted local adapter identifies the exact
// commissioned image independently of wifi_ver, the address and the module ID.
// No image identifier is inferred from the vendor's serial version response.
struct RobotAuxCameraFirmware {
    uint64_t imageId = 0;
    uint8_t version[3]{};  // major, minor, patch

    bool valid() const { return imageId && (version[0] || version[1] || version[2]); }
    bool matches(const RobotAuxCameraFirmware& other) const {
        return valid() && imageId == other.imageId && version[0] == other.version[0] &&
               version[1] == other.version[1] && version[2] == other.version[2];
    }
};

struct RobotAuxHardware {
    RobotAuxBoard board{};
    uint8_t capacityProfile = 0;
    uint64_t peripheralVersion = 0;
    uint64_t approval = 0;
    uint32_t maxSafetyAgeUs = 0;
    RobotAuxServo pan{}, tilt{};
    char hornId[41]{};
    int8_t hornOn = -1;  // reviewed logical level of a managed active buzzer
    uint64_t videoModule = 0;  // non-secret identity of the paired CORS image module
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    const RobotAxisBoard* wheels[4]{};
    RobotAxisAuthority* axisAuthority = nullptr;
#endif
    RobotAuxController controller = RobotAuxController::Unspecified;
    uint64_t interlockId = 0;  // independent physical channel, mandatory for actuators
    // Optional existing PM UART on a reviewed wired installation. The
    // peripheral revision fixes the pin order. No port is opened or written.
    char cameraUartId[41]{};
    RobotAuxCameraFirmware cameraFirmware{};  // approved with the STA endpoint
};

// Sampled from the independent cutoff and its hardware watchdog. The receipt
// must come from the hardware transaction, never from cached command arguments,
// PM state, a timer callback or a GPIO output latch. Times use esp_timer units.
struct RobotAuxGateFeedback {
    uint64_t interlockId = 0, actor = 0, generation = 0, deadlineUs = 0;
    RobotAuxUse use = RobotAuxUse::Video;
    bool valid = false, armed = false, watchdogHealthy = false, emergencyReleased = false;
    uint64_t stampUs = 0;  // independent sample time, not the enclosing snapshot time
    uint64_t localResetUs = 0;  // time of the last verified physical reset edge
};

// A short-lived observation from the board's safety inputs or the locally
// paired video module. Missing fields do not grant permission.
struct RobotAuxObservation {
    uint64_t stampUs = 0, approval = 0;
    uint32_t revision = 0;
    uint64_t videoModule = 0, jogApproval = 0;
    bool verified = false, authorized = false, interlocksOk = false;
    bool inhibited = false, stopped = false;
    RobotAuxGateFeedback gate{};
    // Positive commissioning evidence for the exact paired STA destination.
    bool staStreamVerified = false;
    uint8_t moduleStaIp[4]{};
    RobotAuxVideo moduleProfile = RobotAuxVideo::Jpeg;
    // Oldest independent sample in this module observation. A new address
    // alone must never refresh a previous firmware or cross-origin review.
    uint64_t moduleStampUs = 0;
    RobotAuxCameraFirmware moduleFirmware{};
    bool staCorsVerified = false;  // original ROS-WiFi, for the approved viewer origin
};

// Only board-specific physical facts remain here. No GPIO, servo, motor or
// network requests are delegated to this interface. Observe the real board,
// supply, binding revision, human approval and module identity. For Jog issue
// a monotonic one-use axis approval and require a fresh local reset after a trip.
class RobotAuxInterlock {
public:
    virtual RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const = 0;
    // Hardware watchdog and dominant inhibit. Deadlines use esp_timer time.
    // Refuse late arms and any arm racing a trip. Never lift an old trip on a
    // delayed request. The inhibit must survive a worker stall or MCU reset.
    // A return of true requires an immediately readable independent receipt.
    virtual bool arm(RobotAuxUse, uint64_t actor, uint64_t generation, uint64_t deadlineUs) = 0;
    virtual void trip() = 0;
    virtual bool confirmJogReset() = 0;
    virtual ~RobotAuxInterlock() = default;
};

// Trusted once per boot, under the configuration guard, before serving clients.
// Hardware, interlock, axis templates and AuthManager must remain alive.
// On failure there is no hardware registration and no actuator is started.
const char* bindManagedRobotAux(const RobotAuxHardware& hardware, const RobotConfig& config,
                                AuthManager& sessions, RobotAuxInterlock& interlock);
bool resetManagedRobotJog(RobotAuxInterlock& interlock);

}  // namespace FastBee::Robot
#endif
