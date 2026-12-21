"""Compile production worker demand and lifecycle, including concurrent admission."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class WorkerDemandLifecycleTests(unittest.TestCase):
    def test_production_demand_suspend_recovery_and_concurrent_creation(self):
        self._exercise_lifecycle(budgeted=False)

    def test_s3_budgeted_dormancy_and_first_request(self):
        self._exercise_lifecycle(budgeted=True)

    def _exercise_lifecycle(self, budgeted):
        source = (ROOT / 'src/core/PeriphExecManager.cpp').read_text(encoding='utf8')
        source += '\n' + (ROOT / 'src/core/PeriphExecWorkers.cpp').read_text(encoding='utf8')
        production = '\n'.join(definition(source, signature) for signature in (
            'bool PeriphExecManager::shouldAvoidSyncFallback(',
            'void PeriphExecManager::initializeWorkerPool(',
            'static bool requiresWorkerForColdDispatch(',
            'bool PeriphExecManager::ruleRequiresWorkerPool(',
            'bool PeriphExecManager::hasWorkerPoolDemandLocked(',
            'bool PeriphExecManager::ensureWorkerPoolForRule(',
            'bool PeriphExecManager::suspendWorkersForMemory(',
            'bool PeriphExecManager::resumeWorkersAfterMemory(',
        ))
        enums = definition((ROOT / 'include/core/PeripheralExecution.h').read_text(encoding='utf8'),
                           'enum class ExecActionType') + ';'
        predicates = (ROOT / 'include/core/NativeOutputDispatch.h').read_text(encoding='utf8')
        harness = r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>
struct String : std::string { using std::string::string; bool isEmpty()const{return empty();} };
#define pdMS_TO_TICKS(x) (x)
bool CHIP_IS_CLASSIC_ESP32=true;
int FASTBEE_USE_PSRAM=0;
constexpr unsigned MAX_ACTIONS_PER_RULE=4;
enum class PeripheralType {GPIO_DIGITAL_OUTPUT=12,GPIO_ANALOG_OUTPUT=16,GPIO_PWM_OUTPUT=17,DAC=18,OTHER=99};
struct PeripheralConfig {PeripheralType type=PeripheralType::OTHER;bool modbus=false,expander=false;
    struct {struct {bool passive=false;} gpio;} params;
    bool isModbusPeripheral()const{return modbus;}bool isExpanderChannel()const{return expander;}};
struct PeripheralManager {std::map<String,PeripheralConfig> targets;
    static PeripheralManager& getInstance(){static PeripheralManager pm;return pm;}
    bool getPeripheralSnapshot(const String& id,PeripheralConfig& cfg){auto it=targets.find(id);
        if(it==targets.end())return false;
        cfg=it->second;return true;}};
struct ExecAction {String targetPeriphId;uint8_t actionType=10;uint16_t syncDelayMs=0;};
struct PeriphExecRule {bool enabled=true;std::vector<ExecAction> actions;};
struct Log {void info(const char*){}void warning(const char*){}} LOGGER;
std::atomic<int> created{0}; bool headroom=true, beginOk=true, shutdownOk=true;
std::atomic<int> shutdownCalls{0},shutdownInside{0},shutdownMaxInside{0};
bool baseline=true;
int baselineReads=0;
bool acquireWorkerNetworkBaseline(){++baselineReads;return baseline;}
bool hasWorkerPoolMemoryHeadroom(bool,bool ready=true,bool coldDispatch=false){
    return headroom && (FASTBEE_WORKER_BUDGETED ? ready : (ready || coldDispatch));}
struct PeriphExecWorkerPool {static constexpr unsigned WORKER_COUNT=2;bool started=false;
    unsigned initial=0;
    unsigned pendingCount()const{return 0;}
    bool tryGrow(bool backlog,bool ready){return backlog&&ready;}
    bool begin(unsigned count=WORKER_COUNT){++created;initial=count;started=beginOk;return started;}
    bool shutdown(){++shutdownCalls;const int inside=++shutdownInside;
        if(inside>shutdownMaxInside)shutdownMaxInside=inside;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if(!shutdownOk){--shutdownInside;return false;}started=false;--shutdownInside;return true;}
    bool isStarted(){return started;}};
struct MutexGuard {std::unique_lock<std::timed_mutex> guard;
    explicit MutexGuard(std::timed_mutex* mutex,unsigned=0):guard(*mutex,std::defer_lock){(void)guard.try_lock_for(std::chrono::milliseconds(100));}
    bool isLocked()const{return guard.owns_lock();}};
struct PeriphExecManager {std::timed_mutex mutex,lifecycle;std::timed_mutex* _rulesMutex=&mutex;
    std::timed_mutex* _workerLifecycleMutex=&lifecycle;
    std::map<String,PeriphExecRule> rules;
    std::unique_ptr<PeriphExecWorkerPool> _workerPool;
    bool _workersSuspendedForMemory=false,_workerSuspensionPending=false,_workerPoolDemandPending=false;
    void initializeWorkerPool();
    bool shouldAvoidSyncFallback(const PeriphExecRule&)const;
    bool ruleRequiresWorkerPool(const PeriphExecRule&)const;
    bool hasWorkerPoolDemandLocked()const;
    bool ensureWorkerPoolForRule(const PeriphExecRule&);
    bool suspendWorkersForMemory();bool resumeWorkersAfterMemory();};
'''
        harness += enums + '\nnamespace FastBee {\n'
        harness += definition(predicates, 'inline bool isOrdinaryDigitalTarget(') + '\n'
        harness += definition(predicates, 'inline bool isOrdinaryScalarTarget(') + '\n}\n'
        harness += production + r'''
int main(){
    auto& pm=PeripheralManager::getInstance();
    for(const char* id:{"relay","led_d1","led_d2","led_d3","led_d4"})
        pm.targets[id].type=PeripheralType::GPIO_DIGITAL_OUTPUT;
    pm.targets["buzzer"].type=PeripheralType::GPIO_PWM_OUTPUT;
    PeriphExecRule relay{true,{{"relay",10,0}}};
    PeriphExecRule sensor{false,{{"relay",19,0}}};
#if !FASTBEE_WORKER_BUDGETED
    // COM16's six configured rules: relay/PWM toggle/value and four-LED batches.
    PeriphExecRule buzzer{true,{{"buzzer",10,0}}};
    PeriphExecRule leds{true,{{"led_d1",10,0},{"led_d2",10,0},{"led_d3",10,0},{"led_d4",10,0}}};
    PeriphExecManager m;
    m.rules={{"exec_005",relay},{"exec_006",buzzer},{"exec_009",leds},
             {"exec_012",relay},{"exec_013",buzzer},{"exec_015",leds}};
    assert(!m.hasWorkerPoolDemandLocked());
    headroom=false;
    for(const auto& entry:m.rules)assert(m.ensureWorkerPoolForRule(entry.second));
    assert(!m._workerPool && !m._workersSuspendedForMemory && created==0);
    assert(m.suspendWorkersForMemory());assert(m._workersSuspendedForMemory);
    assert(m.resumeWorkersAfterMemory());assert(!m._workersSuspendedForMemory && !m._workerPool);
    auto heavy=relay;heavy.actions[0].actionType=19;
    assert(m.ruleRequiresWorkerPool(heavy));
    auto wait=relay;wait.actions[0].syncDelayMs=1;assert(m.ruleRequiresWorkerPool(wait));
    auto script=relay;script.actions[0].actionType=15;assert(m.ruleRequiresWorkerPool(script));
    auto blink=relay;blink.actions[0].actionType=2;assert(m.ruleRequiresWorkerPool(blink));
    pm.targets["relay"].expander=true;assert(m.ruleRequiresWorkerPool(relay));pm.targets["relay"].expander=false;
    pm.targets["relay"].modbus=true;assert(m.ruleRequiresWorkerPool(relay));pm.targets["relay"].modbus=false;
    auto unknown=relay;unknown.actions[0].targetPeriphId="unknown";assert(m.ruleRequiresWorkerPool(unknown));
    auto overflow=leds;overflow.actions.push_back({"relay",10,0});assert(m.ruleRequiresWorkerPool(overflow));
    // Disabled heavy config does not wake a pool, but a manual request does.
    heavy.enabled=false;m.rules["heavy"]=heavy;assert(!m.hasWorkerPoolDemandLocked());
    assert(!m.ensureWorkerPoolForRule(heavy));assert(m._workersSuspendedForMemory && m._workerPoolDemandPending);
    assert(!m.resumeWorkersAfterMemory());assert(!m._workerPool && created==0);
    headroom=true;beginOk=false;assert(!m.resumeWorkersAfterMemory());
    assert(!m._workerPool && m._workersSuspendedForMemory);
    beginOk=true;assert(m.resumeWorkersAfterMemory());
    assert(m._workerPool && m._workerPool->isStarted() && !m._workerPoolDemandPending);
    auto* active=m._workerPool.get();assert(m.ensureWorkerPoolForRule(relay));assert(m._workerPool.get()==active);
    shutdownOk=false;assert(!m.suspendWorkersForMemory());assert(m._workerPool.get()==active && m._workerSuspensionPending);
    assert(!m.ensureWorkerPoolForRule(heavy));assert(!m.resumeWorkersAfterMemory());assert(m._workerPool.get()==active);
    shutdownOk=true;assert(m.suspendWorkersForMemory());assert(!m._workerPool);
    assert(m.resumeWorkersAfterMemory());assert(m._workerPool);
    PeriphExecManager concurrent;created=0;
    std::vector<std::thread> callers;
    for(int i=0;i<8;++i)callers.emplace_back([&]{assert(concurrent.ensureWorkerPoolForRule(heavy));});
    for(auto& thread:callers)thread.join();
    assert(created==1);
    PeriphExecManager recoveryRace;recoveryRace._workerPool.reset(new PeriphExecWorkerPool);
    recoveryRace._workersSuspendedForMemory=true;shutdownMaxInside=0;
    std::thread firstRecovery([&]{assert(recoveryRace.resumeWorkersAfterMemory());});
    std::thread secondRecovery([&]{assert(recoveryRace.resumeWorkersAfterMemory());});
    firstRecovery.join();secondRecovery.join();
    assert(shutdownMaxInside==1);
#endif
    // C3, C6 and S3 R0 share demand logic. Classic R8 also keeps eager
    // workers for enabled rules. S3 R8 alone requires the network baseline.
    for(bool classic:{false,true}){
        if(FASTBEE_WORKER_BUDGETED && classic)continue;
        CHIP_IS_CLASSIC_ESP32=classic;
        FASTBEE_USE_PSRAM=classic || FASTBEE_WORKER_BUDGETED;
        created=0;baselineReads=0;headroom=false;baseline=false;
        PeriphExecManager empty;
        empty.initializeWorkerPool();
        assert(!empty._workerPool && !empty._workersSuspendedForMemory);
        PeriphExecManager cold;
        cold.rules["sensor"]=sensor;
        cold.initializeWorkerPool();
        assert(!cold._workerPool && !cold._workersSuspendedForMemory);
        assert(cold.suspendWorkersForMemory() && cold.resumeWorkersAfterMemory());
        assert(!cold._workerPool && !cold._workersSuspendedForMemory && created==0 && baselineReads==0);
        // A failed first allocation cannot move an explicit delay or slow
        // driver onto the calling HTTP/event task. Normal GPIO stays usable.
        auto delayed=relay;delayed.actions[0].syncDelayMs=10000;
        auto rf=relay;rf.actions[0].actionType=28;
        PeriphExecManager blocked;
        assert(!blocked.ensureWorkerPoolForRule(delayed));
        assert(!blocked.ensureWorkerPoolForRule(rf));
        assert(blocked.ensureWorkerPoolForRule(relay)==!FASTBEE_WORKER_BUDGETED);
        assert(!blocked._workerPool && blocked._workersSuspendedForMemory && created==0);
        // A manual heavy action requires admission even with the rule disabled.
        headroom=FASTBEE_WORKER_BUDGETED;
        assert(!cold.ensureWorkerPoolForRule(sensor));
        assert(cold._workersSuspendedForMemory && cold._workerPoolDemandPending);
        assert(!cold.resumeWorkersAfterMemory() && created==0);
        assert(cold.ensureWorkerPoolForRule(relay)==!FASTBEE_WORKER_BUDGETED);
        headroom=true;baseline=true;
        assert(cold.resumeWorkersAfterMemory() && created==1);
        assert(cold._workerPool && !cold._workerPoolDemandPending);
        assert(cold._workerPool->initial==(FASTBEE_WORKER_BUDGETED?1U:2U));
        assert(cold.suspendWorkersForMemory() && cold.resumeWorkersAfterMemory());
        assert(!cold._workerPool && created==1);
        // First lightweight dispatch after enabling a rule still gets a pool.
        empty.rules["relay"]=relay;
        assert(empty.ensureWorkerPoolForRule(relay) && empty._workerPool && created==2);
        assert(empty.ensureWorkerPoolForRule(relay) && created==2);
        assert(empty.ensureWorkerPoolForRule(delayed) && created==2);
        PeriphExecManager active;
        active.rules["relay"]=relay;
        active.initializeWorkerPool();
        assert(active._workerPool && active._workerPool->isStarted() && created==3);
        std::vector<std::thread> wake;
        for(int i=0;i<8;++i)wake.emplace_back([&]{assert(cold.ensureWorkerPoolForRule(sensor));});
        for(auto& thread:wake)thread.join();
        assert(created==4 && cold._workerPool->isStarted());
    }
}
'''
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='fastbee-worker-demand-') as directory:
            cpp, exe = Path(directory) / 'demand.cpp', Path(directory) / 'demand.exe'
            cpp.write_text(harness, encoding='utf8')
            compiled = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                       f'-DFASTBEE_WORKER_BUDGETED={int(budgeted)}',
                                       '-pthread', str(cpp), '-o', str(exe)], capture_output=True,
                                      text=True, env=os.environ.copy(), timeout=60)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_dispatch_checks_worker_admission_before_operation_or_reservation(self):
        source = (ROOT / 'src/core/PeriphExecManager.cpp').read_text(encoding='utf8')
        source += '\n' + (ROOT / 'src/core/PeriphExecWorkers.cpp').read_text(encoding='utf8')
        dispatch = definition(source, 'bool PeriphExecManager::dispatchAsync(')
        demand = dispatch.index('ensureWorkerPoolForRule(rule)')
        self.assertLess(demand, dispatch.index('_runningRuleIds.count'))
        self.assertLess(demand, dispatch.index('beginOperation('))
        self.assertIn('"worker_memory_pending"', dispatch)
        self.assertNotIn('shouldAvoidSyncFallback(rule)', dispatch)

    def test_dispatch_worker_lifecycle_lock_is_bounded(self):
        manager = (ROOT / 'src/core/PeriphExecManager.cpp').read_text(encoding='utf8')
        workers = (ROOT / 'src/core/PeriphExecWorkers.cpp').read_text(encoding='utf8')
        for source, signature in (
            (manager, 'bool PeriphExecManager::shouldRunAsync('),
            (manager, 'bool PeriphExecManager::dispatchAsync('),
            (workers, 'bool PeriphExecManager::ensureWorkerPoolForRule('),
        ):
            body = definition(source, signature)
            self.assertIn('MutexGuard lifecycleLock(_workerLifecycleMutex, pdMS_TO_TICKS(50))', body)
            self.assertNotIn('pdMS_TO_TICKS(15000)', body)
        for signature in (
            'bool PeriphExecManager::suspendWorkersForMemory(',
            'bool PeriphExecManager::resumeWorkersAfterMemory(',
        ):
            self.assertIn('pdMS_TO_TICKS(15000)', definition(workers, signature))


if __name__ == '__main__':
    unittest.main()
