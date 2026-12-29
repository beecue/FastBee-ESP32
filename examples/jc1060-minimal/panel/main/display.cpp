#include "panel.h"
#include "camera/boards/Jc1060P470C.h"
#include "screen/JcJd9165Init.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace Jc {
namespace {
using Board = FastBee::Camera::Boards::Jc1060P470C;
constexpr auto reset = GPIO_NUM_5;
constexpr auto light = GPIO_NUM_23;
constexpr auto speed = LEDC_LOW_SPEED_MODE;
constexpr auto channel = LEDC_CHANNEL_0;
static_assert(Board::lcdReset == reset && Board::backlight == light);
static_assert(Board::width == width && Board::height == height && CONFIG_FREERTOS_HZ == 1000);
static_assert(MIPI_DSI_DPI_CLK_SRC_DEFAULT == MIPI_DSI_DPI_CLK_SRC_PLL_F240M);

// Only app_main owns this display. ISR storage outlives every driver handle.
esp_ldo_channel_handle_t phy;
esp_lcd_dsi_bus_handle_t bus;
esp_lcd_panel_io_handle_t io;
esp_lcd_panel_handle_t panel;
uint16_t* pixels;
StaticSemaphore_t storage;
SemaphoreHandle_t refresh;
bool lightOwned, held, timerOwned, pwm, resetOwned, scanning;

bool IRAM_ATTR refreshed(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void*) {
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(refresh, &wake);
    return wake == pdTRUE;
}

esp_err_t blankAndClaim() {
    lightOwned = true;
    ESP_RETURN_ON_ERROR(gpio_set_level(light, 0), "JC", "blank");
    ESP_RETURN_ON_ERROR(gpio_set_direction(light, GPIO_MODE_OUTPUT), "JC", "light output");
    ESP_RETURN_ON_ERROR(gpio_hold_en(light), "JC", "hold");
    held = true;
    ledc_timer_config_t timer{};
    timer.speed_mode = speed;
    timer.duty_resolution = LEDC_TIMER_10_BIT;
    timer.timer_num = LEDC_TIMER_1;
    timer.freq_hz = 20000;
    timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), "JC", "timer");
    timerOwned = true;
    ledc_channel_config_t config{};
    config.gpio_num = light;
    config.channel = channel;
    config.speed_mode = speed;
    config.timer_sel = timer.timer_num;
    config.duty = 0;
    ESP_RETURN_ON_ERROR(ledc_channel_config(&config), "JC", "pwm");
    pwm = true;
    ESP_RETURN_ON_ERROR(ledc_set_duty_and_update(speed, channel, 0, 0), "JC", "blank pwm");
    ESP_RETURN_ON_ERROR(gpio_hold_dis(light), "JC", "unhold");
    held = false;
    return ESP_OK;
}

esp_err_t commands() {
    resetOwned = true;
    ESP_RETURN_ON_ERROR(gpio_set_level(reset, 1), "JC", "preset");
    ESP_RETURN_ON_ERROR(gpio_set_direction(reset, GPIO_MODE_OUTPUT), "JC", "reset output");
    vTaskDelay(5);
    ESP_RETURN_ON_ERROR(gpio_set_level(reset, 0), "JC", "reset low");
    vTaskDelay(10);
    ESP_RETURN_ON_ERROR(gpio_set_level(reset, 1), "JC", "reset high");
    vTaskDelay(120);
    for (const auto& c : FastBee::Screen::kJcNewPanelInit) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, c.command, c.bytes, c.length), "JC", "DCS");
        if (c.delayMs) vTaskDelay(c.delayMs);
    }
    return ESP_OK;
}
}  // namespace

esp_err_t draw(const Chart& chart) {
    if (!pixels || chart.rotation > 3) return ESP_ERR_INVALID_STATE;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) pixels[y*width+x] = chart.pixel({x, y});
        if ((y & 63) == 63) vTaskDelay(1);
    }
    return esp_cache_msync(pixels, frameBytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

esp_err_t illuminate(bool on) {
    if (!pwm || (on && !scanning)) return ESP_ERR_INVALID_STATE;
    if (!on) return ledc_set_duty_and_update(speed, channel, 0, 0);
    for (unsigned step = 1; step <= steps; ++step) {
        ESP_RETURN_ON_ERROR(ledc_set_duty_and_update(speed, channel, duty(30, step), 0), "JC", "fade");
        vTaskDelay(16);
    }
    return ESP_OK;
}

esp_err_t beginDisplay(const Chart& chart) {
    if (lightOwned || panel || phy || bus || io || timerOwned || resetOwned) return ESP_ERR_INVALID_STATE;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT) < frameBytes)
        return ESP_ERR_NO_MEM;
    ESP_RETURN_ON_ERROR(blankAndClaim(), "JC", "backlight");
    esp_ldo_channel_config_t supply{};
    supply.chan_id = 3;
    supply.voltage_mv = 2500;
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&supply, &phy), "JC", "PHY");
    esp_lcd_dsi_bus_config_t lanes{};
    lanes.num_data_lanes = 2;
    lanes.lane_bit_rate_mbps = 750;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&lanes, &bus), "JC", "DSI");
    esp_lcd_dbi_io_config_t dbi{};
    dbi.lcd_cmd_bits = dbi.lcd_param_bits = 8;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), "JC", "DBI");
    esp_lcd_dpi_panel_config_t dpi{};
    dpi.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
    dpi.dpi_clock_freq_mhz = 52;
    dpi.in_color_format = dpi.out_color_format = LCD_COLOR_FMT_RGB565;
    dpi.num_fbs = 1;
    dpi.flags.use_dma2d = false;
    auto& t = dpi.video_timing;
    t.h_size = width;
    t.v_size = height;
    t.hsync_pulse_width = 24;
    t.hsync_back_porch = 136;
    t.hsync_front_porch = 160;
    t.vsync_pulse_width = 2;
    t.vsync_back_porch = 21;
    t.vsync_front_porch = 12;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), "JC", "DPI");
    void* fb = nullptr;
    // IDF 5.5.4 consumes a trailing variadic pointer even when fb_num == 1.
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &fb, static_cast<void**>(nullptr)),
                        "JC", "frame");
    if (!fb) return ESP_ERR_NO_MEM;
    pixels = static_cast<uint16_t*>(fb);
    ESP_RETURN_ON_ERROR(commands(), "JC", "JD9165");
    ESP_RETURN_ON_ERROR(draw(chart), "JC", "first frame");
    refresh = xSemaphoreCreateBinaryStatic(&storage);
    if (!refresh) return ESP_ERR_NO_MEM;
    esp_lcd_dpi_panel_event_callbacks_t callbacks{};
    callbacks.on_refresh_done = refreshed;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, nullptr), "JC", "vsync");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), "JC", "scan");
    // Discard any pre-start interrupt and require two distinct post-start completions.
    xSemaphoreTake(refresh, 0);
    if (!xSemaphoreTake(refresh, 200) || !xSemaphoreTake(refresh, 200)) return ESP_ERR_TIMEOUT;
    scanning = true;
    return illuminate(true);
}

bool stopDisplay() {
    scanning = false;
    if (pwm && ledc_stop(speed, channel, 0) != ESP_OK) return false;
    pwm = false;
    if (lightOwned) {
        gpio_config_t inactive{};
        inactive.pin_bit_mask = 1ULL << light;
        inactive.mode = GPIO_MODE_INPUT;
        inactive.pull_down_en = GPIO_PULLDOWN_ENABLE;
        if (gpio_config(&inactive) != ESP_OK || (held && gpio_hold_dis(light) != ESP_OK)) return false;
        held = lightOwned = false;
    }
    if (timerOwned) {
        ledc_timer_config_t timer{};
        timer.speed_mode = speed;
        timer.timer_num = LEDC_TIMER_1;
        timer.deconfigure = true;
        if (ledc_timer_pause(speed, LEDC_TIMER_1) != ESP_OK || ledc_timer_config(&timer) != ESP_OK) return false;
        timerOwned = false;
    }
    if (panel && esp_lcd_panel_del(panel) != ESP_OK) return false;
    panel = nullptr;
    pixels = nullptr;
    if (io && esp_lcd_panel_io_del(io) != ESP_OK) return false;
    io = nullptr;
    if (bus && esp_lcd_del_dsi_bus(bus) != ESP_OK) return false;
    bus = nullptr;
    if (resetOwned && gpio_reset_pin(reset) != ESP_OK) return false;
    resetOwned = false;
    if (phy && esp_ldo_release_channel(phy) != ESP_OK) return false;
    phy = nullptr;
    return true;
}
}  // namespace Jc
