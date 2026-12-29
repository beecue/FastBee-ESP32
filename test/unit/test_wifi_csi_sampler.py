"""S3 CSI analysis and sampler lifecycle with synthetic input, no devices or radio."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstring>

// Only the S3 SDK surface used by the sampler. No payload/header fields.
constexpr int ESP_OK = 0, ESP_ERR_WIFI_NOT_INIT = 2, WIFI_EVENT = 3, WIFI_EVENT_STA_DISCONNECTED = 4;
constexpr int ESP_ERR_WIFI_NOT_STARTED = 7;
constexpr int WIFI_MODE_STA = 5, WIFI_IF_STA = 6, WIFI_SECOND_CHAN_BELOW = 2;
using wifi_mode_t = int;
using wifi_second_chan_t = int;
using esp_event_base_t = int;
using esp_event_handler_instance_t = void*;
struct wifi_ap_record_t { uint8_t primary, bssid[6]; };
struct wifi_csi_config_t { bool lltf_en; };
struct wifi_csi_info_t {
    struct { unsigned channel, secondary_channel, cwb, sig_mode, rx_state; } rx_ctrl;
    uint8_t mac[6], dmac[6];
    bool first_word_invalid;
    int8_t* buf;
    uint16_t len;
};
using Receiver = void (*)(void*, wifi_csi_info_t*);
using Event = void (*)(void*, int, int32_t, void*);
Receiver receiver = nullptr;
Event disconnectedEvent = nullptr;
void *rxContext = nullptr, *eventContext = nullptr;
uint32_t clockMs = 0;
uint8_t ap[6] = {2}, sta[6] = {4};
bool promiscuous = false, enabled = false, connected = true;
bool driverStopped = false;
int mode = WIFI_MODE_STA;
enum Failure { None, Subscribe, Configure, Attach, Enable, Disable, Detach, Unsubscribe,
               DisconnectAtAttach, ExpireAtEnable };
Failure failure = None;
using portMUX_TYPE = int;
#define portMUX_INITIALIZER_UNLOCKED 0
void (*onUnlock)() = nullptr;
void portENTER_CRITICAL(int* held) { assert(!*held); *held = 1; }
void portEXIT_CRITICAL(int* held) {
    assert(*held); *held = 0;
    auto hook = onUnlock;
    onUnlock = nullptr;
    if (hook) hook();
}
int64_t esp_timer_get_time() { return int64_t(clockMs) * 1000; }
int esp_wifi_get_mode(int* out) { *out = mode; return 0; }
int esp_wifi_get_promiscuous(bool* out) { *out = promiscuous; return 0; }
int esp_wifi_sta_get_ap_info(wifi_ap_record_t* out) {
    out->primary = 6; std::memcpy(out->bssid, ap, 6); return !connected;
}
int esp_wifi_get_mac(int id, uint8_t* out) { assert(id == WIFI_IF_STA); std::memcpy(out, sta, 6); return 0; }
int esp_wifi_get_channel(uint8_t* ch, int* sec) { *ch = 6; *sec = 0; return 0; }
int esp_event_handler_instance_register(int base, int id, Event cb, void* ctx, void** handle) {
    assert(base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && !disconnectedEvent);
    if (failure == Subscribe) return 1;
    disconnectedEvent = cb; *handle = eventContext = ctx; return 0;
}
int esp_event_handler_instance_unregister(int base, int id, void* handle) {
    assert(base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && handle == eventContext);
    if (failure == Unsubscribe) return 1;
    disconnectedEvent = nullptr; eventContext = nullptr; return 0;
}
int esp_wifi_set_csi_config(const wifi_csi_config_t* cfg) {
    assert(cfg->lltf_en && !enabled); return failure == Configure;
}
int esp_wifi_set_csi_rx_cb(Receiver cb, void* ctx) {
    if (!cb && failure == Detach) return 1;
    assert(!enabled);
    if (cb && failure == DisconnectAtAttach)
        disconnectedEvent(eventContext, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, nullptr);
    receiver = cb; rxContext = ctx; return cb && failure == Attach;
}
int esp_wifi_set_csi(bool on) {
    assert(receiver);
    if (!on && driverStopped) return ESP_ERR_WIFI_NOT_STARTED;
    assert(!on || failure != DisconnectAtAttach);
    if (on && failure == ExpireAtEnable) clockMs += 15000;
    if (!on && failure == Disable) return 1;
    enabled = on; return on && failure == Enable;
}

#include "network/WifiCsiLease.h"
#include "network/WifiCsiSampler.cpp"
namespace Csi = FastBee::WifiCsiSampler;
namespace Analysis = FastBee::WifiCsiSampler::Analysis;
constexpr uint32_t origin = UINT32_MAX - 5100;
int8_t data[128]{};
wifi_csi_info_t frame{{6, 0, 0, 1, 0}, {2}, {4}, true, data, 128};

void push(uint32_t offset, int level = 2, bool changed = false) {
    clockMs = origin + offset;
    std::memset(data, level, sizeof(data));
    if (changed) std::memset(data + 16, level * 4, 8);
    receiver(rxContext, &frame);
}
void renewAt(uint32_t offset) {
    clockMs = origin + offset;
    assert(Csi::renew(clockMs, 15000));
}
void finishAt(uint32_t offset) {
    clockMs = origin + offset;
    assert(Csi::poll(clockMs));
    renewAt(offset);
}
void sparseWindow(uint32_t base, uint32_t first = 1000, bool changed = false) {
    for (uint32_t t = first; t < 10000; t += 2000) push(base + t, 2, changed);
    finishAt(base + 10000);
}
void state(const char* expected, uint32_t count, uint32_t dropped, uint32_t gap,
           const char* reason = nullptr, uint32_t duration = 10000) {
    const auto result = Csi::snapshot();
    assert(!std::strcmp(result.state, expected) && result.samples == count);
    assert(result.dropped == dropped && result.gapMs == gap);
    assert(result.windowMs == duration);
    assert(reason ? result.reason && !std::strcmp(reason, result.reason) : !result.reason);
}
void cleared() {
    assert(!enabled && !receiver && !disconnectedEvent);
    state("stopped", 0, 0, 0);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    clockMs = origin;
    auto scenario = [argv](const char* name) { return !std::strcmp(argv[1], name); };
    if (scenario("profile")) {
        Analysis::Profile value{};
        assert(!Analysis::extract(nullptr, 128, false, value));
        assert(!Analysis::extract(data, 127, false, value));
        std::memset(data, -128, 4);
        assert(!Analysis::extract(data, 128, false, value));
        assert(!Analysis::extract(data, 128, true, value));
        std::memset(data, -128, 128);
        assert(Analysis::extract(data, 128, false, value));
        for (auto x : value.band) assert(x == 64);
        std::memset(data, 0, 128);
        std::memset(data + 80, -128, 8);
        assert(Analysis::extract(data, 128, true, value) && value.band[0] == 256);
    } else if (scenario("calibration")) {
        assert(Csi::start(origin, 15000));
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t base = i * 10000;
            for (uint32_t t = 500; t < 10000; t += 1000) push(base + t, 2, i != 0);
            assert(Csi::poll(origin + base + 10000));
            if (i == 1) state("insufficient", 10, 0, 1000, "unstable");
            else state(i == 3 ? "quiet" : "calibrating", 10, 0, 1000);
            renewAt(base + 10000);
        }
    } else if (scenario("slow")) {
        assert(Csi::start(origin, 15000));
        for (unsigned i = 0; i < 6; ++i) {
            sparseWindow(i * 10000, 1000, i >= 4);
            if (!(i % 2)) state("insufficient", 5, 0, 2000, "collecting");
            else state(i == 1 ? "calibrating" : i == 3 ? "quiet" : "changed", 10, 0, 2000, nullptr, 20000);
        }
    } else if (scenario("assisted")) {
        assert(Csi::start(origin, 15000));
        // 假设每 1.5 秒续期时恰有一个有效槽。同槽的其它帧不能凑成普通 10 秒窗。
        uint32_t pulse = 1500;
        for (uint32_t end = 10000; end <= 60000; end += 10000) {
            for (; pulse < end; pulse += 1500) {
                renewAt(pulse);
                const bool changed = pulse >= 40000;
                push(pulse, 2, changed);
                push(pulse + 1, 2, !changed);
            }
            clockMs = origin + end;
            assert(Csi::poll(clockMs));
            if (end % 20000) state("insufficient", end == 50000 ? 7 : 6, 0, 1500, "collecting");
            else state(end == 20000 ? "calibrating" : end == 40000 ? "quiet" : "changed",
                       13, 0, 1500, nullptr, 20000);
        }
    } else if (scenario("assisted_gap")) {
        assert(Csi::start(origin, 15000));
        // 续期全部成功，首窗没有 CSI。后两窗只漏 19.5 秒的帧，跨界缺口仍达 3 秒。
        uint32_t pulse = 1500;
        for (uint32_t end = 10000; end <= 30000; end += 10000) {
            for (; pulse < end; pulse += 1500) {
                renewAt(pulse);
                if (pulse >= 10000 && pulse != 19500) push(pulse);
            }
            clockMs = origin + end;
            assert(Csi::poll(clockMs));
            if (end == 10000) state("insufficient", 0, 0, 10000, "no_samples");
            else if (end == 20000) state("insufficient", 6, 0, 2000, "collecting");
            else state("insufficient", 12, 0, 3000, "gap", 20000);
        }
    } else if (scenario("slow_gap")) {
        assert(Csi::start(origin, 15000));
        sparseWindow(0);
        sparseWindow(10000, 1200);
        state("insufficient", 10, 0, 2200, "gap", 20000); // 两侧单独均不超过 2 秒
        sparseWindow(20000, 2000);
        state("insufficient", 4, 0, 2000, "collecting");
        sparseWindow(30000, 0);
        state("insufficient", 9, 0, 2000, "sparse", 20000);
        sparseWindow(40000);
        state("insufficient", 5, 0, 2000, "collecting");
        finishAt(60000);
        state("insufficient", 0, 0, 10000, "no_samples");
    } else if (scenario("slow_switch")) {
        assert(Csi::start(origin, 15000));
        sparseWindow(0, 1000, true);
        for (int t = 10500; t < 20000; t += 1000) push(t);
        finishAt(20000);
        state("calibrating", 10, 0, 1000); // 流量恢复，前半窗不加入常规窗
        sparseWindow(20000);
        sparseWindow(30000);
        state("calibrating", 10, 0, 2000, nullptr, 20000); // 不用 10 秒候选确认 20 秒基准
        for (int i = 4; i < 6; ++i) {
            for (int t = 500; t < 10000; t += 1000) push(i * 10000 + t);
            finishAt((i + 1) * 10000);
            state(i == 4 ? "calibrating" : "quiet", 10, 0, 1000);
        }
        sparseWindow(60000, 1000, true);
        sparseWindow(70000, 1000, true);
        state("changed", 10, 0, 2000, nullptr, 20000); // 已确认的基准不随流量重学
    } else if (scenario("slow_cleanup")) {
        assert(Csi::start(origin, 15000));
        sparseWindow(0);
        push(10500, 0);
        sparseWindow(10000);
        state("insufficient", 5, 1, 2000, "dropped");
        sparseWindow(20000);
        state("insufficient", 5, 0, 2000, "collecting");
        renewAt(40000);
        finishAt(50000);
        state("insufficient", 0, 0, 10000, "overrun");
        sparseWindow(50000);
        state("insufficient", 5, 0, 2000, "collecting");
        clockMs = origin + 75000;
        state("stopped", 0, 0, 0);
        assert(Csi::stop() && Csi::start(clockMs, 15000));
        sparseWindow(75000);
        state("insufficient", 5, 0, 2000, "collecting");
        disconnectedEvent(eventContext, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, nullptr);
        state("stopped", 0, 0, 0);
    } else if (scenario("windows")) {
        assert(Csi::start(origin, 15000) && !Csi::start(origin, 15000));
        for (int t = 500; t < 10000; t += 1000) push(t);
        push(10500, 4); // next window already started before maintenance runs
        assert(Csi::poll(origin + 11000));
        state("calibrating", 10, 0, 1000);
        renewAt(11000);
        for (int t = 11500; t < 20000; t += 1000) push(t, 4);
        assert(Csi::poll(origin + 20000));
        state("quiet", 10, 0, 1000);
        renewAt(20000);
        for (int t = 20500; t < 30000; t += 1000) push(t, 2, true);
        assert(Csi::poll(origin + 30000));
        state("changed", 10, 0, 1000);
        renewAt(30000);
        assert(Csi::poll(origin + 40000));
        state("insufficient", 0, 0, 10000, "no_samples");
        renewAt(40000);
        renewAt(50000);
        assert(Csi::poll(origin + 61000));
        state("insufficient", 0, 0, 10000, "overrun");
    } else if (scenario("handoff")) {
        assert(Csi::start(origin, 15000));
        for (unsigned t = 500; t < 10000; t += 1000) push(t);
        finishAt(10000);
        state("calibrating", 10, 0, 1000);
        for (unsigned t = 10500; t < 20000; t += 1000) push(t);
        renewAt(20000);
        renewAt(25000);
        // SDK 检查耗时 1 ms，返回时空闲窗也已结束，不能用前一窗确认基线。
        clockMs = origin + 30000;
        assert(Csi::poll(origin + 29999));
        state("insufficient", 0, 0, 10000, "overrun");
        renewAt(30000);
        for (unsigned i = 3; i < 5; ++i) {
            for (unsigned t = 500; t < 10000; t += 1000) push(i * 10000 + t, 2, true);
            finishAt((i + 1) * 10000);
            state(i == 3 ? "calibrating" : "quiet", 10, 0, 1000);
        }
        // 同样的 1 ms 延迟恰好跨过时钟回绕，也应交接刚结束的 10 秒窗。
        assert(Csi::stop());
        clockMs = UINT32_MAX - 9999;
        assert(Csi::start(clockMs, 15000));
        clockMs = 0;
        assert(Csi::poll(UINT32_MAX));
        state("insufficient", 0, 0, 10000, "no_samples");
    } else if (scenario("late_snapshot")) {
        assert(Csi::start(origin, 15000));
        for (unsigned i = 0; i < 2; ++i) {
            for (unsigned t = 500; t < 10000; t += 1000) push(i * 10000 + t);
            finishAt((i + 1) * 10000);
        }
        state("quiet", 10, 0, 1000);
        // 空闲链路只收到前台续期，维护未取窗。不能靠续期让旧摘要一直有效。
        for (uint32_t t = 25000; t <= 40000; t += 5000) renewAt(t);
        state("insufficient", 0, 0, 10000, "overrun");
        finishAt(40000);
        state("insufficient", 0, 0, 10000, "overrun");
        finishAt(50000);
        state("insufficient", 0, 0, 10000, "no_samples");
        for (unsigned t = 50500; t < 60000; t += 1000) push(t, 2, true);
        finishAt(60000);
        state("changed", 10, 0, 1000);
        renewAt(70000);
        renewAt(80000);
        state("insufficient", 0, 0, 10000, "overrun");
        clockMs = origin + 95000;
        state("stopped", 0, 0, 0);
    } else if (scenario("lease")) {
        using FastBee::WifiCsiService::Lease;
        Lease lease{41, 91, 8, origin, origin};
        assert(lease.owns(41, 91) && !lease.owns(42, 91) && !lease.owns(41, 90));
        assert(lease.validFor(origin + 14999, 8) == 1);
        assert(!lease.validFor(origin + 15000, 8) && !lease.validFor(origin, 9));
        for (uint32_t t = 5000; t < 300000; t += 5000) {
            assert(lease.validFor(origin + t, 8));
            lease.renewed = origin + t;
        }
        assert(lease.validFor(origin + 299999, 8) == 1);
        assert(!lease.validFor(origin + 300000, 8) && !lease.remaining(origin + 300000));
        assert(!Csi::start(origin, 0) && Csi::start(origin, 15000));
        renewAt(5000);
        push(15000);
        assert(Csi::poll(origin + 15000));
        push(20000); // 维护被延迟时，接收入口也受截止时间约束
        assert(!Csi::renew(origin + 20000, 15000));
        state("stopped", 0, 0, 0);
        clockMs = origin;
        assert(Csi::stop() && Csi::start(origin, 15000));
        assert(!Csi::poll(origin + 15000));
    } else if (scenario("deadline")) {
        assert(!Csi::start(origin, 15001));
        failure = DisconnectAtAttach;
        assert(!Csi::start(origin, 15000)); cleared();
        failure = ExpireAtEnable;
        assert(!Csi::start(origin, 15000)); cleared();
        failure = None;
        clockMs = origin;
        assert(Csi::start(origin, 15000));
        clockMs = origin + 15000;
        assert(!Csi::renew(origin + 14999, 15000)); // 延迟执行的旧请求
        state("stopped", 0, 0, 0);
        assert(Csi::stop() && Csi::start(clockMs, 1));
        ++clockMs;
        state("stopped", 0, 0, 0); // 无回调、无轮询也不可读取过期结果
        assert(Csi::stop() && Csi::start(clockMs, 1000));
        onUnlock = [] { clockMs += 1000; };
        push(15002);
        state("stopped", 0, 0, 0);
    } else if (scenario("reasons")) {
        assert(Csi::start(origin, 15000));
        frame.rx_ctrl.cwb = 1;
        frame.mac[0] = 8; push(200); frame.mac[0] = 2;
        frame.dmac[0] = 8; push(300); frame.dmac[0] = 4;
        assert(Csi::poll(origin + 10000));
        state("insufficient", 0, 0, 10000, "no_samples");
        renewAt(10000);
        push(10500);
        assert(Csi::poll(origin + 20000));
        state("insufficient", 0, 0, 10000, "unsupported");
        renewAt(20000);
        push(20500);
        frame.rx_ctrl.cwb = 0;
        push(20501); // 不支持的格式不能占用本槽
        assert(Csi::poll(origin + 30000));
        state("insufficient", 1, 0, 9499, "sparse");
    } else if (scenario("filter")) {
        assert(Csi::start(origin, 15000));
        frame.mac[0] = 8; push(100); frame.mac[0] = 2;
        frame.dmac[0] = 8; push(200); frame.dmac[0] = 4;
        frame.rx_ctrl.channel = 7; push(300); frame.rx_ctrl.channel = 6;
        frame.rx_ctrl.cwb = 1; push(400); frame.rx_ctrl.cwb = 0;
        frame.rx_ctrl.secondary_channel = 1; push(500); frame.rx_ctrl.secondary_channel = 0;
        frame.len = 129; push(600); frame.len = 128;
        frame.buf = nullptr; push(700); frame.buf = data;
        frame.rx_ctrl.rx_state = 1; push(800); frame.rx_ctrl.rx_state = 0;
        push(900, 0);
        push(1000); push(1099);
        assert(Csi::poll(origin + 10000));
        state("insufficient", 1, 4, 9000, "dropped");
    } else if (scenario("poor")) {
        assert(Csi::start(origin, 15000));
        for (int t = 100; t <= 1000; t += 100) push(t);
        assert(Csi::poll(origin + 10000));
        state("insufficient", 10, 0, 9000, "gap");
        renewAt(10000);
        for (int t = 10500; t < 20000; t += 1000) push(t, 2, t % 2000 == 500);
        assert(Csi::poll(origin + 20000));
        state("insufficient", 10, 0, 1000, "unstable");
        renewAt(20000);
        for (int t = 20000; t < 30000; ++t) push(t);
        assert(Csi::poll(origin + 30000));
        state("calibrating", 100, 0, 100);
    } else if (scenario("admission")) {
        connected = false; assert(!Csi::start(origin, 15000)); connected = true;
        promiscuous = true; assert(!Csi::start(origin, 15000)); promiscuous = false;
        mode = 0; assert(!Csi::start(origin, 15000)); mode = WIFI_MODE_STA;
        ap[0] = 1; assert(!Csi::start(origin, 15000));
        ap[0] = sta[0]; assert(!Csi::start(origin, 15000)); ap[0] = 2;
        for (int i = Subscribe; i <= Enable; ++i) {
            failure = static_cast<Failure>(i);
            assert(!Csi::start(origin, 15000)); cleared();
        }
        failure = None;
        assert(Csi::start(origin, 15000));
        ap[0] = 6;
        assert(!Csi::poll(origin + 1000));
        state("stopped", 0, 0, 0);
    } else if (scenario("revoke")) {
        assert(Csi::start(origin, 15000));
        auto event = disconnectedEvent;
        auto old = receiver;
        auto context = rxContext;
        event(context, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, nullptr);
        assert(!Csi::poll(origin + 1) && Csi::stop() && Csi::start(origin, 15000));
        event(context, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, nullptr);
        clockMs = origin + 500;
        old(context, &frame);
        assert(Csi::poll(origin + 10000));
        state("insufficient", 0, 0, 10000, "no_samples");
        Csi::revoke();
        assert(!Csi::poll(origin + 10001));
    } else if (scenario("driver_stop")) {
        assert(Csi::start(origin, 15000));
        driverStopped = true; enabled = false;
        assert(Csi::stop()); cleared();
        driverStopped = false;
        assert(Csi::start(origin, 15000));
        driverStopped = true; enabled = false;
        failure = Detach;
        assert(!Csi::stop() && receiver && disconnectedEvent && !Csi::start(origin, 15000));
        driverStopped = false; enabled = true;
        failure = None;
        assert(Csi::stop()); cleared(); // 重启后须先禁用再注销
    } else if (scenario("cleanup")) {
        assert(Csi::start(origin, 15000));
        for (int i = Disable; i <= Unsubscribe; ++i) {
            failure = static_cast<Failure>(i);
            assert(!Csi::stop() && !Csi::start(origin, 15000));
            state("stopped", 0, 0, 0);
        }
        failure = None;
        assert(Csi::stop() && Csi::start(origin, 15000));
        onUnlock = [] { assert(!Csi::stop() && !Csi::start(origin, 15000)); };
        push(500);
        assert(!onUnlock && Csi::stop() && Csi::start(origin, 15000));
    } else return 1;
    assert(Csi::stop() && Csi::stop());
    cleared();
}
'''


class CsiSamplerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            raise RuntimeError('C++17 compiler required')
        (ROOT / 'tmp').mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / 'tmp', prefix='wifi-csi-sampler-')
        cls.addClassCleanup(temp.cleanup)
        folder = Path(temp.name)
        for name in ('core/FeatureFlags.h', 'esp_event.h', 'esp_timer.h', 'esp_wifi.h', 'freertos/FreeRTOS.h'):
            path = folder / name
            path.parent.mkdir(exist_ok=True)
            path.touch()
        source = folder / 'main.cpp'
        source.write_text(HARNESS, encoding='utf-8')
        cls.binary = source.with_suffix('.exe')
        subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-DFASTBEE_ENABLE_WIFI_CSI=1', '-DCONFIG_IDF_TARGET_ESP32S3=1',
                        '-DCONFIG_SOC_WIFI_CSI_SUPPORT=1', '-DCONFIG_ESP_WIFI_CSI_ENABLED=1',
                        '-I', str(folder), '-I', str(ROOT / 'include'), '-I', str(ROOT / 'src'),
                        str(source), '-o', str(cls.binary)], check=True, timeout=60)

    def check(self, name):
        subprocess.run([str(self.binary), name], check=True, timeout=10)


for scenario in ('profile', 'windows', 'filter', 'poor', 'admission', 'revoke', 'cleanup', 'lease',
                 'deadline', 'reasons', 'driver_stop', 'calibration', 'handoff', 'late_snapshot',
                 'slow', 'slow_gap', 'slow_switch', 'slow_cleanup', 'assisted', 'assisted_gap'):
    setattr(CsiSamplerTests, 'test_' + scenario, lambda self, name=scenario: self.check(name))
