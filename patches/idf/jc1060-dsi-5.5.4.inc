// FastBee JC1060 New Panel, ESP-IDF 5.5.4 only. Included privately after
// esp_lcd_dsi_bus_t in a temporary copy of esp_lcd. Only the screen task may
// send DBI commands, before DPI starts. No transport worker or late callback.
#if !CONFIG_IDF_TARGET_ESP32P4 || !CONFIG_ESP32P4_REV_MIN_301 || CONFIG_FREERTOS_HZ != 1000
#error "Unexpected JC1060 DSI target, revision or scheduler tick"
#endif

// Use the device's monotonic microsecond clock. The poll caps also prevent
// endless retries if the time source stalls. One tick is 1 ms on this build.
static inline esp_err_t jc_dsi_wait_phy(esp_lcd_dsi_bus_t *bus, unsigned lanes)
{
    if (lanes != 2) return ESP_ERR_INVALID_ARG;
    const uint64_t start = (uint64_t)esp_timer_get_time();
    for (unsigned poll = 0; poll < 101; ++poll) {
        if ((uint64_t)esp_timer_get_time() - start >= 100000U) break;
        if (mipi_dsi_phy_ll_is_pll_locked(bus->hal.host) &&
            mipi_dsi_phy_ll_are_lanes_stopped(bus->hal.host, lanes)) return ESP_OK;
        vTaskDelay(1);
    }
    return ESP_ERR_TIMEOUT;
}

typedef enum { JC_DSI_PAYLOAD, JC_DSI_HEADER, JC_DSI_DRAIN } jc_dsi_wait_t;

static inline bool jc_dsi_fifo_ready(esp_lcd_dsi_bus_t *bus, jc_dsi_wait_t phase, uint64_t start)
{
    mipi_dsi_host_soc_handle_t host = bus->hal.host;
    // A short LP packet normally clears within a fraction of a tick. Avoid
    // descheduling the screen worker on every header. Never spin past the
    // first 80 us of the command, even if several payload words are busy.
    for (unsigned spins = 0, sleeps = 0; sleeps < 21;) {
        const uint64_t elapsed = (uint64_t)esp_timer_get_time() - start;
        if (elapsed >= 20000U) break;
        if (phase == JC_DSI_PAYLOAD && !mipi_dsi_host_ll_gen_is_write_fifo_full(host)) return true;
        if (phase == JC_DSI_HEADER && !mipi_dsi_host_ll_gen_is_cmd_fifo_full(host)) return true;
        // On P4 rev3, an empty input FIFO can still be backed by a full
        // internal command or payload buffer. Do not feed the next packet
        // into a stalled link. Only check after submitting the header.
        if (phase == JC_DSI_DRAIN && mipi_dsi_host_ll_gen_is_cmd_fifo_empty(host) &&
            mipi_dsi_host_ll_gen_is_write_fifo_empty(host) &&
            !host->cmd_pkt_status.gen_buff_cmd_full && !host->cmd_pkt_status.gen_buff_pld_full) return true;
        if (elapsed < 80U && spins < 256) {
            ++spins;
            continue;
        }
        ++sleeps;
        vTaskDelay(1);
    }
    // A prefix may already be in the hardware FIFO. Never continue, retry
    // that command, or start scanout. The caller still owns all handles.
    bus->jc_dbi_closed = true;
#ifdef ESP_PLATFORM
    const unsigned status = host->cmd_pkt_status.val;
    const unsigned phy = host->phy_status.val;
    const unsigned error0 = host->int_st0.val, error1 = host->int_st1.val;
    const unsigned elapsed = (unsigned)((uint64_t)esp_timer_get_time() - start);
#endif
    mipi_dsi_host_ll_power_on_off(host, false);
#ifdef ESP_PLATFORM
    ESP_LOGE("jc_dsi", "JC_V3_DSI_TIMEOUT phase=%u us=%u status=%u", (unsigned)phase, elapsed, status);
    ESP_LOGE("jc_dsi", "JC_V3_DSI_LINK phy=%u error0=%u error1=%u", phy, error0, error1);
#endif
    return false;
}

static inline esp_err_t jc_dsi_write(esp_lcd_dsi_bus_t *bus, unsigned vc, int cmd_bits, int param_bits,
                                    int cmd, const void *param, size_t length)
{
    if (bus->jc_dbi_closed) return ESP_ERR_INVALID_STATE;
    // Only the very first transfer may be a zero-parameter SWRESET.
    // Command 0x01 with a parameter also occurs in the vendor table.
    const bool reset = cmd == 0x01 && !param && !length;
    if (vc != 0 || cmd_bits != 8 || param_bits != 8 || cmd < 0 || cmd > 255 ||
        (!reset && (!param || !length || length > 14))) return ESP_ERR_INVALID_ARG;
    if (reset && bus->jc_dbi_started) return ESP_ERR_INVALID_STATE;
    bus->jc_dbi_started = true;

    const uint64_t start = (uint64_t)esp_timer_get_time();
    const uint8_t *bytes = param;
    mipi_dsi_data_type_t type = reset ? MIPI_DSI_DT_DCS_SHORT_WRITE_0 : MIPI_DSI_DT_DCS_SHORT_WRITE_1;
    uint8_t high = reset ? 0 : bytes[0], low = (uint8_t)cmd;
    if (length > 1) {
        type = MIPI_DSI_DT_DCS_LONG_WRITE;
        high = 0;
        low = (uint8_t)(length + 1);
        // Command first, then parameters, little-endian words. Never read
        // beyond the last parameter or carry stale bytes into the tail.
        uint32_t word = (uint32_t)cmd;
        for (size_t i = 1; i <= length; ++i) {
            word |= (uint32_t)bytes[i - 1] << (8U * (i % 4U));
            if (i % 4U == 3U || i == length) {
                if (!jc_dsi_fifo_ready(bus, JC_DSI_PAYLOAD, start)) return ESP_ERR_TIMEOUT;
                mipi_dsi_host_ll_gen_write_payload_fifo(bus->hal.host, word);
                word = 0;
            }
        }
    }
    // All writes and the final drain share one deadline. Empty FIFOs only
    // describe the local DSI host, not a panel ID or a visible frame.
    if (!jc_dsi_fifo_ready(bus, JC_DSI_HEADER, start)) return ESP_ERR_TIMEOUT;
    mipi_dsi_host_ll_gen_set_packet_header(bus->hal.host, 0, type, high, low);
    if (!jc_dsi_fifo_ready(bus, JC_DSI_DRAIN, start)) return ESP_ERR_TIMEOUT;
    return ESP_OK;
}

static inline esp_err_t jc_dsi_begin_scan(esp_lcd_dsi_bus_t *bus)
{
    if (bus->jc_dbi_closed) return ESP_ERR_INVALID_STATE;
    bus->jc_dbi_closed = true;
    return ESP_OK;
}
