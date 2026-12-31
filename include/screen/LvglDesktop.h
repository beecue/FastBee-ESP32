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
    // A normal page change drops the pool but must not clear a failed
    // admission's backoff. Only end() starts a new renderer session.
    void leave();
    bool release(uint32_t now);
    bool poll(uint32_t now, bool sleeping);
    void prepare(uint16_t* stripe, uint16_t width, uint16_t lines,
                 uint8_t page, uint32_t now, bool animate);
    bool tile(int x, int y, int side, uint16_t color) const;
    size_t bytes() const;
    unsigned inset() const { return _inset; }
    bool due(uint32_t now) const { return _inset && now - _last >= 45U; }

private:
    enum class Admission : uint8_t { Cold, Deferred, Retry };
    void detach();
    void* _canvas = nullptr;
    uint32_t _checked = 0;
    uint32_t _last = 0;
    uint32_t _started = 0;
    uint8_t _page = 255;
    uint8_t _inset = 0;
    Admission _admission = Admission::Cold;
};

}
