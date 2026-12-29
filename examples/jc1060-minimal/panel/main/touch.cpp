#include "panel.h"
#include "gesture.h"
#include "camera/boards/Jc1060P470C.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdio>
#include <initializer_list>

namespace Jc {
namespace {
using Board = FastBee::Camera::Boards::Jc1060P470C;
static_assert(Board::sda == 7 && Board::scl == 8 && CONFIG_FREERTOS_HZ == 1000);

// The diagnostic has one task, one I2C owner and no audio/RTC/camera client.
i2c_master_bus_handle_t bus;
i2c_master_dev_handle_t device;

bool readReg(uint16_t reg, uint8_t* bytes, size_t length) {
    const uint8_t pointer[] = {uint8_t(reg >> 8), uint8_t(reg)};
    return length && length <= 32 &&
        i2c_master_transmit_receive(device, pointer, sizeof(pointer), bytes, length, 35) == ESP_OK;
}

bool clearReady() {
    const uint8_t ack[] = {uint8_t(statusReg >> 8), uint8_t(statusReg), 0};
    return i2c_master_transmit(device, ack, sizeof(ack), 35) == ESP_OK;
}

bool identify() {
    uint8_t id[10]{}, config[configBytes]{};
    if (!readReg(productReg, id, sizeof(id)) || std::memcmp(id, "911", 4)) return false;
    for (int i = 0; i < configBytes; i += 32) {
        const int n = (configBytes-i < 32) ? configBytes-i : 32;
        if (!readReg(configReg+i, config+i, n)) return false;
    }
    return validController(id, config);
}

esp_err_t openTouch() {
    if (bus || device) return ESP_ERR_INVALID_STATE;
    i2c_master_bus_config_t pins{};
    pins.i2c_port = I2C_NUM_0;
    pins.sda_io_num = static_cast<gpio_num_t>(Board::sda);
    pins.scl_io_num = static_cast<gpio_num_t>(Board::scl);
    pins.clk_source = I2C_CLK_SRC_DEFAULT;
    pins.glitch_ignore_cnt = 7;
    esp_err_t err = i2c_new_master_bus(&pins, &bus);
    if (err != ESP_OK) return err;
    for (auto address : {0x5d, 0x14}) {
        i2c_device_config_t cfg{};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = address;
        cfg.scl_speed_hz = 100000;
        err = i2c_master_bus_add_device(bus, &cfg, &device);
        if (err != ESP_OK) return err;
        if (identify()) {
            // Volatile coordinate mode and ready acknowledgement only. Never write configuration.
            const uint8_t mode[] = {0x80, 0x40, 0};
            if (i2c_master_transmit(device, mode, sizeof(mode), 35) != ESP_OK || !clearReady()) return ESP_FAIL;
            std::printf("GT911 0x%02x 1024x600 polling\n", address);
            return ESP_OK;
        }
        if (i2c_master_bus_rm_device(device) != ESP_OK) return ESP_FAIL;
        device = nullptr;
    }
    return ESP_ERR_NOT_FOUND;
}

bool closeTouch() {
    if (device && i2c_master_bus_rm_device(device) != ESP_OK) return false;
    device = nullptr;
    if (bus && i2c_del_master_bus(bus) != ESP_OK) return false;
    bus = nullptr;
    return true;
}

uint32_t nowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

esp_err_t exercise() {
    Gesture state;
    const uint32_t start = nowMs();
    uint32_t lastGood = start;
    state.activity = start;
    while (nowMs()-start < 300000) {
        vTaskDelay(16);
        uint8_t status = 0, point[8]{};
        bool ok = readReg(statusReg, &status, 1);
        const unsigned count = status & 15;
        const bool ready = status & 0x80;
        if (ok && ready && count == 1) ok = readReg(statusReg+1, point, sizeof(point));
        if (ok && ready) ok = clearReady();
        const uint32_t now = nowMs();
        if (!ok) {
            state.cancel();
            if (now - lastGood >= 2000) return ESP_ERR_TIMEOUT;
            continue;
        }
        lastGood = now;
        const Action action = ready ?
            state.sample(count, point[0], {le16(point+1), le16(point+3)}, now) : state.idle(now);
        if (action == Action::Sleep || action == Action::Wake) {
            if (illuminate(action == Action::Wake) != ESP_OK) return ESP_FAIL;
        } else if (action == Action::Redraw || action == Action::Finished) {
            if (draw(state.chart) != ESP_OK) return ESP_FAIL;
            std::printf("GT911 rotation=%u hits=%03x\n", state.chart.rotation, unsigned(state.chart.hits));
            if (action == Action::Finished) {
                vTaskDelay(3000);
                return ESP_OK;
            }
        }
    }
    return ESP_ERR_TIMEOUT;
}
}  // namespace

esp_err_t runTouch() {
    esp_err_t result = openTouch();
    if (result == ESP_OK) result = exercise();
    if (!closeTouch()) return ESP_ERR_INVALID_STATE;
    return result;
}
}  // namespace Jc
