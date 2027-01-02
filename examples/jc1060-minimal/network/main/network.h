#pragma once
#include "policy.h"

namespace Jc::Net {
struct Metrics {
    const char* wifi = "idle";
    const char* mqtt = "off";
    unsigned minor = 0, patch = 0, left = 0, retries = 0;
    unsigned dram = 0, largest = 0, low = 0, psram = 0, stack = 0;
    unsigned rounds = 0;
    bool ack = false, echo = false, ipReady = false, active = false;
};

bool submit(const Request& request);
Metrics snapshot();
bool startWeb();
bool stopWeb();
void run(char* key, size_t capacity);

#if JC_NETWORK_STAGE == 7
void telemetry(Action command, uint32_t broker, Route route, int64_t now, Metrics& state);
#endif
}  // namespace Jc::Net
