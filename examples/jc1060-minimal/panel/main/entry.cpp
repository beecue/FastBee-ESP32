// The isolated build stages the unchanged T03 preflight before its app_main.
#include "t03_check.inc"
#include "panel.h"
#include "esp_random.h"
#include <fcntl.h>
#include <unistd.h>

namespace {
// A local, one-shot bench interlock, not a board ID or authorization mechanism.
// No control protocol, no persistent selection, no default GPIO pulse on boot.
bool confirmed() {
    const int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    char expected[48];
    const int len = std::snprintf(expected, sizeof(expected), "T0%d-V8-RST5-BL23-%08lx",
                                  JC_STAGE, static_cast<unsigned long>(esp_random()));
    if (len <= 0 || len >= static_cast<int>(sizeof(expected))) return false;
    std::printf("HOLD. Only after V8 panel, GPIO5 reset and active-high GPIO23 are verified: %s\n", expected);
    std::fflush(stdout);
    const int64_t deadline = esp_timer_get_time() + 120000000;
    int matched = 0;
    while (esp_timer_get_time() < deadline) {
        char c;
        if (read(STDIN_FILENO, &c, 1) != 1) {
            vTaskDelay(10);
            continue;
        }
        if (c == '\n' || c == '\r') return matched == len;
        if (matched >= len || c != expected[matched]) return false;
        ++matched;
    }
    return false;
}
}  // namespace

extern "C" void app_main() {
    const auto& profile = FastBee::getCompiledBoardProfile();
    if (const char* reason = checkStartup(profile)) {
        std::printf("FastBee T0%d HOLD %s\n", JC_STAGE, reason);
        return;
    }
    std::printf("FastBee T0%d %s UNVERIFIED rev=302 factory=0x20000 F16R32 reset=%d\n",
                JC_STAGE, profile.key, static_cast<int>(esp_reset_reason()));
    if (!confirmed()) {
        std::puts("HOLD. Panel and touch not started.");
        return;
    }
    esp_err_t result = Jc::beginDisplay({});
    if (result == ESP_OK) {
        std::printf("JD9165 scan running, DRAM8=%lu largest=%lu\n",
                    static_cast<unsigned long>(Budget::dram8Free()),
                    static_cast<unsigned long>(Budget::dram8Largest()));
#if JC_STAGE == 5
        result = Jc::runTouch();
        if (result == ESP_ERR_NOT_FOUND) {
            std::puts("No verified GT911. Display only.");
            vTaskDelay(pdMS_TO_TICKS(120000));
        } else if (result != ESP_OK) {
            std::puts("GT911 timeout or test fault. Ending diagnostic.");
        }
#else
        vTaskDelay(pdMS_TO_TICKS(120000));
#endif
    }
    const bool released = Jc::stopDisplay();
    std::printf("T0%d stop=%s displayReleased=%d\n", JC_STAGE, esp_err_to_name(result), released);
}
