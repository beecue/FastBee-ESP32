"""Run real foreground request/maintenance methods with a controlled task clock."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test.unit.test_screen_panel_contract import braced_block

ROOT = Path(__file__).resolve().parents[2]


class WebForegroundSamplingTests(unittest.TestCase):
    def test_continuous_preview_preserves_sampling_with_real_memory_guards(self):
        source = (ROOT / "src/network/WebHandlerContext.cpp").read_text(encoding="utf-8")
        note = braced_block(source, "void WebHandlerContext::noteWebRequestActivity(")
        maintain = braced_block(source, "void WebHandlerContext::maintainWebForegroundTaskBudget()")
        manager = (ROOT / "src/network/WebConfigManager.cpp").read_text(encoding="utf-8")
        active = braced_block(manager, "bool WebConfigManager::isForegroundRequestActive() const")
        busy = braced_block(manager, "bool WebConfigManager::isWebBusy() const")
        cpp = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include "core/ChipConfig.h"
#include "core/MemoryBudget.h"
#include "protocols/MqttClientLease.h"
// Captured COM15 steady state while status requests are active.
uint32_t nowMs=1000, freeBytes=30552, largestBytes=16372;
bool psram=true;
unsigned long millis(){return nowMs;}
namespace FastBee { bool psramAvailableForJson(){return psram;} }
#define LOG_INFO(...) ((void)0)
struct HealthMonitor {bool severe=false;bool isMemorySevere(){return severe;}};
struct TaskManager {
 bool timer=true,network=true;unsigned enables=0,disables=0;uint32_t lastTimerRun=0;
 bool disableTask(const char* name){
   if(std::strcmp(name,"periph_exec_timer")==0){if(timer){timer=false;++disables;}return true;}
   network=false;return true;
 }
 bool enableTask(const char* name){
   if(std::strcmp(name,"periph_exec_timer")==0){if(!timer){timer=true;++enables;lastTimerRun=nowMs;}return true;}
   network=true;return true;
 }
};
class MQTTClient {public: unsigned yields=0;void yieldToWeb(){++yields;}};
struct ProtocolManager {
 MQTTClient mqtt; FastBee::MqttClientLifetime lifetime;
 FastBee::MqttClientLease acquireMQTTClient(){
  FastBee::MqttClientLifetime::Read read(lifetime);
  return FastBee::MqttClientLease(std::move(read), &mqtt);
 }
};
struct FastBeeFramework {
 TaskManager task;HealthMonitor monitor;ProtocolManager protocol;
 static FastBeeFramework* getInstance(){static FastBeeFramework fw;return &fw;}
 TaskManager* getTaskManager(){return &task;}
 HealthMonitor* getHealthMonitor(){return &monitor;}
 ProtocolManager* getProtocolManager(){return &protocol;}
};
struct WebConfigManager {unsigned requests=0;void trackWebRequest(){++requests;}};
struct WebHandlerContext {
 std::atomic<uint32_t> webForegroundUntilMs{0};
 std::atomic<bool> webForegroundModeActive{false},webForegroundDeadlineArmed{false};
 bool transfer=false;
 bool isStaticTransferActive()const{return transfer;}
 WebConfigManager config;WebConfigManager* webConfigManager=&config;
 void noteWebRequestActivity(unsigned long holdMs=3500,bool staticRequest=false){NOTE}
 void maintainWebForegroundTaskBudget(){MAINTAIN}
};
struct Observer {
 WebHandlerContext* ctx;
 bool isForegroundRequestActive()const{ACTIVE_BODY}
 bool isWebBusy()const{BUSY_BODY}
};
int main(){
 auto& fw=*FastBeeFramework::getInstance();WebHandlerContext context;
 Observer observer{&context};
 nowMs=0x90000000U;
 assert(!observer.isForegroundRequestActive() && !observer.isWebBusy());
 // Every 3 seconds a preview poll extends the 3.5 second hold. Acquisition
 // remains schedulable; repeated requests must not reset enabled task time.
 unsigned timerTicks=0;
 for(nowMs=1000;nowMs<=121000;nowMs+=1000){
   if((nowMs-1000)%3000==0)context.noteWebRequestActivity();
   context.maintainWebForegroundTaskBudget();
   assert(fw.task.timer && !fw.task.network);
   if(nowMs-fw.task.lastTimerRun>=10000){++timerTicks;fw.task.lastTimerRun=nowMs;}
 }
 assert(timerTicks==12 && fw.task.disables==0 && context.config.requests==41);
 assert(fw.protocol.mqtt.yields==41); // MQTT foreground yielding is retained
 // Real internal shortage must pause even with plenty of external memory.
 freeBytes=14999;context.noteWebRequestActivity();assert(!fw.task.timer);
 freeBytes=30552;largestBytes=4095;context.noteWebRequestActivity();assert(!fw.task.timer);
 largestBytes=18000;fw.monitor.severe=true;context.noteWebRequestActivity();assert(!fw.task.timer);
 fw.monitor.severe=false;context.noteWebRequestActivity();assert(fw.task.timer);
 assert(fw.task.enables==1); // recover during continuous polling, not only idle
 // With no PSRAM, a small internal reserve still pauses every target.
 psram=false;context.noteWebRequestActivity();assert(!fw.task.timer);
 nowMs+=3500;context.maintainWebForegroundTaskBudget();
 assert(fw.task.timer && fw.task.network && !context.webForegroundModeActive);
 freeBytes=37316;largestBytes=21492;
#if CHIP_IS_ESP32C3
 // Reproduce the old C3 stall: each API response renews the hold. Each
 // ten-second interval must still be runnable for more than three minutes.
 unsigned samples=0;
 fw.task.lastTimerRun=nowMs;
 for(unsigned i=1;i<=200;++i){
   nowMs+=1000;
   if(i%2==1)context.noteWebRequestActivity();
   context.maintainWebForegroundTaskBudget();
   assert(fw.task.timer && !fw.task.network);
   if(nowMs-fw.task.lastTimerRun>=10000){++samples;fw.task.lastTimerRun=nowMs;}
 }
 assert(samples==20);
 context.noteWebRequestActivity(5000,true);assert(!fw.task.timer);
 context.transfer=true;context.noteWebRequestActivity();assert(!fw.task.timer);
 context.transfer=false;context.noteWebRequestActivity();assert(fw.task.timer);
 freeBytes=FastBee::MemoryBudget::GUARD_WARN_DRAM_FREE-1;
 context.noteWebRequestActivity();assert(!fw.task.timer);
 ++freeBytes;largestBytes=CHIP_WEB_RESERVE_RESUME_LARGEST_BLOCK-1;
 context.noteWebRequestActivity();assert(!fw.task.timer);
 ++largestBytes;context.noteWebRequestActivity();assert(fw.task.timer);
 fw.monitor.severe=true;context.noteWebRequestActivity();assert(!fw.task.timer);
 fw.monitor.severe=false;context.noteWebRequestActivity();assert(fw.task.timer);
#else
 context.noteWebRequestActivity();assert(!fw.task.timer);
#endif
 nowMs+=5000;context.maintainWebForegroundTaskBudget();
 assert(fw.task.timer && fw.task.network);
 // When initially pressured, a capable target recovers during the next poll.
 psram=true;freeBytes=10000;context.noteWebRequestActivity();assert(!fw.task.timer);
 nowMs+=1000;freeBytes=39000;context.noteWebRequestActivity();assert(fw.task.timer);
 nowMs+=3500;context.maintainWebForegroundTaskBudget();
 // Renew a pre-wrap hold past zero, then reject a shorter overlapping hold.
 nowMs=0xfffff000U;context.noteWebRequestActivity(3000);
 nowMs=0xffffff00U;context.noteWebRequestActivity(5000);
 assert(context.webForegroundUntilMs==4744);
 context.noteWebRequestActivity(50);
 context.maintainWebForegroundTaskBudget();assert(!fw.task.network);
 nowMs=4743;context.maintainWebForegroundTaskBudget();assert(!fw.task.network);
 nowMs=4744;context.maintainWebForegroundTaskBudget();assert(fw.task.network);
 // A stale inactive timestamp must not reactivate a long-expired hold.
 nowMs=0xffffff00U;context.noteWebRequestActivity(256);
 assert(observer.isForegroundRequestActive() && observer.isWebBusy());
 nowMs=0;context.maintainWebForegroundTaskBudget();assert(fw.task.network);
 nowMs=4;context.noteWebRequestActivity(500);
 nowMs=504;context.maintainWebForegroundTaskBudget();assert(fw.task.network);
 nowMs=0x90000000U;
 assert(!observer.isForegroundRequestActive() && !observer.isWebBusy());
 context.transfer=true;
 assert(!observer.isForegroundRequestActive() && observer.isWebBusy());
}
'''.replace("NOTE", note).replace("MAINTAIN", maintain).replace("ACTIVE_BODY", active).replace("BUSY_BODY", busy)
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        with tempfile.TemporaryDirectory(prefix="fastbee-web-sampling-") as directory:
            base = Path(directory)
            # MemoryBudget reads the same INTERNAL|8BIT values used on target.
            (base / "esp_heap_caps.h").write_text('''#pragma once
#include <cstdint>
#include <cstdlib>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
extern uint32_t freeBytes, largestBytes;
inline uint32_t heap_caps_get_free_size(int caps){return caps==3?freeBytes:4000000;}
inline uint32_t heap_caps_get_largest_free_block(int caps){return caps==3?largestBytes:3000000;}
inline void* heap_caps_malloc(size_t bytes, int){return std::malloc(bytes);}
inline void heap_caps_free(void* pointer){std::free(pointer);}
''', encoding="utf-8")
            # This fixture constructs the lifetime on its native stack (internal
            # DRAM). PSRAM placement/OOM are covered by the atomic-storage suite.
            (base / "esp_memory_utils.h").write_text(
                '#pragma once\ninline bool esp_ptr_in_dram(const void*) { return true; }\n',
                encoding="utf-8")
            program = base / "sampling.cpp"
            program.write_text(cpp, encoding="utf-8")
            executable = base / ("sampling.exe" if os.name == "nt" else "sampling")
            for target in ("ESP32S3", "ESP32C3"):
                with self.subTest(target=target):
                    result = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                             "-DESP_PLATFORM=1", f"-DCONFIG_IDF_TARGET_{target}=1",
                                             f"-I{base}", f"-I{ROOT / 'include'}",
                                             str(program), "-o", str(executable)],
                                            capture_output=True, text=True, timeout=40)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
