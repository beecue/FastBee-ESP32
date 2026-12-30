// JC1060 full application, ESP-Hosted 2.12.3 streaming RX only.
// The modulo byte counter is not a trusted allocation size. Bound each DMA
// buffer to at most one configured queue of full-size packets, before padding.
#define JC_RX_LIMIT (H_SDIO_RX_Q * ESP_RX_BUFFER_SIZE)
_Static_assert(JC_RX_LIMIT > 0 && JC_RX_LIMIT <= 32U * 1024U &&
               JC_RX_LIMIT <= ESP_SLAVE_CMD53_END_ADDR &&
               JC_RX_LIMIT % ESP_BLOCK_SIZE == 0, "Review JC1060 SDIO DMA budget");

static void jc_rx_stop(unsigned reason, uint32_t len)
{
    // Called only by sdio_read_task, with no driver lock held. The existing
    // transport timeout handles startup failure. Keep the task handle valid
    // for bus_deinit_internal(), which also owns both buffers.
    set_transport_state(TRANSPORT_INACTIVE);
    ESP_LOGE(TAG, "JC_V3_SDIO_STOP reason=%u len=%u", reason, (unsigned)len);
    g_h.funcs->_h_event_post(ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_TRANSPORT_FAILURE, NULL, 0, 0);
    for (;;) vTaskSuspend(NULL);
}

// The P4 may have restarted while the C6 was still running. The 20-bit
// byte counter is cumulative. Only adopt an idle, stable pre-OPEN baseline.
// A pending packet cannot be safely assigned to the new session.
static uint32_t jc_rx_counter(uint32_t *interrupts)
{
    uint32_t value;
    SDIO_DRV_LOCK();
    int err = sdio_read_regs(reg_buf);
    SDIO_DRV_UNLOCK();
    if (err) jc_rx_stop(4, 0);
    memcpy(interrupts, reg_buf + INT_RAW_INDEX, sizeof(*interrupts));
    memcpy(&value, reg_buf + PACKET_LEN_INDEX, sizeof(value));
    return value & ESP_SLAVE_LEN_MASK;
}

static void jc_rx_open(void)
{
    const uint32_t packet = BIT(SDIO_INT_NEW_PACKET);
    uint32_t before, after;
    uint32_t base = jc_rx_counter(&before);
    g_h.funcs->_h_msleep(10);
    uint32_t current = jc_rx_counter(&after);
    if (current != base || ((before | after) & packet)) jc_rx_stop(5, current);
    sdio_rx_byte_count = base;
    SDIO_DRV_LOCK();
    int err = sdio_generate_slave_intr(ESP_OPEN_DATA_PATH);
    SDIO_DRV_UNLOCK();
    if (err) jc_rx_stop(6, base);
    // Poll only the initial handshake, before waiting indefinitely for a
    // new edge. Do not acknowledge the interrupt here: the normal reader
    // re-samples and clears it under the driver lock before consuming data.
    for (unsigned poll = 0; poll < 100; ++poll) {
        g_h.funcs->_h_msleep(20);
        current = jc_rx_counter(&after);
        if (after & packet) {
            ESP_LOGI(TAG, "JC_V3_SDIO_FIRST base=%u count=%u poll=%u",
                     (unsigned)base, (unsigned)current, poll);
            return;
        }
    }
    ESP_LOGW(TAG, "JC_V3_SDIO_WAIT base=%u count=%u", (unsigned)base, (unsigned)current);
}

static uint8_t *jc_rx_acquire_locked(uint32_t len)
{
    if (!len || len > JC_RX_LIMIT) {
        SDIO_DRV_UNLOCK();
        jc_rx_stop(1, len);
    }
    const uint32_t size = ((len + ESP_BLOCK_SIZE - 1) / ESP_BLOCK_SIZE) * ESP_BLOCK_SIZE;
    buf_info_t *slot = &double_buf.buffer[double_buf.write_index];
    if (size > slot->buf_size || !slot->buf) {
        uint8_t *next = g_h.funcs->_h_malloc_align(size, HOSTED_MEM_ALIGNMENT_64);
        if (!next) {
            SDIO_DRV_UNLOCK();
            jc_rx_stop(2, len);
        }
        if (slot->buf) g_h.funcs->_h_free_align(slot->buf);
        slot->buf = next;
        slot->buf_size = size;
    }
    return slot->buf;
}

static void sdio_rx_free_buffer(uint8_t *buf)
{
    (void)buf;  // Persistent double buffer.
}

static esp_err_t sdio_push_data_to_queue(uint8_t *buf, uint32_t remaining)
{
    while (remaining) {
        // Validate the complete span before the driver's checksum/wakeup
        // inspection, packet allocation or copy, including a truncated tail.
        struct esp_payload_header header;
        if (remaining < sizeof(header)) return ESP_FAIL;
        memcpy(&header, buf, sizeof(header));
        const uint32_t size = (uint32_t)le16toh(header.len) + le16toh(header.offset);
        if (size > remaining || size > MAX_SDIO_BUFFER_SIZE ||
            le16toh(header.offset) != sizeof(header) || !le16toh(header.len)) return ESP_FAIL;
        uint16_t len, offset;
        if (!is_valid_sdio_rx_packet(buf, &len, &offset)) return ESP_FAIL;
        uint8_t *packet = sdio_buffer_alloc(MEMSET_REQUIRED);
        if (!packet) return ESP_ERR_NO_MEM;
        memcpy(packet, buf, size);
        if (sdio_push_pkt_to_queue(packet, len, offset)) {
            sdio_buffer_free(packet);
            return ESP_FAIL;
        }
        remaining -= size;
        buf += size;
    }
    return ESP_OK;
}
