#pragma once
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <vector>

#include <freertos/task.h>
constexpr int ESP_OK = 0, I2S_GPIO_UNUSED = -1;
using gpio_num_t = int;
using i2s_chan_handle_t = int*;
struct i2s_chan_config_t { int dma_desc_num, dma_frame_num; bool auto_clear; };
struct i2s_std_config_t {
    int clk_cfg, slot_cfg;
    struct { int mclk, din, bclk, ws, dout; } gpio_cfg;
};
#define I2S_CHANNEL_DEFAULT_CONFIG(n, mode) i2s_chan_config_t{}
#define I2S_STD_CLK_DEFAULT_CONFIG(freq) freq
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(size, mode) 1
inline int channelCount = 0;
inline bool blockRelease = false, shortWrite = false;
inline bool failInit = false, failEnable = false, failDelete = false;
inline std::vector<int16_t> framesSent;
inline void (*onWrite)() = nullptr;
inline int i2s_new_channel(i2s_chan_config_t* config, i2s_chan_handle_t* channel, void*) {
    assert(config->dma_desc_num == 3 && config->dma_frame_num == 80 && config->auto_clear);
    assert(!channelCount);
    ++channelCount;
    *channel = &channelCount;
    return ESP_OK;
}
inline int i2s_channel_init_std_mode(i2s_chan_handle_t, i2s_std_config_t* config) {
    assert(config->clk_cfg == 16000 && config->gpio_cfg.bclk == 14 &&
           config->gpio_cfg.ws == 15 && config->gpio_cfg.dout == 16);
    return failInit ? -1 : ESP_OK;
}
inline int i2s_channel_enable(i2s_chan_handle_t) { return failEnable ? -1 : ESP_OK; }
inline int i2s_channel_write(i2s_chan_handle_t, const int16_t* data, size_t n, size_t* sent, int timeout) {
    assert(n == 320 && timeout == 25);
    if (onWrite) onWrite();
    framesSent.insert(framesSent.end(), data, data + n/2);
    *sent = shortWrite ? n/2 : n;
    return ESP_OK;
}
inline int i2s_channel_disable(i2s_chan_handle_t) { return blockRelease ? -1 : ESP_OK; }
inline int i2s_del_channel(i2s_chan_handle_t) {
    assert(channelCount == 1);
    if (failDelete) return -1;
    --channelCount;
    return ESP_OK;
}
