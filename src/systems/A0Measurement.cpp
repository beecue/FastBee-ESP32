#include "systems/A0Measurement.h"

#if defined(FASTBEE_A0_MEASURE) && FASTBEE_A0_MEASURE
#include <Arduino.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "core/MemoryPoolSnapshot.h"

namespace FastBee::A0 {
namespace {
struct Sample {
    const char* stage;
    uint32_t ms, number, remaining, free8, low8, block8, dma, lowDma, blockDma, detail, costUs;
};

// Keep serial formatting off network callbacks and short-lived workers.
constexpr unsigned capacity = 5;
Sample pending[capacity];
unsigned head, count, dropped;
portMUX_TYPE gate = portMUX_INITIALIZER_UNLOCKED;

void capture(Sample& out, const char* stage, uint32_t detail) {
    const auto started = esp_timer_get_time();
    out.ms = millis();
    out.stage = stage;
    out.detail = detail;
    // FreeRTOS creation number is scoped to this boot. Never retain a handle.
    TaskStatus_t self{};
    vTaskGetInfo(nullptr, &self, pdTRUE, eRunning);
    out.number = self.xTaskNumber;
    out.remaining = self.usStackHighWaterMark;
    const auto pools = readMemoryPoolSnapshot();
    out.free8 = pools.internal8.freeBytes;
    out.low8 = pools.internal8.minimumFreeBytes;
    out.block8 = pools.internal8.largestBlockBytes;
    out.dma = pools.internalDma.freeBytes;
    out.lowDma = pools.internalDma.minimumFreeBytes;
    out.blockDma = pools.internalDma.largestBlockBytes;
    out.costUs = static_cast<uint32_t>(esp_timer_get_time() - started);
}

void emit(const Sample& s, unsigned lost) {
    // Only fixed labels and scalar measurements, no payload or user identifiers.
    char line[176];
    const int n = snprintf(line, sizeof(line),
        "[A0M] %s %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %u\n",
        s.stage, (unsigned long)s.ms, (unsigned long)s.number, (unsigned long)s.remaining,
        (unsigned long)s.free8, (unsigned long)s.low8, (unsigned long)s.block8,
        (unsigned long)s.dma, (unsigned long)s.lowDma, (unsigned long)s.blockDma,
        (unsigned long)s.detail, (unsigned long)s.costUs, lost);
    if (n > 0 && static_cast<size_t>(n) < sizeof(line)) {
        Serial.write(reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
    }
}
}  // namespace

void boot(const char* stage) {
    Sample s;
    capture(s, stage, 0);
    emit(s, 0);
}

void event(const char* stage, uint32_t detail) {
    Sample s;
    capture(s, stage, detail);
    portENTER_CRITICAL(&gate);
    if (count == capacity) {
        ++dropped;
    } else {
        pending[(head + count) % capacity] = s;
        ++count;
    }
    portEXIT_CRITICAL(&gate);
}

void poll() {
    static uint32_t lastDrain, lastSample;
    const uint32_t now = millis();
    if (now - lastSample >= 15000U) {
        lastSample = now;
        boot("loop");
    }
    if (now - lastDrain < 50U) return;
    lastDrain = now;
    Sample s;
    portENTER_CRITICAL(&gate);
    const bool ready = count != 0;
    const unsigned lost = dropped;
    if (ready) {
        s = pending[head];
        head = (head + 1) % capacity;
        --count;
    }
    portEXIT_CRITICAL(&gate);
    if (ready) emit(s, lost);
}
}  // namespace FastBee::A0
#endif
