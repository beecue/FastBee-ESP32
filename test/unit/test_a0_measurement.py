"""Exercise the opt-in firmware sampler with simulated task and heap counters."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class A0MeasurementTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        (ROOT / "tmp").mkdir(exist_ok=True)
        cls.tmp = tempfile.TemporaryDirectory(prefix="fastbee-a0m-", dir=ROOT / "tmp")
        cls.addClassCleanup(cls.tmp.cleanup)
        path = Path(cls.tmp.name)
        (path / "freertos").mkdir()
        (path / "Arduino.h").write_text(r"""
#include <cstdio>
#include <cassert>
#include <cstdint>
uint32_t clockMs, low = 3900, task = 42;
bool locked;
uint32_t millis() { return clockMs; }
struct Output {
    void write(const uint8_t* p, size_t n) {
        assert(!locked);
        std::fwrite(p, 1, n, stdout);
    }
} Serial;
""")
        (path / "esp_timer.h").write_text("int64_t esp_timer_get_time(){static int64_t t; return ++t;}")
        (path / "freertos/FreeRTOS.h").write_text(r"""
using portMUX_TYPE = int;
constexpr int portMUX_INITIALIZER_UNLOCKED = 0, pdTRUE = 1, eRunning = 0;
void portENTER_CRITICAL(int*) { assert(!locked); locked = true; }
void portEXIT_CRITICAL(int*) { assert(locked); locked = false; }
""")
        (path / "freertos/task.h").write_text(r"""
struct TaskStatus_t { uint32_t xTaskNumber, usStackHighWaterMark; };
void vTaskGetInfo(void* handle, TaskStatus_t* s, int water, int state) {
    assert(!locked && handle == nullptr && water == pdTRUE && state == eRunning);
    *s = {task, 2096};
}
""")
        (path / "esp_heap_caps.h").write_text(r"""
enum { MALLOC_CAP_INTERNAL=1, MALLOC_CAP_DMA=2, MALLOC_CAP_8BIT=4, MALLOC_CAP_SPIRAM=8 };
struct multi_heap_info_t { uint32_t total_free_bytes, minimum_free_bytes, largest_free_block; };
void heap_caps_get_info(multi_heap_info_t* p, uint32_t caps) {
    assert(!locked);
    if (caps == 5) *p = {30072, low, 20468};
    else if (caps == 7) *p = {22432, 1388, 20468};
    else assert(caps == 12);
}
""")
        (path / "main.cpp").write_text(r"""
#include "systems/A0Measurement.cpp"
int main(int argc, char**) {
#if defined(FASTBEE_A0_MEASURE) && FASTBEE_A0_MEASURE
    using namespace FastBee::A0;
    if (argc == 1) {
        boot("init");
        low = 0;
        event("status-copy", 1774);
        task = 43;
        clockMs = 49; poll();
        clockMs = 50; poll();
        clockMs = 15000; poll(); poll();
    } else if (argc == 2) {
        for (int i = 0; i < 8; ++i) event("worker", i);
        for (clockMs = 50; clockMs <= 250; clockMs += 50) poll();
        event("mqtt-exit", 8); poll();
    } else {
        clockMs = UINT32_MAX - 2; poll();
        clockMs = 20; poll();
        clockMs = 15000; poll();
    }
#else
    (void)argc;
#endif
}
""")
        compiler = shutil.which("g++") or shutil.which("clang++")
        cls.enabled = path / "on.exe"
        cls.disabled = path / "off.exe"
        cls.zero = path / "zero.exe"
        for flags, target in [(["-DESP_PLATFORM", "-DFASTBEE_A0_MEASURE=1"], cls.enabled),
                              (["-DESP_PLATFORM", "-DFASTBEE_A0_MEASURE=0"], cls.zero),
                              ([], cls.disabled)]:
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags,
                            "-I", str(path), "-I", str(ROOT / "include"), "-I", str(ROOT / "src"),
                            str(path / "main.cpp"), "-o", str(target)], check=True, timeout=60)

    def rows(self, *args):
        data = subprocess.check_output([self.enabled, *args], text=True, timeout=10)
        return [line.split() for line in data.splitlines()]

    def test_disabled_has_no_output_or_sdk_dependency(self):
        self.assertEqual(subprocess.check_output([self.disabled], timeout=10), b"")
        self.assertEqual(subprocess.check_output([self.zero], timeout=10), b"")

    def test_owning_task_and_overlapping_pools_are_recorded_before_drain(self):
        rows = self.rows()
        self.assertEqual([r[1] for r in rows], ["init", "status-copy", "loop"])
        self.assertEqual(rows[0][3:12], "42 2096 30072 3900 20468 22432 1388 20468 0".split())
        self.assertEqual(rows[1][3:12], "42 2096 30072 0 20468 22432 1388 20468 1774".split())
        self.assertEqual(rows[2][3], "43")

    def test_overflow_is_counted_and_queue_recovers(self):
        rows = self.rows("flood")
        self.assertEqual([int(r[11]) for r in rows], [0, 1, 2, 3, 4, 8])
        self.assertTrue(all(r[-1] == "3" for r in rows))

    def test_clock_wrap(self):
        self.assertEqual([int(r[2]) for r in self.rows("clock", "wrap")], [4294967293, 15000])
