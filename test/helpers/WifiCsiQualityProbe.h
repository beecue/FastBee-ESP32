#pragma once

#include <stdint.h>

namespace FastBee {
namespace Lab {

// C0 样本可用性试验。仅由单一调用者串行驱动，不注册回调，不保留 CSI 或设备身份。
// 只传入已确认属于自有链路的元数据。实机接入前仍须独立实现准入、注销和在途回收。
class WifiCsiQualityProbe {
public:
    static constexpr uint32_t WindowMs = 10000;

    struct Summary {
        uint32_t valid;
        uint32_t invalid;
        uint32_t dropped;
        uint32_t invalidPrefix;
        uint32_t maxGapMs;
        uint32_t maxDelayMs;

        // 只检查样本时序与交付完整性。门槛由试验事先给定，不能由此推导有无活动。
        bool meets(uint32_t minSamples, uint32_t gapLimitMs, uint32_t delayLimitMs) const {
            return minSamples && valid >= minSamples && !invalid && !dropped &&
                   maxGapMs <= gapLimitMs && maxDelayMs <= delayLimitMs;
        }
    };

    // 只允许一种预先指定的样本长度。代次用于拒绝上一轮的迟到通知，不承担认证。
    uint32_t begin(uint32_t now, uint16_t expectedBytes, bool localConfirmed) {
        if (expectedBytes_ || !localConfirmed || expectedBytes <= 4 || (expectedBytes & 1)) return 0;
        started_ = now;
        expectedBytes_ = expectedBytes;
        if (++generation_ == 0) ++generation_;
        return generation_;
    }

    // 时间戳都来自同一个单调毫秒时钟，不混用接收器时钟、系统时间和浏览器时间。
    void observe(uint32_t generation, uint32_t now, uint32_t sampledAt, uint16_t bytes,
                 bool hasBuffer, bool firstWordInvalid) {
        const uint32_t elapsed = now - started_;
        if (!expectedBytes_ || generation != generation_ || elapsed >= WindowMs) return;
        const uint32_t offset = sampledAt - started_;
        if (!hasBuffer || bytes != expectedBytes_ || offset > elapsed || offset < lastOffset_) {
            ++summary_.invalid;
            return;
        }
        // S3 首字无效仅影响前四字节，单独计数。后续分析不得读取该前缀。
        if (firstWordInvalid) ++summary_.invalidPrefix;
        ++summary_.valid;
        const uint32_t delay = elapsed - offset;
        if (delay > summary_.maxDelayMs) summary_.maxDelayMs = delay;
        extendGap(offset);
        lastOffset_ = offset;
    }

    void drop(uint32_t generation, uint32_t now, uint32_t count) {
        if (!expectedBytes_ || generation != generation_ || now - started_ >= WindowMs) return;
        const uint32_t sum = summary_.dropped + count;
        summary_.dropped = sum < count ? UINT32_MAX : sum;
    }

    // 即使全程无样本，所有者也须定时调用。窗口不续期，结果只交付一次。
    bool finish(uint32_t now, Summary& out) {
        if (!expectedBytes_ || now - started_ < WindowMs) {
            out = {};
            return false;
        }
        extendGap(WindowMs);
        out = summary_;
        stop();
        return true;
    }

    // 断网、冲突、失去授权或主动停止时抛弃未完成窗口。
    void stop() {
        started_ = lastOffset_ = expectedBytes_ = 0;
        summary_ = {};
    }

private:
    void extendGap(uint32_t offset) {
        const uint32_t gap = offset - lastOffset_;
        if (gap > summary_.maxGapMs) summary_.maxGapMs = gap;
    }

    Summary summary_{};
    uint32_t generation_ = 0;
    uint32_t started_ = 0;
    uint32_t lastOffset_ = 0;
    uint16_t expectedBytes_ = 0;
};

} // namespace Lab
} // namespace FastBee
