// Host doubles for the actual JC1060 streaming patch. No SDIO or reset GPIO.
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>

#define H_SDIO_RX_Q 20
#define ESP_RX_BUFFER_SIZE 1536
#define ESP_BLOCK_SIZE 512
#define ESP_SLAVE_CMD53_END_ADDR 0x1f800
#define HOSTED_MEM_ALIGNMENT_64 64
#define MAX_SDIO_BUFFER_SIZE 1536
#define MEMSET_REQUIRED 1
#define TRANSPORT_INACTIVE 0
#define ESP_HOSTED_EVENT 1
#define ESP_HOSTED_EVENT_TRANSPORT_FAILURE 2
#define BIT(n) (1U << (n))
#define SDIO_INT_NEW_PACKET 23
#define ESP_SLAVE_LEN_MASK 0xfffffU
#define INT_RAW_INDEX 0
#define PACKET_LEN_INDEX 16
#define ESP_OPEN_DATA_PATH 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#ifndef le16toh
#define le16toh(x) (x)
#endif
typedef enum { ESP_OK, ESP_FAIL, ESP_ERR_NO_MEM } esp_err_t;
typedef struct { uint8_t *buf; uint32_t buf_size; } buf_info_t;
static struct { buf_info_t buffer[2]; int write_index; } double_buf;
static jmp_buf stopped;
static unsigned unlock_count, events, failure, requested, frees, attempts, inactive;
static uint8_t reg_buf[20];
static uint32_t sdio_rx_byte_count;
static unsigned reads, opens, delay_ms, locked, scenario;
static uint8_t a[512], b[32768], packet[1536];
static int oom, reject;
#define SDIO_DRV_LOCK() do { assert(!locked); locked = 1; } while (0)
#define SDIO_DRV_UNLOCK() do { assert(locked); locked = 0; ++unlock_count; } while (0)
static int sdio_read_regs(uint8_t *target) {
    assert(locked && target == reg_buf);
    ++reads;
    uint32_t flags = 0;
    uint32_t count = 0xfffFFFF0U;
    if (scenario == 1) return ESP_FAIL;
    if (scenario == 2 && reads == 2) ++count;
    if (scenario == 3 && reads == 1) flags = BIT(23);
    if (!scenario && reads == 4) {
        flags = BIT(23);
        count = 16;
    }
    memcpy(target, &flags, sizeof(flags));
    memcpy(target + 16, &count, sizeof(count));
    return ESP_OK;
}
static int sdio_generate_slave_intr(unsigned event_id) {
    assert(locked && event_id == ESP_OPEN_DATA_PATH && reads == 2 && !opens);
    ++opens;
    return scenario == 4 ? ESP_FAIL : ESP_OK;
}
static void msleep(unsigned ms) {
    assert(!locked && (ms == 10 || ms == 20));
    delay_ms += ms;
}
#define ESP_LOGE(tag, format, reason, n) do { failure = (reason); requested = (n); } while (0)
static void set_transport_state(int state) { assert(!state); ++inactive; }
static void vTaskSuspend(void *task) { assert(!task); longjmp(stopped, 1); }
static void event(int base, int id, void *p, int n, int wait) {
    assert(base == 1 && id == 2 && !p && !n && !wait);
    ++events;
}
static void *allocate(unsigned n, unsigned align) {
    assert(align == 64 && n && n <= sizeof(b) && !(n % 512));
    ++attempts;
    if (oom) return NULL;
    return n == 512 ? a : b;
}
static void release(void *p) { assert(p == a); ++frees; }
static struct functions {
    void *(*_h_malloc_align)(unsigned, unsigned);
    void (*_h_free_align)(void *);
    void (*_h_event_post)(int, int, void *, int, int);
    void (*_h_msleep)(unsigned);
} funcs = {allocate, release, event, msleep};
static struct { struct functions *funcs; } g_h = {&funcs};

struct esp_payload_header { uint16_t len, offset; };
static unsigned checked, queued, dropped;
static int is_valid_sdio_rx_packet(uint8_t *buf, uint16_t *len, uint16_t *offset) {
    ++checked;
    *len = buf[0];
    *offset = buf[2];
    return 1;
}
static uint8_t *sdio_buffer_alloc(int clear) { assert(clear); return oom ? NULL : packet; }
static void sdio_buffer_free(uint8_t *p) { assert(p == packet); ++dropped; }
static int sdio_push_pkt_to_queue(uint8_t *p, uint16_t len, uint16_t offset) {
    assert(p == packet && len == 1 && offset == 4 && p[offset] == 42);
    if (reject) return 1;
    ++queued;
    return 0;
}
#include "jc1060-sdio-rx.inc"

static void denied(uint32_t n, unsigned reason) {
    unsigned previous = events;
    if (!setjmp(stopped)) {
        SDIO_DRV_LOCK();
        jc_rx_acquire_locked(n);
        assert(0);
    }
    assert(events == previous + 1 && unlock_count == events && inactive == events);
    assert(failure == reason && requested == n);
}
int main(void) {
    denied(0, 1);
    denied(JC_RX_LIMIT + 1, 1);
    denied(UINT32_MAX, 1);
    assert(!attempts && jc_rx_acquire_locked(1) == a && double_buf.buffer[0].buf_size == 512);
    assert(jc_rx_acquire_locked(512) == a && attempts == 1);
    oom = 1;
    denied(513, 2);
    assert(!frees && double_buf.buffer[0].buf_size == 512 && double_buf.buffer[0].buf == a);
    oom = 0;
    assert(jc_rx_acquire_locked(513) == b && frees == 1 && double_buf.buffer[0].buf_size == 1024);
    sdio_rx_free_buffer(b);
    double_buf.write_index = 1;
    assert(jc_rx_acquire_locked(JC_RX_LIMIT) == b && double_buf.buffer[1].buf_size == JC_RX_LIMIT);
    uint8_t stream[] = {1, 0, 4, 0, 42, 1, 0, 4, 0, 42};
    assert(sdio_push_data_to_queue(stream, 3) == ESP_FAIL);
    assert(sdio_push_data_to_queue(stream, 4) == ESP_FAIL && !checked);
    assert(sdio_push_data_to_queue(stream, 9) == ESP_FAIL && queued == 1 && checked == 1);
    oom = 1;
    assert(sdio_push_data_to_queue(stream, 5) == ESP_ERR_NO_MEM && queued == 1);
    oom = 0;
    reject = 1;
    assert(sdio_push_data_to_queue(stream, 5) == ESP_FAIL && dropped == 1);
    reject = 0;
    assert(sdio_push_data_to_queue(stream, 10) == ESP_OK && queued == 3);
    // Simulate a warm P4 reset near counter wrap. The first event stays
    // pending for the normal reader, even when the interrupt edge was lost.
    jc_rx_open();
    assert(!locked && opens == 1 && reads == 4 && delay_ms == 50);
    assert(sdio_rx_byte_count == 0xffff0 && ((16U - sdio_rx_byte_count) & ESP_SLAVE_LEN_MASK) == 32);
    for (scenario = 1; scenario <= 4; ++scenario) {
        opens = reads = delay_ms = 0;
        if (!setjmp(stopped)) {
            jc_rx_open();
            assert(0);
        }
        assert(!locked && failure == (scenario == 1 ? 4U : scenario == 4 ? 6U : 5U));
        assert(opens == (scenario == 4));
    }
    opens = reads = delay_ms = 0;
    jc_rx_open();
    assert(!locked && opens == 1 && reads == 102 && delay_ms == 2010);
    return 0;
}
