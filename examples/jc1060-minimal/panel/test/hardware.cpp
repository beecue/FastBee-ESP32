// Host only. Exercise both native IDF adapters with failures at each ownership boundary.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
#include <utility>
#define IRAM_ATTR
#define ESP_RETURN_ON_ERROR(call,tag,...) do { int rc = (call); if (rc) return rc; } while (0)
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_IDF_TARGET_ESP32P4 1
#define FASTBEE_BOARD_JC1060P470C 1
#define JC_STAGE 5
using esp_err_t = int;
using BaseType_t = int;
using StaticSemaphore_t = int;
using SemaphoreHandle_t = int*;
using gpio_num_t = int;
using esp_ldo_channel_handle_t = int*;
using esp_lcd_dsi_bus_handle_t = int*;
using esp_lcd_panel_io_handle_t = int*;
using esp_lcd_panel_handle_t = int*;
using esp_lcd_dpi_panel_event_data_t = int;
using i2c_master_bus_handle_t = int*;
using i2c_master_dev_handle_t = int*;
enum { ESP_OK=0, ESP_ERR_INVALID_STATE=1, ESP_ERR_NO_MEM, ESP_FAIL, ESP_ERR_TIMEOUT, ESP_ERR_NOT_FOUND,
       GPIO_NUM_5=5, GPIO_NUM_23=23, GPIO_MODE_OUTPUT, GPIO_MODE_INPUT, GPIO_PULLDOWN_ENABLE,
       LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0=0, LEDC_TIMER_1=1, LEDC_TIMER_10_BIT=10, LEDC_AUTO_CLK,
       MALLOC_CAP_DMA=1, MALLOC_CAP_SPIRAM=2, MALLOC_CAP_8BIT=4, LCD_COLOR_FMT_RGB565=16,
       ESP_CACHE_MSYNC_FLAG_DIR_C2M=1, ESP_CACHE_MSYNC_FLAG_UNALIGNED=2,
       MIPI_DSI_DPI_CLK_SRC_DEFAULT=240, MIPI_DSI_DPI_CLK_SRC_PLL_F240M=240,
       I2C_NUM_0=0, I2C_CLK_SRC_DEFAULT, I2C_ADDR_BIT_LEN_7, pdTRUE=1, pdFALSE=0 };
struct gpio_config_t { uint64_t pin_bit_mask; int mode,pull_down_en; };
struct ledc_timer_config_t { int speed_mode,duty_resolution,timer_num,freq_hz,clk_cfg; bool deconfigure; };
struct ledc_channel_config_t { int gpio_num,channel,speed_mode,timer_sel,duty; };
struct esp_ldo_channel_config_t { int chan_id,voltage_mv; };
struct esp_lcd_dsi_bus_config_t { int num_data_lanes,lane_bit_rate_mbps; };
struct esp_lcd_dbi_io_config_t { int lcd_cmd_bits,lcd_param_bits; };
struct esp_lcd_dpi_panel_config_t {
    int dpi_clk_src,dpi_clock_freq_mhz,in_color_format,out_color_format,num_fbs;
    struct { bool use_dma2d; } flags;
    struct { int h_size,v_size,hsync_pulse_width,hsync_back_porch,hsync_front_porch,
                 vsync_pulse_width,vsync_back_porch,vsync_front_porch; } video_timing;
};
struct esp_lcd_dpi_panel_event_callbacks_t { bool (*on_refresh_done)(int*,int*,void*); };
struct i2c_master_bus_config_t { int i2c_port,sda_io_num,scl_io_num,clk_source,glitch_ignore_cnt; };
struct i2c_device_config_t { int dev_addr_length,device_address,scl_speed_hz; };

static uint16_t fb[1024*600];
static std::string fault;
static int token, timeMs, frames, writes, address, commands, level, lit;
static bool synced;
static std::vector<std::pair<int,int>> pulses;
static int fail(const char* step) { return fault == step ? ESP_FAIL : ESP_OK; }
int64_t esp_timer_get_time() { return int64_t(timeMs)*1000; }
void vTaskDelay(int ticks) { timeMs += ticks; }
int* xSemaphoreCreateBinaryStatic(int* p) { return p; }
void xSemaphoreGiveFromISR(int*,int*) {}
int xSemaphoreTake(int*,int ticks) {
    assert(synced);
    if (!ticks || fail("vsync") || (fail("second") && frames == 1)) return 0;
    ++frames;
    return 1;
}
size_t heap_caps_get_largest_free_block(int caps) { assert(caps==7); return fail("memory")?0:sizeof(fb); }
int gpio_set_level(int pin, int value) {
    assert(!level);
    if (pin == 23) assert(value == 0);
    else { assert(pin == 5); pulses.emplace_back(timeMs,value); }
    return 0;
}
int gpio_set_direction(int pin,int) { assert(pin == 23 || pin == 5); return 0; }
int gpio_hold_en(int pin) { assert(pin == 23); return 0; }
int gpio_hold_dis(int pin) { assert(pin == 23 && !level); return 0; }
int gpio_reset_pin(int pin) { assert(pin == 5); return 0; }
int gpio_config(gpio_config_t* c) { assert(c->pin_bit_mask==(1ULL<<23) && !level); return 0; }
int ledc_timer_config(ledc_timer_config_t* c) {
    assert(c->timer_num == 1);
    if (!c->deconfigure) assert(c->freq_hz==20000 && c->duty_resolution==10);
    return c->deconfigure ? 0 : fail("timer");
}
int ledc_channel_config(ledc_channel_config_t* c) {
    assert(c->gpio_num==23 && c->channel==0 && c->timer_sel==1 && !c->duty);
    return fail("pwm");
}
int ledc_set_duty_and_update(int,int,int d,int) {
    if (d) { assert(synced && frames >= 2); ++lit; }
    level=d;
    return 0;
}
int ledc_stop(int,int,int idle) { assert(!idle); level=0; return 0; }
int ledc_timer_pause(int,int) { return 0; }
static int take(const char* stage,int** out) { if (fail(stage)) return ESP_FAIL; *out=&token; return 0; }
int esp_ldo_acquire_channel(esp_ldo_channel_config_t* c,int** out) {
    assert(c->chan_id==3 && c->voltage_mv==2500); return take("phy",out);
}
int esp_lcd_new_dsi_bus(esp_lcd_dsi_bus_config_t* c,int** out) {
    assert(c->num_data_lanes==2 && c->lane_bit_rate_mbps==750); return take("bus",out);
}
int esp_lcd_new_panel_io_dbi(int*,esp_lcd_dbi_io_config_t* c,int** out) {
    assert(c->lcd_cmd_bits==8 && c->lcd_param_bits==8); return take("io",out);
}
int esp_lcd_new_panel_dpi(int*,esp_lcd_dpi_panel_config_t* c,int** out) {
    const auto& t=c->video_timing;
    assert(c->num_fbs==1 && !c->flags.use_dma2d && c->dpi_clock_freq_mhz==52 && c->dpi_clk_src==240);
    assert(c->in_color_format==16 && c->out_color_format==16 && t.h_size==1024 && t.v_size==600);
    assert(t.hsync_pulse_width==24 && t.hsync_back_porch==136 && t.hsync_front_porch==160);
    assert(t.vsync_pulse_width==2 && t.vsync_back_porch==21 && t.vsync_front_porch==12);
    return take("panel",out);
}
int esp_lcd_dpi_panel_get_frame_buffer(int*,int n,void** p,void** end) {
    assert(n==1 && !end); *p=fb; return fail("fb");
}
int esp_lcd_panel_io_tx_param(int*,unsigned cmd,const uint8_t* p,int n) {
    assert(pulses.size()==3 && timeMs>=135 && n<=14);
    if (++commands==59) assert(cmd==0x3a && *p==0x55);
    if (commands==61) assert(cmd==0x29 && timeMs==255);
    return fail("command");
}
int esp_cache_msync(void* p,int n,int flags) {
    assert(commands==61 && p==fb && n==sizeof(fb) && flags==3);
    synced=!fail("cache"); return fail("cache");
}
int esp_lcd_dpi_panel_register_event_callbacks(int*,esp_lcd_dpi_panel_event_callbacks_t* c,void*) {
    assert(synced && c->on_refresh_done); return fail("callback");
}
int esp_lcd_panel_init(int*) { assert(synced && !level); return fail("scan"); }
int esp_lcd_panel_del(int*) { return fail("release"); }
int esp_lcd_panel_io_del(int*) { return 0; }
int esp_lcd_del_dsi_bus(int*) { return 0; }
int esp_ldo_release_channel(int*) { return 0; }

int i2c_new_master_bus(i2c_master_bus_config_t* c,int** out) {
    assert(c->sda_io_num==7 && c->scl_io_num==8); return take("i2c",out);
}
int i2c_master_bus_add_device(int*,i2c_device_config_t* c,int** out) {
    assert(c->scl_speed_hz==100000 && (c->device_address==0x5d || c->device_address==0x14));
    address=c->device_address; return take("address",out);
}
int i2c_master_bus_rm_device(int*) { return fail("remove"); }
int i2c_del_master_bus(int*) { return 0; }
int i2c_master_transmit_receive(int*,const uint8_t* p,int len,uint8_t* data,size_t n,int timeout) {
    assert(len==2 && n<=32 && timeout==35);
    const int reg=p[0]*256+p[1];
    if (reg==0x8140) {
        uint8_t id[]={ '9','1','1',0,0,0,0,4,88,2 };
        if (fail("identity") || (fail("alternate") && address==0x5d)) id[0]='8';
        assert(n==sizeof(id)); std::memcpy(data,id,n);
    } else if (reg==0x814e) {
        return ESP_FAIL;
    } else {
        uint8_t config[186]={1,0,4,88,2,5};
        config[184]=uint8_t(fail("config") ? 0 : -100);
        assert(reg>=0x8047 && reg+n<=0x8101);
        std::memcpy(data,config+(reg-0x8047),n);
    }
    return 0;
}
int i2c_master_transmit(int*,const uint8_t* p,int len,int timeout) {
    assert(len==3 && !p[2] && timeout==35);
    assert((p[0]==0x80 && p[1]==0x40) || (p[0]==0x81 && p[1]==0x4e));
    ++writes;
    return fail("mode");
}

#include "display.cpp"
// The real firmware uses separate translation units for the DSI and I2C owners.
#define bus touchBusForHost
#include "touch.cpp"
#undef bus

int main() {
    for (auto name : {"memory","timer","pwm","phy","bus","io","panel","fb","command","cache",
                      "callback","scan","vsync","second",""}) {
        timeMs=frames=commands=lit=0;
        synced=false;
        pulses.clear();
        fault=name;
        const int rc=Jc::beginDisplay({});
        if (*name) assert(rc && lit==0);
        else {
            assert(!rc && commands==61 && lit==8 && level==379 && frames==2);
            assert((pulses==std::vector<std::pair<int,int>>{{0,1},{5,0},{15,1}}));
            assert(Jc::illuminate(false)==0 && !level && !Jc::illuminate(true) && level==379);
            fault="release";
            assert(!Jc::stopDisplay() && !level);
            assert(Jc::beginDisplay({})==ESP_ERR_INVALID_STATE);
            fault="";
        }
        assert(Jc::stopDisplay() && Jc::stopDisplay() && !level);
    }
    std::puts("14 startup faults fail dark, reset/panel/PWM parameters, two refreshes and retained cleanup OK");
    for (auto name : {"i2c","address","identity","config","mode","alternate","remove",""}) {
        fault=name;
        writes=timeMs=0;
        const auto rc=Jc::runTouch();
        if (fault=="remove") {
            assert(rc==ESP_ERR_INVALID_STATE);
            fault="";
            assert(Jc::closeTouch());
        } else if (fault=="alternate" || fault.empty()) {
            assert(rc==ESP_ERR_TIMEOUT && writes==2 && timeMs>=2000 && timeMs<2100);
            assert(address==(fault.empty()?0x5d:0x14));
        } else if (fault=="mode") assert(rc==ESP_FAIL && writes==1);
        else assert(rc && !writes);
    }
    std::puts("GT911 ownership, both addresses, identity/config rejection, bounded I/O loss and release OK");
}
