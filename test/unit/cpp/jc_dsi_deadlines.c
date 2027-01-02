// Host-only LL register and monotonic clock doubles for the staged IDF patch.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CONFIG_IDF_TARGET_ESP32P4 1
#define CONFIG_ESP32P4_REV_MIN_301 1
#define CONFIG_FREERTOS_HZ 1000
typedef enum { ESP_OK, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_ARG } esp_err_t;
typedef enum { MIPI_DSI_DT_DCS_SHORT_WRITE_0 = 0x05, MIPI_DSI_DT_DCS_SHORT_WRITE_1 = 0x15,
               MIPI_DSI_DT_DCS_LONG_WRITE = 0x39 } mipi_dsi_data_type_t;
typedef struct {
    bool powered;
    struct { bool gen_buff_cmd_full, gen_buff_pld_full; } cmd_pkt_status;
    unsigned pll_at, lanes_at, payload_at, header_at, cmd_empty_at, data_empty_at;
    unsigned limit, words, headers;
    uint32_t data[4];
    uint8_t high, low, type;
} Host;
typedef Host *mipi_dsi_host_soc_handle_t;
typedef struct {
    struct { Host *host; } hal;
    bool jc_dbi_closed;
    bool jc_dbi_started;
} esp_lcd_dsi_bus_t;

static uint64_t clock_us;
static unsigned ticks, busy_us, wake_latency;
static bool stalled;
static int64_t esp_timer_get_time(void) { return (int64_t)clock_us; }
static void vTaskDelay(unsigned delay) {
    assert(delay == 1 && ticks < 102);
    ++ticks;
    if (!stalled) clock_us += 1000 + wake_latency;
}
static bool mipi_dsi_phy_ll_is_pll_locked(Host *h) { return ticks >= h->pll_at; }
static bool mipi_dsi_phy_ll_are_lanes_stopped(Host *h, unsigned n) { return n == 2 && ticks >= h->lanes_at; }
static bool mipi_dsi_host_ll_gen_is_write_fifo_full(Host *h) {
    return ticks < h->payload_at || h->words >= h->limit;
}
static bool mipi_dsi_host_ll_gen_is_cmd_fifo_full(Host *h) { return ticks < h->header_at; }
static bool mipi_dsi_host_ll_gen_is_cmd_fifo_empty(Host *h) {
    if (busy_us) {
        --busy_us;
        ++clock_us;
        return false;
    }
    return ticks >= h->cmd_empty_at;
}
static bool mipi_dsi_host_ll_gen_is_write_fifo_empty(Host *h) { return ticks >= h->data_empty_at; }
static void mipi_dsi_host_ll_power_on_off(Host *h, bool on) { assert(h->powered && !on); h->powered = on; }
static void mipi_dsi_host_ll_gen_write_payload_fifo(Host *h, uint32_t data) {
    assert(h->powered && !h->headers && h->words < 4);
    h->data[h->words++] = data;
}
static void mipi_dsi_host_ll_gen_set_packet_header(Host *h, uint8_t vc, mipi_dsi_data_type_t type,
                                                   uint8_t high, uint8_t low) {
    assert(h->powered && vc == 0 && !h->headers);
    ++h->headers;
    h->type = type;
    h->high = high;
    h->low = low;
}

#include "jc1060-dsi-5.5.4.inc"

static esp_lcd_dsi_bus_t fresh(Host *h) {
    memset(h, 0, sizeof(*h));
    h->powered = true;
    h->limit = 4;
    ticks = busy_us = wake_latency = 0;
    stalled = false;
    clock_us = 42000;
    return (esp_lcd_dsi_bus_t){{h}, false, false};
}

int main(void) {
    Host host;
    esp_lcd_dsi_bus_t bus = fresh(&host);
    host.pll_at = 90;
    host.lanes_at = 99;
    assert(jc_dsi_wait_phy(&bus, 2) == ESP_OK && ticks == 99);
    for (unsigned stage = 0; stage < 3; ++stage) {
        bus = fresh(&host);
        host.pll_at = stage == 0 ? 101 : 99;
        host.lanes_at = 101;
        stalled = stage == 2;
        assert(jc_dsi_wait_phy(&bus, 2) == ESP_ERR_TIMEOUT && ticks == (stalled ? 101U : 100U));
        assert(host.words == 0 && host.headers == 0);
    }

    const uint8_t payload[] = {0xff, 0xe7, 0x80, 0xa0, 0x81, 0, 51, 52, 53, 54, 55, 56, 57, 0xfa};
    // Host FIFOs already empty, but a downstream buffer is still full.
    for (unsigned flags = 1; flags <= 3; ++flags) {
        bus = fresh(&host);
        host.cmd_pkt_status.gen_buff_cmd_full = flags & 1;
        host.cmd_pkt_status.gen_buff_pld_full = flags & 2;
        const uint8_t unlock[] = {0x49, 0x61, 0x02, 0};
        assert(jc_dsi_write(&bus, 0, 8, 8, 0xf7, unlock, 4) == ESP_ERR_TIMEOUT);
        assert(ticks == 20 && !host.powered && host.headers == 1 && host.words == 2);
        assert(host.data[0] == 0x026149f7 && host.data[1] == 0 && host.type == 0x39 && host.low == 5);
        assert(jc_dsi_begin_scan(&bus) == ESP_ERR_INVALID_STATE);
    }
    // A short hardware drain must not require a scheduler round-trip.
    bus = fresh(&host);
    busy_us = 45;
    wake_latency = 22000;
    assert(jc_dsi_write(&bus, 0, 8, 8, 0xf7, payload, 4) == ESP_OK);
    assert(!ticks && host.headers == 1 && clock_us == 42045);
    bus = fresh(&host);
    busy_us = 90;
    wake_latency = 22000;
    assert(jc_dsi_write(&bus, 0, 8, 8, 0xf7, payload, 4) == ESP_ERR_TIMEOUT);
    assert(ticks == 1 && !host.powered && host.headers == 1);
    for (unsigned n = 1; n <= sizeof(payload); ++n) {
        bus = fresh(&host);
        assert(jc_dsi_write(&bus, 0, 8, 8, 0xab, payload, n) == ESP_OK && !ticks);
        assert(host.headers == 1 && host.powered);
        if (n == 1) {
            assert(host.words == 0 && host.type == 0x15 && host.low == 0xab && host.high == 0xff);
        } else {
            assert(host.words == (n + 4) / 4 && host.type == 0x39 && host.low == n + 1 && host.high == 0);
            for (unsigned i = 0; i < host.words * 4; ++i) {
                uint8_t byte = (uint8_t)(host.data[i / 4] >> (8 * (i % 4)));
                assert(byte == (!i ? 0xab : i <= n ? payload[i - 1] : 0));
            }
        }
        assert(jc_dsi_begin_scan(&bus) == ESP_OK);
        assert(jc_dsi_write(&bus, 0, 8, 8, 0xab, payload, n) == ESP_ERR_INVALID_STATE);
        assert(jc_dsi_begin_scan(&bus) == ESP_ERR_INVALID_STATE && host.powered);
    }
    bus = fresh(&host);
    assert(jc_dsi_write(&bus, 0, 8, 8, -1, payload, 1) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 0, 8, 8, 2, NULL, 1) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 0, 8, 8, 2, payload, 15) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 1, 8, 8, 2, payload, 1) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 0, 16, 8, 2, payload, 1) == ESP_ERR_INVALID_ARG);
    assert(!host.headers && !host.words);
    assert(jc_dsi_write(&bus, 0, 8, 8, 2, NULL, 0) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 0, 8, 8, 1, payload, 0) == ESP_ERR_INVALID_ARG);
    assert(jc_dsi_write(&bus, 0, 8, 8, 1, NULL, 0) == ESP_OK);
    assert(host.type == 0x05 && host.low == 1 && !host.high && !host.words && host.headers == 1);
    assert(jc_dsi_write(&bus, 0, 8, 8, 1, NULL, 0) == ESP_ERR_INVALID_STATE);
    host.headers = 0;
    assert(jc_dsi_write(&bus, 0, 8, 8, 1, payload, 1) == ESP_OK && host.type == 0x15);
    for (unsigned phase = 0; phase < 2; ++phase) {
        bus = fresh(&host);
        if (phase) host.cmd_empty_at = 1000;
        else host.header_at = 1000;
        assert(jc_dsi_write(&bus, 0, 8, 8, 1, NULL, 0) == ESP_ERR_TIMEOUT);
        assert(!host.powered && jc_dsi_begin_scan(&bus) == ESP_ERR_INVALID_STATE);
    }
    for (unsigned stage = 0; stage < 7; ++stage) {
        bus = fresh(&host);
        clock_us = UINT64_MAX - 6000;
        host.payload_at = 7;
        host.header_at = 13;
        host.cmd_empty_at = 18;
        host.data_empty_at = 19;
        if (stage < 4) host.limit = stage;
        if (stage == 4) host.header_at = 21;
        if (stage == 5) host.cmd_empty_at = 21;
        if (stage == 6) host.data_empty_at = 21;
        assert(jc_dsi_write(&bus, 0, 8, 8, 0x13, payload, 14) == ESP_ERR_TIMEOUT && ticks == 20);
        assert(!host.powered && host.words == (stage < 4 ? stage : 4U) && host.headers == (stage > 4));
        assert(jc_dsi_begin_scan(&bus) == ESP_ERR_INVALID_STATE);
        assert(jc_dsi_write(&bus, 0, 8, 8, 0x13, payload, 14) == ESP_ERR_INVALID_STATE);
    }
    bus = fresh(&host);
    stalled = true;
    host.header_at = 40;
    assert(jc_dsi_write(&bus, 0, 8, 8, 0x11, payload, 1) == ESP_ERR_TIMEOUT && ticks == 21);
    return 0;
}
