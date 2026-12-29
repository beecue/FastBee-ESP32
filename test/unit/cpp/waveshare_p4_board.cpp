#include "camera/boards/WaveshareP4Touch7B.h"
#include <cassert>
#include <cstring>
#include <initializer_list>

using namespace FastBee;
using Board = Camera::Boards::WaveshareP4Touch7B;
static_assert(Board::frame565 == 1228800 && Board::frame888 == 1843200);
static_assert(Board::sda == 7 && Board::scl == 8 && Board::c6Reset == 54);
static_assert(Board::lcdReset == 33 && Board::backlight == 32 && Board::touchReset == 23);
static_assert(Board::rs485Tx == 27 && Board::rs485Rx == 26 && Board::canTx == 22 && Board::canRx == 21);

int main() {
    const auto& active = getCompiledBoardProfile();
    const auto& base = getBoardProfile(BoardProfileId::WAVESHARE_P4_TOUCH_7B);
    const auto& kit = getBoardProfile(BoardProfileId::WAVESHARE_P4_TOUCH_7B_C);
    assert(std::strcmp(base.key, kit.key));
    assert(std::strcmp(active.key, FASTBEE_PROBE_WAVESHARE_KIT == 32511
                                      ? "waveshare-p4-touch-7b-c" : "waveshare-p4-touch-7b") == 0);
    bool occupied[55] = {};
    for (size_t i = 0; i < active.pinCount; ++i) {
        const auto& pin = active.pins[i];
        assert(pin.gpio < 55 && !occupied[pin.gpio]);
        occupied[pin.gpio] = true;
        assert(pin.policy == PinPolicy::HARD_FORBIDDEN && pin.capabilities == 0);
    }
    for (unsigned gpio : {6u, 7u, 8u, 14u, 15u, 16u, 17u, 18u, 19u, 23u, 32u, 33u, 54u})
        assert(occupied[gpio]);
    assert(!findBoardPin(active, 50));
    assert(!active.resources.i2cBusCount && !active.resources.sdmmcSupported);
}
