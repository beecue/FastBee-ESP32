#include "core/ChipConfig.h"
#include "camera/boards/HiwonderP4C5Cam.h"
#include <cassert>
#include <cstring>

int main() {
    using namespace FastBee;
    using Board = Camera::Boards::HiwonderP4C5Cam;
    static_assert(CHIP_IS_ESP32P4 && !CHIP_IS_CLASSIC_ESP32 && CHIP_MAX_GPIO == 54);
    static_assert(CHIP_UART_COUNT == 5 && CHIP_MAX_PWM_CH == 8 && !CHIP_HAS_DAC);
    static_assert(Board::reset == -1 && Board::powerDown == -1 && Board::xclk == -1);
    static_assert(Board::sda == 28 && Board::scl == 29 && Board::sccbHz == 100000);
    static_assert(Board::slaveReset == 50 && Board::clk == 18 && Board::cmd == 19);
    static_assert(Board::data[0] == 14 && Board::data[3] == 17);
    const auto& board = getCompiledBoardProfile();
    assert(&board == &getBoardProfile(BoardProfileId::HIWONDER_P4C5_CAM));
    assert(std::strcmp(board.key, "hiwonder-p4c5-cam") == 0);
    assert(chipGetDramTotalKb() == 768 && CHIP_TOUCH_PINS[0] == 2);
    for (uint8_t gpio = 0; gpio <= CHIP_MAX_GPIO; ++gpio)
        assert(chipIsAbsoluteForbiddenPin(gpio));
    for (auto& entry : Board::pins)
        assert(findBoardPin(board, entry.gpio)->policy == PinPolicy::HARD_FORBIDDEN);
#if FASTBEE_ENABLE_CAMERA
    assert(board.camera && board.camera->owns(28) && board.camera->owns(29));
    assert(!board.camera->owns(50) && !Camera::compiledSlot());
#endif
}
