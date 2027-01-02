#pragma once
#include <stddef.h>
#include <stdint.h>

namespace FastBee::Camera::JcStill {
// Local controls and sensor operations belong to the screen worker.
void reportIdentity();
enum class Button : uint8_t { None, Capture, Retake, Retry, Cancel, Clear, Recover, Monitor, Stop, Share, Unshare };
Button primary();
Button secondary();
void tap(Button button, uint32_t revision, uint8_t page, uint32_t now);
void presented(uint32_t revision, uint8_t page, bool visible);
bool service(uint32_t revision, uint8_t page, uint32_t now, bool hidden);
bool close();
const char* caption();
const uint16_t* pixels();
constexpr unsigned width = 1288;
constexpr unsigned height = 728;
constexpr unsigned previewWidth = 640, previewHeight = 360;

// Authenticated LAN readers can only copy a recent, explicitly shared frame.
// Use the nonzero generation to reject an interrupted or replaced grant.
constexpr unsigned sharedWidth = 320, sharedHeight = 180;
constexpr unsigned sharedBytes = sharedWidth * sharedHeight * sizeof(uint16_t);
uint32_t shareId();
bool sharing();
bool copyShared(uint8_t* out, size_t capacity); // RGB565 little-endian
#if FASTBEE_JC_V3_GB
// A single GB worker owns start/poll/stop. Start only after an authorized
// ACK. The Annex B view is borrowed until the next poll or stop. Recheck
// gbAllowed before transmission. Retry a failed stop before a new session.
enum class GbResult : uint8_t { Waiting, Frame, Failed };
bool gbStart(uint32_t now);
GbResult gbPoll(uint32_t now, uint64_t pts90k, const uint8_t*& data, size_t& size);
bool gbStop();
// Cross-task access. The display acknowledges only its own fully submitted
// frame. A cancelled session remains active until its resources are released.
bool gbActive();
bool gbAllowed();
bool gbFaulted();
void gbCancel();
uint32_t gbTicket();
void gbPresented(uint32_t ticket);
#endif
} // namespace FastBee::Camera::JcStill
