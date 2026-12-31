#include "Telemetry.h"

#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#if FASTBEE_ROS_STANDALONE_RAM_MB
#include <esp_psram.h>
#endif

namespace {
using namespace FastBee::Robot;
using namespace FastBee::Robot::Standalone;

constexpr uart_port_t port = UART_NUM_2;
constexpr gpio_num_t tx = GPIO_NUM_43;
constexpr gpio_num_t rx = GPIO_NUM_44;
constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr size_t ioLimit = 2 * 512 + 32;  // XRCE MTU plus worst case escaping and framing.
static_assert(CONFIG_FREERTOS_HZ == 1000 && CONFIG_ESP_MAIN_TASK_STACK_SIZE >= 16384);

struct Board {
    Telemetry telemetry;
    bool leased = false;
    bool quarantined = false;
    bool routed = false;
};

bool owned(void* context) {
    const auto& b = *static_cast<const Board*>(context);
    return b.leased && !b.quarantined && uart_is_driver_installed(port);
}

bool release(void* context) {
    auto& b = *static_cast<Board*>(context);
    if (!b.leased) return !b.quarantined;
    b.leased = false;
    // Never uninstall a console driver or another owner's port.
    if (!uart_is_driver_installed(port)) {
        b.quarantined = true;
        return false;
    }
    bool ok = uart_wait_tx_done(port, pdMS_TO_TICKS(40)) == ESP_OK;
    if (uart_driver_delete(port) != ESP_OK) ok = false;
    if (b.routed) {
        if (gpio_reset_pin(tx) != ESP_OK) ok = false;
        if (gpio_reset_pin(rx) != ESP_OK) ok = false;
        b.routed = false;
    }
    b.quarantined = !ok;
    return ok;
}

bool acquire(void* context) {
    auto& b = *static_cast<Board*>(context);
    if (b.quarantined || b.leased || uart_is_driver_installed(port) ||
        uart_is_driver_installed(UART_NUM_0)) return false;
    uart_config_t params{};
    params.baud_rate = baud;
    params.data_bits = UART_DATA_8_BITS;
    params.parity = UART_PARITY_DISABLE;
    params.stop_bits = UART_STOP_BITS_1;
    params.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    params.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(port, 2048, 0, 0, nullptr, 0) != ESP_OK) return false;
    b.leased = true;
    if (uart_param_config(port, &params) == ESP_OK) {
        b.routed = true;
        if (uart_set_pin(port, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK &&
            uart_flush_input(port) == ESP_OK) return true;
    }
    release(context);
    return false;
}

size_t readFrame(void* context, uint8_t* dst, size_t n, uint32_t timeoutMs) {
    if (!owned(context) || !dst || n > ioLimit) return SIZE_MAX;
    if (!n) return 0;
    // Wait for one byte only. IDF otherwise applies the timeout to each ring-buffer fragment.
    const int first = uart_read_bytes(port, dst, 1, pdMS_TO_TICKS(timeoutMs));
    if (first < 0) return SIZE_MAX;
    if (!first || n == 1) return size_t(first);
    const int rest = uart_read_bytes(port, dst + 1, n - 1, 0);
    return rest < 0 ? SIZE_MAX : 1 + size_t(rest);
}

size_t writeFrame(void* context, const uint8_t* src, size_t n, uint32_t timeoutMs) {
    if (!owned(context) || !src || n > ioLimit) return 0;
    const TickType_t start = xTaskGetTickCount();
    size_t sent = 0;
    while (sent < n) {
        const int count = uart_tx_chars(port, reinterpret_cast<const char*>(src + sent), n - sent);
        if (count < 0) return sent;
        sent += size_t(count);
        if (sent == n || xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeoutMs)) break;
        vTaskDelay(1);
    }
    return sent;
}

bool sample(void* context, const MicroRosMapping& m, MicroRosSample& out) {
    return static_cast<Board*>(context)->telemetry.sample(m, out, esp_timer_get_time(),
                                                          heap_caps_get_free_size(internal));
}

bool hardwareMatches() {
    uint32_t flash = 0;
    if (esp_flash_get_physical_size(nullptr, &flash) != ESP_OK) return false;
    uint32_t ram = 0;
#if FASTBEE_ROS_STANDALONE_RAM_MB
    if (!esp_psram_is_initialized()) return false;
    ram = esp_psram_get_size();
#endif
    return matches(flash, ram, FASTBEE_ROS_STANDALONE_RAM_MB << 20);
}

bool resourcesReady() {
    return memoryReady(heap_caps_get_free_size(internal), heap_caps_get_largest_free_block(internal));
}
}  // namespace

extern "C" void app_main() {
    using namespace FastBee::Robot;
    if (!hardwareMatches() || !resourcesReady()) return;
    static Board board;
    MicroRosHooks hooks;
    hooks.context = &board;
    hooks.sample = sample;
    auto& s = hooks.serial;
    s.kind = MicroRosSerial::Kind::Uart;
    s.controller = port;
    s.baud = Standalone::baud;
    s.exclusive = true;
    s.sharesConsole = false;
    s.sharesLogs = false;
    s.acquire = acquire;
    s.owned = owned;
    s.release = release;
    s.read = readFrame;
    s.write = writeFrame;
    auto& client = microRosClient();
    if (!client.start(Standalone::config(), hooks)) return;
    while (!board.quarantined && resourcesReady() && uxTaskGetStackHighWaterMark(nullptr) >= 2048) {
        client.tick();
        if (!std::strcmp(client.status().state, "blocked")) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    client.stop();
}
