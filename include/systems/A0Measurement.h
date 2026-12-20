#pragma once

// Opt-in diagnostic firmware only. No telemetry, task or buffer in normal builds.
#if defined(FASTBEE_A0_MEASURE) && FASTBEE_A0_MEASURE
#include <stdint.h>

namespace FastBee::A0 {
// Called from task context only. Stage names must have static lifetime.
void boot(const char* stage);
void event(const char* stage, uint32_t detail = 0);
void poll();
}  // namespace FastBee::A0
#endif
