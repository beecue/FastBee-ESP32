#pragma once

#include <cstddef>
#include <cstdint>

namespace FastBee::Screen {

// Only used by the existing screen task. Never owns the stripe, display
// driver, touch controller or scheduler.
class LvglDesktop {
public:
    LvglDesktop() = default;
    LvglDesktop(const LvglDesktop&) = delete;
    LvglDesktop& operator=(const LvglDesktop&) = delete;
    void end();
    void prepare(uint16_t* stripe, uint16_t width, uint16_t lines,
                 uint8_t page, uint32_t now, bool animate);
    bool tile(int x, int y, int side, uint16_t color) const;
    size_t bytes() const;
    unsigned inset() const { return _inset; }
    bool due(uint32_t now) const { return _inset && now - _last >= 45U; }

private:
    void* _canvas = nullptr;
    uint32_t _last = 0;
    uint32_t _started = 0;
    uint8_t _page = 255;
    uint8_t _inset = 0;
};

}
