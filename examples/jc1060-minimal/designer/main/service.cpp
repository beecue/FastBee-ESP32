#include "service.h"
#include "network.h"
#include "core/MemoryBudget.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include <atomic>
#include <cstdio>
#include <new>

extern const char schemaJson[] asm("_binary_schema_json_start");
extern const char bootJson[] asm("_binary_boot_json_start");

namespace Jc::Design {
namespace {
struct Workspace {
    Store store;
    Scene drawing;
    Values readings;
    char body[maxPost+1];
    char result[maxJson+256];
    int page = 0;
};
Workspace* memory;
StaticSemaphore_t guard;
SemaphoreHandle_t lock;
std::atomic<unsigned> users{0}, shown{0};
std::atomic<int> rssi{0};

bool copyScene() {
    if (!xSemaphoreTake(lock, pdMS_TO_TICKS(20))) return false;
    auto& m = *memory;
    auto& next = m.store.read().scene;
    if (!m.drawing.revision || next.home != m.drawing.home) m.page = next.home;
    m.drawing = next;
    xSemaphoreGive(lock);
    return true;
}
}  // namespace

bool begin() {
    constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (memory || heap_caps_get_largest_free_block(caps) < sizeof(Workspace)+1228800+128*1024 ||
        FastBee::MemoryBudget::dram8Largest() < 32768) return false;
    void* p = heap_caps_malloc(sizeof(Workspace), caps);
    if (!p) return false;
    memory = new (p) Workspace{};
    users = 1;
    lock = xSemaphoreCreateMutexStatic(&guard);
    auto& store = memory->store;
    if (!lock || store.prepare(schemaJson, bootJson, std::strlen(bootJson), true) != Result::Ok) {
        release();
        return false;
    }
    store.commit();
    std::printf("JC T08 volatile workspace=%u scene=%u\n", unsigned(sizeof(Workspace)), unsigned(sizeof(Scene)));
    return true;
}

void retain() { ++users; }
void release() {
    if (--users) return;
    if (lock) vSemaphoreDelete(lock);
    lock = nullptr;
    memory->~Workspace();
    heap_caps_free(memory);
    memory = nullptr;
}

char* requestBuffer() { return memory->body; }
Result save(size_t n) {
    // HTTPD has one synchronous owner. Parsing and validation never block painting.
    auto& m = *memory;
    auto rc = m.store.prepare(schemaJson, m.body, n, false);
    if (rc != Result::Ok) return rc;
    if (!xSemaphoreTake(lock, pdMS_TO_TICKS(20))) return Result::Full;
    m.store.commit();
    xSemaphoreGive(lock);
    return Result::Ok;
}

const char* readback() {
    auto& m = *memory;
    auto& r = m.store.read();
    const int n = std::snprintf(m.result, sizeof(m.result),
        "{\"revision\":%u,\"renderedRevision\":%u,\"storage\":\"psram\",\"persisted\":false,\"config\":%s}",
        r.scene.revision, shown.load(), r.json);
    return n > 0 && size_t(n) < sizeof(m.result) ? m.result : nullptr;
}

void radio(bool online, int64_t now) {
    // Only the Hosted owner can query the radio. Never query from the panel or HTTP task.
    static int64_t next = 0;
    if (!online) { rssi = 0; next = 0; return; }
    if (now < next) return;
    int dbm = 0;
    rssi = esp_wifi_sta_get_rssi(&dbm) == ESP_OK && dbm >= -127 && dbm < 0 ? dbm : 0;
    next = now + 5000000;
}

bool frame(uint16_t* pixels) {
    if (!copyScene()) return false;
    auto& m = *memory;
    auto& v = m.readings;
    auto now = esp_timer_get_time();
    v.uptime = unsigned(now / 1000000);
    v.dram = FastBee::MemoryBudget::dram8Free();
    v.online = Net::snapshot().ipReady;
    static int64_t next = 0;
    if (!v.online || !rssi.load()) { v.count = 0; next = 0; }
    else if (now >= next) { v.signal(rssi.load()); next = now + 5000000; }
    render(pixels, m.drawing, m.page, v);
    return true;
}

bool changed() {
    if (!xSemaphoreTake(lock, 0)) return false;
    bool dirty = memory->drawing.revision != memory->store.read().scene.revision;
    xSemaphoreGive(lock);
    return dirty;
}

void completed() { shown = memory->drawing.revision; }
void panelDone() { shown = 0; }
unsigned brightness() { return memory->drawing.brightness; }
unsigned sleepSeconds() { return memory->drawing.sleep; }
int hit(int x, int y) { return memory->drawing.target(memory->page, x, y); }
void navigate(int page) {
    if (page >= 0 && page < pageCount) memory->page = page;
}
}  // namespace Jc::Design
