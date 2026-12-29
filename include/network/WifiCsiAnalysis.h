#pragma once

#if FASTBEE_ENABLE_WIFI_CSI
#include <stdint.h>

namespace FastBee::WifiCsiSampler::Analysis {

constexpr uint32_t WindowMs = 10000;
constexpr uint32_t SlotMs = 100;
constexpr uint32_t MinSamples = 10;
constexpr uint32_t MaxGapMs = 2000;

// S3，仅 LLTF、20 MHz。取四组非直流子载波的相对能量，避免把整体增益变化当作活动。
// 两种索引布局都跳过前四字节，无论 first_word_invalid 为何。只在 SDK 回调内读取。
struct Profile {
    uint16_t band[4];
};

inline bool extract(const int8_t* buf, uint16_t length, bool secondary, Profile& out) {
    if (!buf || length != 128) return false;
    constexpr uint8_t offsets[] = {8, 16, 44, 52};
    uint32_t energy[4]{};
    uint32_t total = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned start = (offsets[i] + (secondary ? 32 : 0)) % 64;
        for (unsigned j = 0; j < 8; ++j) {
            const int32_t v = buf[2 * start + j];
            energy[i] += v * v;
        }
        total += energy[i];
    }
    if (!total) return false;
    for (unsigned i = 0; i < 4; ++i)
        out.band[i] = static_cast<uint16_t>(energy[i] * 256 / total);
    return true;
}

struct Window {
    uint32_t started = 0;
    uint32_t nextSlot = 0;
    uint32_t samples = 0;
    uint32_t dropped = 0;
    uint32_t last = 0;
    uint32_t maxGap = 0;
    uint32_t sum[4]{};
    uint32_t squares = 0;
    uint16_t first = 0;
    bool unsupported = false;

    // 每 100 ms 最多取一个候选。固定抽样间隔内的其它帧不计为丢弃。
    bool reserve(uint32_t now) {
        const uint32_t elapsed = now - started;
        if (elapsed >= WindowMs || elapsed / SlotMs < nextSlot) return false;
        nextSlot = elapsed / SlotMs + 1;
        return true;
    }

    void add(uint32_t now, const Profile& value) {
        const uint32_t offset = now - started;
        if (!samples) first = static_cast<uint16_t>(offset);
        if (offset - last > maxGap) maxGap = offset - last;
        last = offset;
        ++samples;
        for (unsigned i = 0; i < 4; ++i) {
            sum[i] += value.band[i];
            squares += value.band[i] * value.band[i];
        }
    }

    uint32_t gap(uint32_t elapsed) const {
        return elapsed > last && elapsed - last > maxGap ? elapsed - last : maxGap;
    }

    bool canExtend() const {
        return samples && samples < MinSamples && !dropped && gap(WindowMs) <= MaxGapMs;
    }

    // 仅用于两个已结束且相邻的稀疏窗。跨界缺口必须合计，不能只看两边各自的最大值。
    void prepend(const Window& previous) {
        const uint32_t boundary = WindowMs - previous.last + first;
        if (boundary > maxGap) maxGap = boundary;
        if (previous.maxGap > maxGap) maxGap = previous.maxGap;
        first = previous.first;
        last += WindowMs;
        started = previous.started;
        samples += previous.samples;
        squares += previous.squares;
        for (unsigned i = 0; i < 4; ++i) sum[i] += previous.sum[i];
    }

    // Σ||x - center||² / n，只保留一阶和二阶和。每窗最多 100 个样本，分量总和 ≤ 256。
    uint32_t deviation(const Profile& center) const {
        int32_t distance = static_cast<int32_t>(squares);
        for (unsigned i = 0; i < 4; ++i) {
            const int32_t c = center.band[i];
            distance += static_cast<int32_t>(samples) * c * c - 2 * c * static_cast<int32_t>(sum[i]);
        }
        return static_cast<uint32_t>(distance) / samples;
    }
};

struct Calibration {
    Profile center{};
    uint32_t threshold = 0;
    bool confirmed = false;
    bool slowCandidate = false;
    Window pending{};

    void interrupt() {
        pending = {};
        if (!confirmed) threshold = 0;
    }

    // 第一窗只产生候选，下一窗必须同样稳定且接近候选，避免把离场过程当作活动。
    const char* evaluate(Window& window, const char*& reason, uint32_t& duration) {
        reason = nullptr;
        duration = WindowMs;
        const bool slow = window.canExtend();
        if (!confirmed && slowCandidate != slow) threshold = 0;
        if (slow) {
            if (!pending.samples || window.started - pending.started != WindowMs) {
                if (pending.samples) interrupt();
                pending = window;
                reason = "collecting";
                return "insufficient";
            }
            window.prepend(pending);
            duration = 2 * WindowMs;
        }
        pending = {}; // 正常密度独立判断，配对成功或失败均不再滑动复用前一窗。
        if (window.dropped) reason = "dropped";
        else if (!window.samples) reason = window.unsupported ? "unsupported" : "no_samples";
        else if (slow && window.gap(duration) > MaxGapMs) reason = "gap";
        else if (window.samples < MinSamples) reason = "sparse";
        else if (window.gap(duration) > MaxGapMs) reason = "gap";
        if (reason) {
            if (!confirmed) threshold = 0;
            return "insufficient";
        }
        if (!confirmed) {
            Profile mean{};
            for (unsigned i = 0; i < 4; ++i)
                mean.band[i] = static_cast<uint16_t>((window.sum[i] + window.samples / 2) / window.samples);
            const uint32_t noise = window.deviation(mean);
            if (noise > 32 * 32 || (threshold && window.deviation(center) > threshold)) {
                threshold = 0;
                reason = "unstable";
                return "insufficient";
            }
            if (threshold) {
                confirmed = true;
                return "quiet";
            }
            center = mean;
            slowCandidate = slow;
            threshold = noise * 4 > 24 * 24 ? noise * 4 : 24 * 24;
            return "calibrating";
        }
        return window.deviation(center) > threshold ? "changed" : "quiet";
    }
};

} // namespace FastBee::WifiCsiSampler::Analysis
#endif
