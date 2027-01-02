#pragma once

#include "WifiCsiQualityProbe.h"

namespace FastBee {
namespace Lab {

// C0 离线生命周期试验。由单一所有者定时驱动，回调不能直接持有窗口或会话。
// Source 只传元数据及代次。不能把 SDK 的注册成功等同于停止或注销成功。
template<class Source>
class WifiCsiSession {
public:
    using Summary = WifiCsiQualityProbe::Summary;
    struct Admission {
        bool authenticatedLocal;
        bool foreground;
        bool sameOwnedStation;
        bool resourcesAvailable; // 内存与互斥均通过
        bool allowed() const {
            return authenticatedLocal && foreground && sameOwnedStation && resourcesAvailable;
        }
    };

    explicit WifiCsiSession(Source& source) : source_(source) {}
    WifiCsiSession(const WifiCsiSession&) = delete;
    WifiCsiSession& operator=(const WifiCsiSession&) = delete;

    // 一次本地确认只尝试一次，即使资源准入或注册失败也不能自动重试。
    bool start(uint32_t now, uint16_t bytes, const Admission& admission, bool& confirmed) {
        const bool requested = confirmed;
        confirmed = false;
        if (!requested || phase_ != Idle || !admission.allowed()) return false;
        const uint32_t id = window_.begin(now, bytes, true);
        if (!id) return false;
        phase_ = Active;
        if (source_.attach(id)) return true;
        stop(); // 注册中途失败也可能已占有资源
        return false;
    }

    void observe(uint32_t id, uint32_t now, uint32_t sample, uint16_t bytes,
                 bool hasBuffer, bool invalidPrefix) {
        window_.observe(id, now, sample, bytes, hasBuffer, invalidPrefix);
    }

    void drop(uint32_t id, uint32_t now, uint32_t count) {
        window_.drop(id, now, count);
    }

    // 没有样本也要调用。到期后清理未完成时放弃该轮结果，不能显示成功。
    bool poll(uint32_t now, const Admission& admission, Summary& out) {
        out = {};
        if (phase_ != Active || !admission.allowed()) {
            stop();
            return false;
        }
        if (!window_.finish(now, out)) return false;
        if (stop()) return true;
        out = {};
        return false;
    }

    // 失败时由下一次 poll 或手动停止继续，不阻塞、不中途释放、不重复注销。
    // 即使 SDK 未能禁用，先封住窗口入口。所有者须保持源与会话存活至 idle()。
    bool stop() {
        if (phase_ == Active) {
            window_.stop();
            phase_ = Disabling;
        }
        if (phase_ == Disabling) {
            if (!source_.disable()) return false;
            phase_ = Detaching;
        }
        if (phase_ == Detaching) {
            if (!source_.detach()) return false;
            phase_ = Draining;
        }
        if (phase_ == Draining) {
            if (!source_.drained()) return false;
            source_.release();
            phase_ = Idle;
        }
        return true;
    }

    bool idle() const { return phase_ == Idle; }

private:
    enum Phase : uint8_t { Idle, Active, Disabling, Detaching, Draining };
    Source& source_;
    WifiCsiQualityProbe window_;
    Phase phase_ = Idle;
};

} // namespace Lab
} // namespace FastBee
