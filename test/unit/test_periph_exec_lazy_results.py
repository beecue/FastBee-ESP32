"""Execute production lazy result storage and admission under allocation failure."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test.unit.test_screen_panel_contract import braced_block

ROOT = Path(__file__).resolve().parents[2]


class PeriphExecLazyResultsTests(unittest.TestCase):
    def test_context_pool_reclaims_payload_before_reuse_without_holding_pool_lock(self):
        self._exercise_context_pool(expected=0)

    def _exercise_context_pool(self, expected):
        # The real context, nested rule vectors, pool and mutex guards run
        # together. Only the RTOS primitives and String allocator are replaced.
        stubs = r'''
#pragma once
#include <atomic>
#include <cassert>
#include <cstdint>
#include <future>
#include <mutex>
#include <string>
#include <thread>
using TickType_t = uint32_t;
using SemaphoreHandle_t = std::mutex*;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr int pdTRUE = 1;
thread_local unsigned lockDepth = 0;
SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex; }
void vSemaphoreDelete(SemaphoreHandle_t m) { delete m; }
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t timeout) {
    assert(timeout == portMAX_DELAY);
    m->lock();
    ++lockDepth;
    return pdTRUE;
}
void xSemaphoreGive(SemaphoreHandle_t m) { --lockDepth; m->unlock(); }
#define xSemaphoreTakeRecursive xSemaphoreTake
#define xSemaphoreGiveRecursive xSemaphoreGive
std::atomic<int> allocations{0};
std::atomic<bool> pauseOnce{false};
std::promise<void> clearing, resumeClear;
template<class T> struct Counted : std::allocator<T> {
    template<class U> struct rebind { using other = Counted<U>; };
    T* allocate(size_t n) {
        ++allocations;
        return std::allocator<T>::allocate(n);
    }
    void deallocate(T* p, size_t n) {
        assert(lockDepth == 0);
        if (pauseOnce.exchange(false)) {
            clearing.set_value();
            resumeClear.get_future().wait();
        }
        assert(allocations.fetch_sub(1) > 0);
        std::allocator<T>::deallocate(p, n);
    }
};
using String = std::basic_string<char, std::char_traits<char>, Counted<char>>;
'''
        checks = r'''
#include "AsyncExecTypes.h"
void fill(AsyncExecContext& ctx) {
    ctx.receivedValue.assign(256, 'v');
    ctx.ruleCopy.scriptContent.assign(1024, 's');
    ctx.ruleCopy.actions.resize(MAX_ACTIONS_PER_RULE);
    ctx.ruleCopy.triggers.resize(MAX_TRIGGERS_PER_RULE);
    for (auto& action : ctx.ruleCopy.actions) action.actionValue.assign(128, 'a');
    for (auto& trigger : ctx.ruleCopy.triggers) trigger.compareValue.assign(128, 't');
    ctx.operationId = 42;
    ctx.ordinaryControl.operationDeadlineAt = 123;
}
int main() {
    AsyncExecContextPool pool;
    AsyncExecContext foreign;
    pool.release(nullptr);
    pool.release(&foreign);
    auto* first = pool.acquire();
    assert(first && !first->manager && !first->mqtt && !first->taskSlot);
    fill(*first);
    assert(allocations >= 2 + MAX_ACTIONS_PER_RULE + MAX_TRIGGERS_PER_RULE);
    pool.release(first);
    // Check before reacquisition or pool destruction could conceal retention.
    if (allocations != 0) return 81;
    pool.release(first);
    assert(pool.usedCount() == 0);
    first = pool.acquire();
    assert(first && !first->operationId && !first->ordinaryControl.operationDeadlineAt);
    assert(first->ruleCopy.actions.capacity() == 0 && first->ruleCopy.triggers.capacity() == 0);
    fill(*first);
    pauseOnce = true;
    auto started = clearing.get_future();
    std::thread owner([&]{ pool.release(first); });
    started.wait();
    // A second release while destruction is in progress must be a no-op.
    pool.release(first);
    assert(pool.usedCount() == 1);
    AsyncExecContext* others[AsyncExecContextPool::POOL_SIZE-1];
    for (auto& ctx : others) {
        ctx = pool.acquire();
        assert(ctx && ctx != first);
        fill(*ctx);
    }
    assert(!pool.acquire() && pool.exhaustCount() == 1);
    resumeClear.set_value();
    owner.join();
    auto* reused = pool.acquire();
    assert(reused == first && !reused->operationId && reused->receivedValue.empty());
    pool.release(reused);
    for (auto* ctx : others) {
        assert(ctx->operationId == 42 && ctx->receivedValue.size() == 256);
        pool.release(ctx);
    }
    assert(pool.usedCount() == 0 && allocations == 0);
}
'''
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        environment = dict(os.environ)
        environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
        header = (ROOT / "include/core/AsyncExecTypes.h").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="fastbee-async-pool-") as directory:
            folder = Path(directory)
            (folder / "Arduino.h").write_text(stubs, encoding="utf-8")
            (folder / "freertos").mkdir()
            for name in ("FreeRTOS.h", "semphr.h", "task.h"):
                (folder / "freertos" / name).write_text("#pragma once\n", encoding="utf-8")
            source, exe = folder / "pool.cpp", folder / "pool.exe"
            source.write_text(checks, encoding="utf-8")
            (folder / "AsyncExecTypes.h").write_text(header, encoding="utf-8")
            build = subprocess.run([compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra",
                                    "-Werror", "-I"+str(folder), "-I"+str(ROOT/"include"),
                                    "-I"+str(ROOT/"include/core"), str(source), "-o", str(exe)],
                                   capture_output=True, text=True, timeout=60, env=environment)
            self.assertEqual(0, build.returncode, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=10, env=environment)
            self.assertEqual(expected, run.returncode, run.stdout + run.stderr)

    def _operation_fixture(self, members=""):
        manager = (ROOT / "src/core/PeriphExecManager.cpp").read_text(encoding="utf-8")
        header = (ROOT / "include/core/PeriphExecManager.h").read_text(encoding="utf-8")
        types = (ROOT / "include/core/AsyncExecTypes.h").read_text(encoding="utf-8")
        production = []
        for marker in ("enum class AsyncExecStatus : uint8_t", "enum class AsyncExecError : uint8_t",
                       "struct AsyncExecActionTrace", "struct AsyncExecResult", "struct AsyncExecContext"):
            production.append(marker + " {" + braced_block(types, marker) + "};")
        production.append("class ExecutionResultHistory {" +
                          braced_block(header, "class ExecutionResultHistory") + "};")
        production.append("static bool isTerminalExecStatus(AsyncExecStatus status) {" +
                          braced_block(manager, "static bool isTerminalExecStatus") + "}")
        prefix = r'''
#include <cassert>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include "core/UartEventOrigin.h"
#include "core/NativeOutputControl.h"
#include "core/SensorConfigEpoch.h"
struct PeripheralManager {
 static PeripheralManager& getInstance() { static PeripheralManager value; return value; }
 bool isUartEventOriginCurrent(const FastBee::UartEventOrigin& origin) const {
  return origin.unbound() || origin.matches(FastBee::SensorConfigEpoch::current(), 71);
 }
};
using String=std::string;
constexpr size_t ASYNC_EXEC_ACTION_TRACE_LIMIT=4;
constexpr size_t ASYNC_EXEC_RESULT_HISTORY_LIMIT=6;
static bool failArray=false, lockAllowed=true;
static size_t arrayAttempts=0;
static size_t free8=50000, largest8=50000, afterAllocationFree8=50000;
void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept {
 ++arrayAttempts;
 if (failArray) return nullptr;
 free8=afterAllocationFree8;
 try { return ::operator new[](bytes); } catch (...) { return nullptr; }
}
namespace FastBee { namespace MemoryBudget {
static size_t available=50000;
size_t dramFree(){return available;}
size_t dram8Free(){return free8;}
size_t dram8Largest(){return largest8;}
}}
uint32_t clockMs = 1234;
unsigned long millis(){return clockMs;}
struct MutexGuard { explicit MutexGuard(int){} bool isLocked() const{return lockAllowed;} };
struct PeriphExecRule {
 struct Trigger { uint8_t triggerType=5, timerMode=0; unsigned intervalSec=10; };
 String id="rule", name="Rule";
 std::vector<int> actions={1,2};
 std::vector<Trigger> triggers={{}};
};
class PeriphExecManager;
class MQTTClient;
using SemaphoreHandle_t = unsigned*;
'''
        prefix += next(line for line in types.splitlines()
                       if line.startswith("static constexpr unsigned long ASYNC_EXEC_OPERATION_TIMEOUT_MS")) + "\n"
        declaration = r'''
class PeriphExecManager {
public:
 int _resultsMutex=1;
 ExecutionResultHistory executionResults;
 uint32_t _nextOperationId=0;
 bool ensureResultHistoryCapacity();
 bool recordResult(const AsyncExecResult& result);
 bool beginOperation(const PeriphExecRule& rule, bool asyncExecution,
                     uint8_t queuePosition, AsyncExecResult& operation,
                     const FastBee::UartEventOrigin& uartOrigin = {},
                     const FastBee::OrdinaryControlContext& control = {});
 std::vector<AsyncExecResult> getRecentResults();
''' + members + r'''
};
'''
        for signature in (
            "bool PeriphExecManager::ensureResultHistoryCapacity()",
            "bool PeriphExecManager::recordResult(const AsyncExecResult& result)",
            "bool PeriphExecManager::beginOperation(const PeriphExecRule& rule, bool asyncExecution, uint8_t queuePosition, AsyncExecResult& operation, const FastBee::UartEventOrigin& uartOrigin, const FastBee::OrdinaryControlContext& control)",
            "std::vector<AsyncExecResult> PeriphExecManager::getRecentResults()",
        ):
            marker = signature.split("(")[0]
            declaration += signature + " {" + braced_block(manager, marker) + "}\n"
        return prefix, production, declaration

    def test_deadline_wrap_rejects_expired_worker_jobs_and_preserves_unbounded_calls(self):
        self._exercise_worker_deadline(expected=0)

    def _exercise_worker_deadline(self, expected):
        members = r'''
 int _runningRulesMutex = 1;
 std::map<String, unsigned long> _runningRuleIds, _runningStartTime, _failureBackoff;
 struct Pool {
    unsigned returned = 0;
    void release(AsyncExecContext*) { ++returned; }
 } _contextPool;
 unsigned actions = 0;
 unsigned failureMode = 0;
 struct Action { bool success; };
 std::vector<Action> executeAllActions(const PeriphExecRule&, const String&, bool,
     size_t*, bool* completed, unsigned long, AsyncExecResult* trace) {
     ++actions;
     *completed = true;
     if (failureMode) {
         trace->actionTraceCount = 3;
         trace->errorCode = AsyncExecError::ACTION_FAILED;
         for (unsigned i=0; i<3; ++i) {
             auto& a=trace->actionTraces[i];
             a.index=i; a.actionType=i==2 ? 27 : 19; a.success=i!=2;
         }
         if(failureMode==2) trace->actionTraces[0].success=false;
         if(failureMode==3) trace->actionTraces[1].actionType=1;
         if(failureMode==4) trace->actionTraceTruncated=true;
         if(failureMode==5) *completed=false;
         if(failureMode==6) trace->actionTraces[2].actionType=1;
         if(failureMode==7) trace->errorCode=AsyncExecError::LOW_MEMORY;
         if(failureMode==12) {
             // U06: both reads failed and OLED submission succeeded.
             trace->errorCode=AsyncExecError::NONE;
             trace->actionTraces[0].success=false;
             trace->actionTraces[1].success=false;
             trace->actionTraces[2].success=true;
             return {{false},{false},{true}};
         }
         return {{true},{true},{false}};
     }
     return {{true}};
 }
 bool isRuleExecutionCurrent(const PeriphExecRule&) const { return failureMode!=0; }
 void dispatchPeriphExecEvent(const String&, const char*, const FastBee::UartEventOrigin&) {}
 void executeWorkerJob(AsyncExecContext*);
 void cancelWorkerJob(AsyncExecContext*);
'''
        prefix, production, declaration = self._operation_fixture(members)
        enums = (ROOT / "include/core/PeripheralExecution.h").read_text(encoding="utf-8")
        for name in ("ExecActionType", "ExecTriggerType"):
            signature = "enum class " + name + " : uint8_t"
            prefix += signature + " {" + braced_block(enums, signature) + "};\n"
        prefix += r'''
#include <map>
#define LOG_DEBUGF(...) ((void)0)
struct Logger {
    void warningf(const char*, ...) {}
    void infof(const char*, ...) {}
} LOGGER;
constexpr unsigned MALLOC_CAP_8BIT = 1;
uint32_t heap_caps_get_free_size(unsigned) { return free8; }
struct { uint32_t getFreeHeap() const { return free8; } } ESP;
using UBaseType_t = unsigned;
unsigned uxTaskGetStackHighWaterMark(void*) { return 8192; }
void xSemaphoreGive(SemaphoreHandle_t counter) { ++*counter; }
'''
        for filename, signature in (
            ("PeriphExecManager.cpp", "static bool freshSampleAfterDisplayFailure(const PeriphExecRule& rule, const AsyncExecResult& result)"),
            ("PeriphExecManager.cpp", "void PeriphExecManager::executeWorkerJob(AsyncExecContext* ctx)"),
            ("PeriphExecWorkers.cpp", "void PeriphExecManager::cancelWorkerJob(AsyncExecContext* ctx)"),
            ("PeriphExecExecutor.cpp", "bool operationDeadlineReached(unsigned long deadlineAt, unsigned long now = millis())"),
        ):
            source = (ROOT / "src/core" / filename).read_text(encoding="utf-8")
            declaration += signature + " {" + braced_block(source, signature) + "}\n"
        checks = r'''
int main() {
    // Run the real worker completion path. Even an isolated display failure
    // stays failed, but only the next fresh sampling tick is eligible.
    for (unsigned mode=1; mode<=12; ++mode) {
        PeriphExecManager manager;
        manager.failureMode=mode;
        AsyncExecContext ctx{};
        ctx.ruleCopy.actions={19,19,27};
        auto& trigger=ctx.ruleCopy.triggers[0];
        if(mode==8) trigger.triggerType=0;
        if(mode==9) trigger.timerMode=1;
        if(mode==10) trigger.intervalSec=1;
        if(mode==11) ctx.ruleCopy.triggers.push_back({});
        AsyncExecResult admitted;
        clockMs=10000;
        unsigned permits=0;
        assert(manager.beginOperation(ctx.ruleCopy,true,1,admitted));
        ctx.manager=&manager;ctx.operationId=admitted.operationId;
        ctx.queuedAt=admitted.queuedAt;ctx.deadlineAt=admitted.deadlineAt;ctx.taskSlot=&permits;
        manager.executeWorkerJob(&ctx);
        const auto results=manager.getRecentResults();
        assert(results.size()==1 && results.front().status==AsyncExecStatus::FAILED);
        assert(manager.actions==1 && permits==1 && manager._contextPool.returned==1);
        if(mode==12) {
            const auto& result=results.front();
            assert(result.errorCode==AsyncExecError::ACTION_FAILED);
            assert(!result.actionTraceTruncated && result.actionTraceCount==3);
            for(unsigned i=0; i<3; ++i) {
                const auto& action=result.actionTraces[i];
                assert(action.index==i && action.actionType==(i==2 ? 27 : 19));
                assert(action.success==(i==2));
            }
        }
        if(mode==1) assert(manager._failureBackoff.empty());
        else assert(manager._failureBackoff.at("rule")==40000);
    }
    constexpr uint32_t wrap = UINT32_MAX - 29999U;
    struct Case {
        uint32_t queued, started, deadline;
        AsyncExecStatus expected;
        bool unbounded = false;
    };
    using S = AsyncExecStatus;
    for (const auto& item : {
        Case{wrap, 0, UINT32_MAX, S::TIMED_OUT},
        Case{wrap, 1, UINT32_MAX, S::TIMED_OUT},
        Case{wrap, UINT32_MAX, UINT32_MAX, S::TIMED_OUT},
        Case{wrap, UINT32_MAX-1, UINT32_MAX, S::COMPLETED},
        Case{wrap-1, UINT32_MAX, UINT32_MAX, S::TIMED_OUT},
        Case{wrap+1, 0, 1, S::COMPLETED},
        Case{wrap+1, 1, 1, S::TIMED_OUT},
        Case{1234, 31233, 31234, S::COMPLETED},
        Case{1234, 31234, 31234, S::TIMED_OUT},
        Case{wrap, 0, UINT32_MAX, S::CANCELLED},
        Case{1234, 91234, 0, S::COMPLETED, true}
    }) {
        PeriphExecManager manager;
        AsyncExecContext ctx{};
        AsyncExecResult admitted;
        unsigned permits = 0;
        clockMs = item.queued;
        assert(manager.beginOperation(ctx.ruleCopy, true, 1, admitted));
        ctx.operationId = admitted.operationId;
        ctx.queuedAt = admitted.queuedAt;
        // Host unsigned long may be 64 bits. The ESP32 handoff is 32 bits.
        ctx.deadlineAt = item.unbounded ? 0 : static_cast<uint32_t>(admitted.deadlineAt);
        ctx.manager = &manager;
        ctx.taskSlot = &permits;
        clockMs = item.started;
        if (item.expected == S::CANCELLED) manager.cancelWorkerJob(&ctx);
        else manager.executeWorkerJob(&ctx);
        if (item.expected == S::TIMED_OUT && manager.actions != 0) return 82;
        assert(ctx.deadlineAt == item.deadline);
        assert(manager.actions == (item.expected == S::COMPLETED ? 1U : 0U));
        if (item.expected != S::CANCELLED)
            assert(operationDeadlineReached(ctx.deadlineAt) == (item.expected == S::TIMED_OUT));
        const auto results = manager.getRecentResults();
        assert(results.size() == 1 && results[0].operationId == ctx.operationId);
        assert(results[0].status == item.expected);
        if (item.expected == S::TIMED_OUT)
            assert(results[0].errorCode == AsyncExecError::DEADLINE_EXCEEDED);
        if (item.expected == S::CANCELLED)
            assert(results[0].errorCode == AsyncExecError::CANCELLED_BY_SYSTEM);
        assert(permits == 1 && manager._contextPool.returned == 1);
    }
}
'''
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        environment = dict(os.environ)
        environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
        with tempfile.TemporaryDirectory(prefix="fastbee-worker-deadline-") as directory:
            source, exe = Path(directory) / "deadline.cpp", Path(directory) / "deadline.exe"
            source.write_text(prefix + "\n".join(production) + declaration + checks, encoding="utf-8")
            build = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                    "-I"+str(ROOT/"include"), str(source), "-o", str(exe)],
                                   capture_output=True, text=True, timeout=60, env=environment)
            self.assertEqual(0, build.returncode, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True,
                                 timeout=10, env=environment)
            self.assertEqual(expected, run.returncode, run.stdout + run.stderr)

    def test_real_storage_and_manager_admission_recover_without_losing_active_results(self):
        prefix, production, declaration = self._operation_fixture()
        checks = r'''
// Use the production TLS/Web predicates with the same sampled heap as the
// instrumented first history allocation. The existing fixture mocks only the probes.
#define MemoryBudget AdmissionLimits
#include "core/MemoryBudget.h"
#undef MemoryBudget
int main(){
 PeriphExecManager m;
 PeriphExecRule rule;
 AsyncExecResult admitted;
 assert(arrayAttempts==0 && m.getRecentResults().empty());
 const auto stale=FastBee::UartEventOrigin::captured(FastBee::SensorConfigEpoch::current(),70);
 assert(!m.beginOperation(rule,true,1,admitted,stale));
 assert(admitted.errorCode==AsyncExecError::UART_SOURCE_UNCONFIRMED && arrayAttempts==0);
 assert(m._nextOperationId==0 && m.getRecentResults().empty());
 FastBee::MemoryBudget::available=11999; free8=11999;
 assert(!m.beginOperation(rule,true,1,admitted));
 assert(arrayAttempts==0 && admitted.operationId==0 && m._nextOperationId==0);
 FastBee::MemoryBudget::available=50000;
 const size_t requiredBytes=sizeof(AsyncExecResult)*ASYNC_EXEC_RESULT_HISTORY_LIMIT;
 free8=12000+requiredBytes-1;
 assert(!m.beginOperation(rule,true,1,admitted));
 assert(arrayAttempts==0 && admitted.operationId==0);
 free8=50000; largest8=requiredBytes-1;
 assert(!m.beginOperation(rule,true,1,admitted));
 assert(arrayAttempts==0 && m._nextOperationId==0);
 largest8=50000; afterAllocationFree8=11999;
 assert(!m.beginOperation(rule,true,1,admitted));
 assert(!m.executionResults.hasCapacity() && m.executionResults.size()==0);
 assert(admitted.operationId==0 && m._nextOperationId==0);
 free8=50000; afterAllocationFree8=50000;
 failArray=true;
 for(int i=0;i<3;++i) {
  assert(!m.beginOperation(rule,true,1,admitted));
  assert(m.executionResults.size()==0 && admitted.operationId==0 && m._nextOperationId==0);
 }
 failArray=false;
 // A Web response is still live. The first rule can start, but the new
 // sample after allocating its history must defer a concurrent TLS retry.
 using Limits=FastBee::AdmissionLimits;
 largest8=Limits::MQTTS_MIN_LARGEST_BLOCK;
 afterAllocationFree8=Limits::MQTTS_MIN_DRAM_FREE-1;
 free8=afterAllocationFree8+requiredBytes;
 assert(Limits::canAttemptMqtts(free8,largest8,true));
 assert(m.beginOperation(rule,true,1,admitted));
 assert(!Limits::canAttemptMqtts(free8,largest8,true));
 assert(!Limits::isSevereWebPressure8(free8,largest8,0));
 free8=50000; --largest8;
 assert(!Limits::canAttemptMqtts(free8,largest8,true));
 ++largest8;
 assert(Limits::canAttemptMqtts(free8,largest8,true));
 largest8=afterAllocationFree8=50000;
 const size_t attemptsAfterAdmission=arrayAttempts;
 assert(admitted.operationId==1 && admitted.status==AsyncExecStatus::PENDING);
 assert(m.getRecentResults()[0].ruleName=="Rule");
 for(int i=1;i<6;++i) assert(m.beginOperation(rule,true,1,admitted));
 assert(!m.beginOperation(rule,true,1,admitted));
 assert(m.executionResults.size()==6 && m._nextOperationId==6);
 AsyncExecResult terminal=m.getRecentResults()[0];
 terminal.status=AsyncExecStatus::COMPLETED;
 terminal.actionTraceCount=1;
 terminal.actionTraces[0].success=true;
 FastBee::MemoryBudget::available=0; free8=0; largest8=0; failArray=true;
 assert(m.recordResult(terminal));
 assert(m.getRecentResults()[0].actionTraces[0].success);
 assert(arrayAttempts==attemptsAfterAdmission);
 FastBee::MemoryBudget::available=50000;
 // Capacity already exists, but wider internal RAM cannot pay for new Strings.
 // Existing completion updates must still work; new admission must not evict
 // the completed result or consume an operation id until byte RAM recovers.
 free8=11999; largest8=11999;
 const auto beforePressure=m.getRecentResults();
 if(m.beginOperation(rule,false,0,admitted)) return 86;
 assert(admitted.operationId==0 && m._nextOperationId==6);
 AsyncExecResult newResult=terminal; newResult.operationId=999;
 if(m.recordResult(newResult)) return 86;
 assert(m.getRecentResults().size()==beforePressure.size());
 assert(m.getRecentResults()[0].operationId==terminal.operationId);
 assert(m.getRecentResults()[0].status==AsyncExecStatus::COMPLETED);
 assert(arrayAttempts==attemptsAfterAdmission);
 free8=12000; largest8=12000;
 assert(m.beginOperation(rule,false,0,admitted));
 assert(admitted.operationId==7 && !admitted.asyncExecution);
 assert(m.getRecentResults()[0].operationId==2);
 for(int i=0;i<100;++i) {
  terminal=m.getRecentResults().back(); terminal.status=AsyncExecStatus::FAILED;
  assert(m.recordResult(terminal));
  assert(m.beginOperation(rule,true,1,admitted));
  assert(m.executionResults.size()==6);
 }
 assert(arrayAttempts==attemptsAfterAdmission);
 for(int i=0;i<5;++i) assert(m.getRecentResults()[i].operationId==static_cast<uint32_t>(i+2));
 PeriphExecManager untracked;
 free8=50000; largest8=50000;
 terminal.operationId=42;
 assert(!untracked.recordResult(terminal));
 assert(untracked.getRecentResults().empty());
 failArray=false;
 assert(untracked.recordResult(terminal));
 assert(untracked.getRecentResults()[0].operationId==42);
 lockAllowed=false;
 const size_t previousAttempts=arrayAttempts;
 PeriphExecManager busy;
 assert(!busy.beginOperation(rule,true,1,admitted));
 assert(!busy.recordResult(terminal));
 assert(arrayAttempts==previousAttempts && busy.executionResults.size()==0);
 lockAllowed=true;
 PeriphExecManager sourceBound;
 const auto origin=FastBee::UartEventOrigin::captured(FastBee::SensorConfigEpoch::current(),71);
 FastBee::OrdinaryControlContext control;
 control.request.actor.source=FastBee::OrdinaryControl::Source::Rule;
 control.request.actor.identity=99; control.request.operation=123;
 control.configEpoch=origin.configEpoch; control.uartOrigin=origin;
 assert(sourceBound.beginOperation(rule,true,1,admitted,origin,control));
 assert(admitted.ordinaryControl.request.actor.identity==99);
 assert(admitted.ordinaryControl.request.operation==123);
 assert(admitted.ordinaryControl.configEpoch==origin.configEpoch);
 assert(admitted.uartOrigin.matches(origin.configEpoch,71));
 assert(admitted.peripheralConfigEpoch==origin.configEpoch);
 const auto history=sourceBound.getRecentResults();
 FastBee::SensorConfigEpoch::advance();
 assert(!sourceBound.beginOperation(rule,false,0,admitted,origin));
 assert(sourceBound.getRecentResults().size()==history.size() && sourceBound._nextOperationId==1);
 assert(sourceBound.getRecentResults()[0].uartOrigin.configEpoch==origin.configEpoch);
}
'''
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        with tempfile.TemporaryDirectory(prefix="fastbee-lazy-results-") as directory:
            source = Path(directory) / "test.cpp"
            source.write_text(prefix + "\n".join(production) + declaration + checks, encoding="utf-8")
            executable = Path(directory) / "test.exe"
            environment = dict(os.environ)
            environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
            build = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                    '-I'+str(ROOT/'include'),
                                    str(source), "-o", str(executable)], capture_output=True,
                                   text=True, timeout=60, env=environment)
            self.assertEqual(0, build.returncode, build.stdout + build.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True,
                                 timeout=10, env=environment)
            self.assertEqual(0, run.returncode, run.stdout + run.stderr)
            # Each previous wide-pool guard independently admits work with
            # insufficient byte-addressable RAM once history capacity exists.
            for signature in ("bool PeriphExecManager::beginOperation",
                              "bool PeriphExecManager::recordResult"):
                body = braced_block(declaration, signature)
                old_body = body.replace("MemoryBudget::dram8Free() < 12000",
                                        "MemoryBudget::dramFree() < 12000")
                self.assertNotEqual(body, old_body)
                mutant = declaration.replace(body, old_body, 1)
                source.write_text(prefix + "\n".join(production) + mutant + checks,
                                  encoding="utf-8")
                build = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                        '-I'+str(ROOT/'include'),
                                        str(source), "-o", str(executable)], capture_output=True,
                                       text=True, timeout=60, env=environment)
                self.assertEqual(0, build.returncode, build.stdout + build.stderr)
                run = subprocess.run([str(executable)], capture_output=True, text=True,
                                     timeout=10, env=environment)
                self.assertEqual(86, run.returncode, signature + run.stdout + run.stderr)

    def test_startup_and_worker_pause_do_not_allocate_or_discard_result_history(self):
        source = (ROOT / "src/core/PeriphExecManager.cpp").read_text(encoding="utf-8")
        source += '\n' + (ROOT / 'src/core/PeriphExecWorkers.cpp').read_text(encoding="utf-8")
        initialize = braced_block(source, "bool PeriphExecManager::initialize()")
        self.assertNotIn("executionResults.reserve", initialize)
        self.assertNotIn("executionResults.ensureCapacity", initialize)
        for name in ("suspendWorkersForMemory", "resumeWorkersAfterMemory"):
            body = braced_block(source, "bool PeriphExecManager::" + name + "()")
            self.assertNotIn("executionResults", body)


if __name__ == "__main__":
    unittest.main()
