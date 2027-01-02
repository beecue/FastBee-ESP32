// Preserve the exact revision, factory layout, pin policy and application offset checks.
#include "t03_check.inc"
#include "panel.h"
#include "network.h"
#include "esp_random.h"
#include <fcntl.h>
#include <unistd.h>

namespace {
static_assert(CONFIG_ESP_HOSTED_SDIO_SLOT == 1 && CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH == 4);
static_assert(CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ == 40000 && CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6);
static_assert(CONFIG_ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE == Board::c6Reset && Board::c6Reset == 54);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_CMD == Board::cmd && CONFIG_ESP_HOSTED_SDIO_PIN_CLK == Board::clk);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_D0 == Board::data[0] && CONFIG_ESP_HOSTED_SDIO_PIN_D1 == Board::data[1]);
static_assert(CONFIG_ESP_HOSTED_SDIO_PIN_D2 == Board::data[2] && CONFIG_ESP_HOSTED_SDIO_PIN_D3 == Board::data[3]);
#if CONFIG_ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE || CONFIG_ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE || \
    CONFIG_ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP || CONFIG_ESP_HOSTED_HOST_POWER_SAVE_ENABLED || \
    CONFIG_ESP_HOSTED_CLI_ENABLED || CONFIG_ESP_HOSTED_NETWORK_SPLIT_ENABLED || CONFIG_LWIP_IP_FORWARD
#error "JC diagnostics require an isolated transport with no automatic reset or routing"
#endif

// USB only. No echo, replay, settings file or default password.
bool readLine(char* out, size_t capacity, int64_t until) {
    size_t n = 0;
    while (esp_timer_get_time() < until) {
        char c = 0;
        if (read(STDIN_FILENO, &c, 1) != 1) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (!n) continue;
            out[n] = 0;
            return true;
        }
        if (n + 1 >= capacity || c < 32 || c > 126) return false;
        out[n++] = c;
    }
    return false;
}

void panelTask(void*) {
    esp_err_t rc = Jc::beginDisplay({});
    if (rc == ESP_OK) {
        rc = Jc::runTouch();
        if (rc == ESP_ERR_NOT_FOUND) vTaskDelay(pdMS_TO_TICKS(120000));
    }
    const bool released = Jc::stopDisplay();
    std::printf("T05 panel result=%s released=%d\n", esp_err_to_name(rc), released);
    vTaskDelete(nullptr);
}
}  // namespace

extern "C" void app_main() {
    using namespace Jc::Net;
    if (const char* reason = checkStartup(FastBee::getCompiledBoardProfile())) {
        std::printf("FastBee T0%d HOLD %s\n", JC_NETWORK_STAGE, reason);
        return;
    }
    const int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) return;
    char cmd[64]{}, expected[32]{}, combined[64]{};
    std::snprintf(expected, sizeof(expected), "T0%d-SDIO1-C6-%08lx", JC_NETWORK_STAGE,
                  static_cast<unsigned long>(esp_random()));
    std::snprintf(combined, sizeof(combined), "%s-V8-RST5-BL23", expected);
    std::printf("JC UNVERIFIED. Confirm verified wiring and bench only: %s\n"
                "With verified V8 panel ONLY: %s\n", expected, combined);
    std::fflush(stdout);
    const auto until = esp_timer_get_time() + 120 * second;
    if (!readLine(cmd, sizeof(cmd), until)) return;
    bool panel = std::strcmp(cmd, combined) == 0;
    if (!panel && std::strcmp(cmd, expected)) return;
    if (panel && xTaskCreate(panelTask, "jc-panel", 8192, nullptr, 4, nullptr) != pdPASS)
        std::puts("Panel task unavailable.");
    std::puts("Use private local input without logging. One-time AP key (16..32 printable ASCII):");
    std::fflush(stdout);
    char key[33]{};
    if (readLine(key, sizeof(key), until) && apKey(key, std::strlen(key))) run(key, sizeof(key));
    wipe(key, sizeof(key));
    std::puts("JC network session ended. No automatic retry.");
}
