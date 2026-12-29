#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_WIFI_CSI
#include <stdint.h>

namespace FastBee::WifiCsiSampler {

struct Snapshot {
    const char* state;
    uint32_t samples;
    uint32_t dropped;
    uint32_t gapMs;
    const char* reason = nullptr; // 仅 insufficient 提供固定原因码，无地址或报文信息。
    uint32_t windowMs = 10000;    // 已统计的时长。collecting 仍只报告前 10 秒。
};

// 会话所有者串行调用。now 使用 millis() 同一时基，失效后须重试 stop 至成功。
bool start(uint32_t now, uint32_t validForMs);
bool renew(uint32_t now, uint32_t validForMs);
bool poll(uint32_t now);
bool stop();
Snapshot snapshot();

// 仅关闭入口。允许从 STA 事件线程调用，不触碰 WiFi SDK。
void revoke();

} // namespace FastBee::WifiCsiSampler
#endif
