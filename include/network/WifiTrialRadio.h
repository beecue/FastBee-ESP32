#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_WIFI_CSI || FASTBEE_ENABLE_ESP_NOW
#include <atomic>
#if FASTBEE_ENABLE_WIFI_CSI
#include "network/WifiCsiService.h"
#else
#include "network/EspNowService.h"
#endif

// 两种定制能力不共存。扫描与当前试验共享同一占位，SDK 清理完成才能释放。
namespace FastBee::WifiTrialRadio {
enum class Owner { Free, Scan, Trial };
inline std::atomic<Owner> owner{Owner::Free};

inline void cancel() {
#if FASTBEE_ENABLE_WIFI_CSI
    WifiCsiService::cancel();
#else
    EspNowService::cancel();
#endif
}

inline bool reserved() { return owner.load() == Owner::Trial; }
inline bool reserve() {
    Owner expected = Owner::Free;
    return owner.compare_exchange_strong(expected, Owner::Trial);
}
inline void release() {
    Owner expected = Owner::Trial;
    owner.compare_exchange_strong(expected, Owner::Free);
}
inline bool beginScan() {
    Owner expected = Owner::Free;
    if (owner.compare_exchange_strong(expected, Owner::Scan)) return true;
    if (expected == Owner::Trial) cancel();
    return false;
}
inline void endScan() {
    Owner expected = Owner::Scan;
    owner.compare_exchange_strong(expected, Owner::Free);
}
} // namespace FastBee::WifiTrialRadio
#endif
