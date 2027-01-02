#pragma once

#include "core/CameraService.h"
#include <cassert>
#include <string>

namespace CameraFixture {
using namespace FastBee::Camera;
using std::string;

struct Features {
    bool on = true;
    bool shouldEnable(const char*) const { return on; }
};
struct Driver {
    string trace;
    bool verified(uint64_t revision) const { return revision == 42; }
    bool tlsUsesPsram() const { return true; }
    Resources resources() const { return {90000, 60000, 16384, 3000000, 500000, 4096}; }
    Resources floor(Stage, bool) const { return resources(); }
    bool admit(Stage, bool) const { return true; }
    bool start(Stage s) { trace += "CDE"[unsigned(s)]; return true; }
    bool release(Stage s) { trace += "cde"[unsigned(s)]; return true; }
    FrameResult next(bool live, bool, uint64_t, AccessUnit& unit) {
        static const uint8_t frame[] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,0x80};
        assert(live);
        unit = {frame, sizeof(frame)};
        return FrameResult::Ready;
    }
};

}  // namespace CameraFixture
