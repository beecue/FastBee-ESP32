"""Source-level contracts for the bounded smart-panel backend."""

from __future__ import annotations

import pathlib
import os
import shutil
import subprocess
import tempfile
import unittest
from test.unit.screen_panel_fixture import scene_types


ROOT = pathlib.Path(os.environ.get("FASTBEE_TEST_PANEL_SOURCE", pathlib.Path(__file__).resolve().parents[2]))
HEADER = (ROOT / "include/core/ScreenPanelManager.h").read_text(encoding="utf-8")
MANAGER = (ROOT / "src/core/ScreenPanelManager.cpp").read_text(encoding="utf-8")
HISTORY_HEADER = (ROOT / "include/core/PointHistory.h").read_text(encoding="utf-8")
HISTORY = (ROOT / "src/core/PointHistory.cpp").read_text(encoding="utf-8")
ROUTE = (
    ROOT / "src/network/handlers/ScreenPanelRouteHandler.cpp"
).read_text(encoding="utf-8")
ROUTE_HEADER = (
    ROOT / "include/network/handlers/ScreenPanelRouteHandler.h"
).read_text(encoding="utf-8")
FEATURE_FLAGS = (ROOT / "include/core/FeatureFlags.h").read_text(encoding="utf-8")
WEB_HEADER = (ROOT / "include/network/WebConfigManager.h").read_text(
    encoding="utf-8"
)
WEB_MANAGER = (ROOT / "src/network/WebConfigManager.cpp").read_text(
    encoding="utf-8"
)
PERIPH_TYPES = (ROOT / "include/core/PeripheralExecution.h").read_text(
    encoding="utf-8"
)
PERIPH_MANAGER = (ROOT / "src/core/PeriphExecManager.cpp").read_text(
    encoding="utf-8"
)


def braced_block(source: str, marker: str) -> str:
    marker_at = source.find(marker)
    if marker_at < 0:
        raise AssertionError(f"missing source marker {marker!r}")
    opening = source.find("{", marker_at + len(marker))
    if opening < 0:
        raise AssertionError(f"missing block after {marker!r}")
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"unterminated block after {marker!r}")


class ScreenPanelContractTests(unittest.TestCase):
    def test_local_voice_resolves_only_fresh_data_and_unique_buttons(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf-8")
        start = runtime.index("struct VoicePanelControl {")
        function = runtime[start:runtime.index("\n}\n#endif", start) + 2]
        snapshots = scene_types(HEADER)
        code = r'''
#include <array>
#include <cassert>
#include <string>
#include "core/VoiceLocalAction.h"
#include "core/SensorConfigEpoch.h"
using namespace FastBee;
using String = std::string;
@SNAPSHOTS@
constexpr int MALLOC_CAP_SPIRAM=1, MALLOC_CAP_INTERNAL=2, MALLOC_CAP_8BIT=4, WL_CONNECTED=1;
uint32_t now=1000, available=200000;
int allocations=0;
uint32_t millis(){return now;}
uint64_t esp_timer_get_time(){return 3661000000ULL;}
size_t heap_caps_get_free_size(int){return available;}
size_t heap_caps_get_largest_free_block(int){return available;}
void* heap_caps_malloc(size_t n,int){++allocations;return malloc(n);}
void heap_caps_free(void* p){--allocations;free(p);}
void strlcpy(char* out,const char* s,size_t n){snprintf(out,n,"%s",s);}
struct {int rssi=-46;int status(){return WL_CONNECTED;}int RSSI(){return rssi;}} WiFi;
struct AudioService {
    int level=15;
    bool setVolume(int n){level=n;return true;}
    int volume(){return level;}
};
struct MotorControlState {
    bool pending=false, softLimitEnabled=false, referenceKnown=false, commandKnown=false, commandSuccess=false;
    unsigned commandUpdatedMs=0, acknowledgedMs=0;
};
struct MotorControlService {
    MotorControlState live;
    bool available=true;
    static MotorControlService& instance(){static MotorControlService m;return m;}
    bool state(const String& ref, MotorControlState& out){assert(ref=="motor.test");out=live;return available;}
};
struct ScreenPanelManager {
    bool voiceRuleTarget(const char*, char (&binding)[97]){strcpy(binding,"output.test");return true;}
    String motorCommand;
    ScreenPanelSnapshot latest;
    int calls=0;
    String ref;
    static ScreenPanelManager& instance(){static ScreenPanelManager m;return m;}
    bool getSnapshot(ScreenPanelSnapshot& out){out=latest;return true;}
    bool dispatchAction(const char* id,ScreenActionKind kind,const String& value,uint32_t&,String&,
                        const char* binding,uint32_t revision,bool voice,uint32_t voiceEpoch=0,const char* voiceTarget=nullptr) {
        if(kind==ScreenActionKind::MOTOR_COMMAND){
            assert(voice && String(binding)=="motor.test" && String(id)=="first" && revision==7);
            assert(SensorConfigEpoch::matches(voiceEpoch));
            motorCommand=value;
            ++calls;
            return true;
        }
        assert(voice && kind==ScreenActionKind::TRIGGER && value.empty() && revision==7);
        assert(String(id)==(String(binding)=="rule.on"?"first":"second"));
        ++calls;ref=binding;return true;
    }
};
@FUNCTION@
int main(){
    static ScreenPanelSnapshot panel;
    panel.revision=7;panel.cardCount=2;
    AudioService audio;
    auto& manager=ScreenPanelManager::instance();
    auto apply=[&](const char* raw){
        char result[256]={};
        applyLocalVoiceChoice(VoiceLocalAction::parse(raw),panel,audio,result);
        assert(allocations==0);
        return String(result);
    };
    assert(apply("volume")=="当前音量 15%" && apply("vol-50")=="当前音量 50%");
    assert(apply("wifi").find("-46 dBm")!=String::npos);
    WiFi.rssi=0;assert(apply("wifi")=="WiFi 信号暂不可用");
    assert(apply("uptime")=="已运行 1 小时 1 分 1 秒");
    assert(apply("mqtt")=="MQTT 状态不可用");
    assert(apply("memory")=="内部可用内存 195 KB");
    auto& first=panel.cards[0];auto& second=panel.cards[1];
    first.kind=ScreenCardKind::CONTROL;first.visualType=ScreenVisualType::ACTION;
    first.interactive=true;strcpy(first.id,"first");strcpy(first.title,"打开客厅灯");
    strcpy(first.controlRef,"rule.on");
    const char* on="on-e5aea2e58e85e781af";
    const char* off="off-e5aea2e58e85e781af";
    second=first;
    assert(apply(on)=="卡片重名，请修改名称" && !manager.calls);
    strcpy(second.id,"second");strcpy(second.title,"关闭客厅灯");strcpy(second.controlRef,"rule.off");
    apply(on);assert(manager.calls==1 && manager.ref=="rule.on");
    apply(off);assert(manager.calls==2 && manager.ref=="rule.off");
    first.pending=true;apply(on);first.pending=false; // stale flag, admission checks live operation
    first.visualType=ScreenVisualType::MOTOR_CONTROL;apply(on);
    first.visualType=ScreenVisualType::ACTION;first.interactive=false;apply(on);
    assert(manager.calls==3);
    strcpy(first.title,"温度");strcpy(first.sourceRef,"temperature");
    first.kind=ScreenCardKind::DATA;
    manager.latest=panel;
    auto& data=manager.latest.cards[0];
    strcpy(data.value,"0");strcpy(data.unit,"C");data.quality=ScreenValueQuality::GOOD;
    const char* read="read-e6b8a9e5baa6";
    auto missing=[&](){assert(apply(read)=="暂无有效读数");};
    missing();
    data.updatedMs=now-60000U;
    assert(apply(read)=="温度：0 C\n60 秒前更新");
    ++now;missing();data.updatedMs=now;data.pending=true;missing();data.pending=false;
    data.quality=ScreenValueQuality::UNKNOWN;missing();data.quality=ScreenValueQuality::GOOD;
    strcpy(data.sourceRef,"other");missing();strcpy(data.sourceRef,"temperature");
    manager.latest.revision++;missing();
    available=1;assert(apply(read)=="内存不足，暂时无法读取" && manager.calls==3);
    assert(apply("weather")=="此版本未启用天气服务");
    const auto fwd=VoiceLocalAction::parse("motor-forward"), rev=VoiceLocalAction::parse("motor-reverse");
    const auto stop=VoiceLocalAction::parse("motor-stop");
    VoicePanelControl target;
    char out[256]{};
    assert(target.resolve(fwd,panel));
    first.kind=ScreenCardKind::CONTROL;
    first.interactive=true;
    first.visualType=ScreenVisualType::MOTOR_CONTROL;
    strcpy(first.controlRef,"motor.test");
    assert(apply("motor-status")=="电机运动状态未知");
    auto& cached=MotorControlService::instance().live;
    cached.commandKnown=cached.commandSuccess=true;
    cached.commandUpdatedMs=cached.acknowledgedMs=now;
    assert(apply("motor-status")=="电机指令已应答，运动状态未知" && manager.calls==3);
    now+=60001;
    assert(apply("motor-status")=="电机运动状态未知" && manager.calls==3);
    assert(target.resolve(fwd,panel));
    first.requiresConfirmation=true;
    second=first;
    assert(target.resolve(fwd,panel));
    panel.cardCount=1;
    assert(!target.resolve(fwd,panel));
    auto& live=MotorControlService::instance();
    first.pending=true; // inactive tab, stale. Use live state instead.
    live.live.pending=true;
    assert(!target.submitMotor(fwd,7,out));
    live.live.pending=false;live.live.softLimitEnabled=true;
    assert(!target.submitMotor(rev,7,out));
    live.live.referenceKnown=true;first.motorSpeedDirty=true;
    assert(!target.submitMotor(fwd,7,out));
    first.motorSpeedDirty=false;live.available=false;
    assert(!target.submitMotor(fwd,7,out) && manager.calls==3);
    assert(target.submitMotor(stop,7,out) && manager.motorCommand=="stop");
    live.available=true;
    assert(target.submitMotor(fwd,7,out) && manager.motorCommand=="forward");
    assert(target.submitMotor(rev,7,out) && manager.motorCommand=="reverse");
    SensorConfigEpoch::advance();
    assert(!target.submitMotor(stop,7,out) && manager.calls==6);
}
'''.replace("@SNAPSHOTS@", snapshots).replace("@FUNCTION@", function)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-voice-panel-", dir=ROOT / "tmp") as folder:
            source = pathlib.Path(folder) / "voice.cpp"
            source.write_text(code, encoding="utf-8")
            binary = source.with_suffix(".exe" if os.name == "nt" else "")
            subprocess.run([compiler, "-std=c++17", f"-I{ROOT / 'include'}", str(source),
                            "-o", str(binary)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_production_dispatch_validates_numeric_inputs_before_run_once(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        signatures = [
            "bool canonicalPanelNumber(const String& text, double& value,\n                          uint8_t* fractionalDigits = nullptr)",
            "bool panelNumberAligned(double value, double origin, double step)",
            "bool fixedModbusAddressTemplate(const String& value)",
            "bool numericActionConstraints(const ExecAction& action,\n                              JsonArrayConst remoteControls,\n                              PanelNumericConstraints& constraints)",
            "PanelRuleInputKind panelRuleInputKind(const PeriphExecRule& rule,\n                                     JsonArrayConst remoteControls,\n                                     PanelNumericConstraints* numeric = nullptr)",
            "bool validatePanelControlInput(PanelRuleInputKind inputKind, const String& visual,\n                               String& error)",
            "bool panelSafeRule(const PeriphExecRule& rule)",
            "bool panelAsyncExecStatusIsTerminal(AsyncExecStatus status)",
            "String ScreenPanelManager::ruleFingerprint(const PeriphExecRule& rule)",
            "bool ScreenPanelManager::dispatchAction(const char* cardId, ScreenActionKind kind,\n                                        bool target, uint32_t& operationId,\n                                        String& error)",
            "bool ScreenPanelManager::dispatchAction(const char* cardId, ScreenActionKind kind,\n                                        const String& value, uint32_t& operationId,\n                                        String& error, const char* expectedControlRef,\n                                        uint32_t expectedRevision, bool voiceConfirmed, uint32_t voiceEpoch,\n                                        const char* voiceTarget)",
        ]
        bodies = [sig + " {" + braced_block(MANAGER, sig) + "}" for sig in signatures]
        code = r'''
 #include <cassert>
 #include <array>
 #include <algorithm>
 #include <cctype>
 #include <cmath>
 #include <limits>
#include <Arduino.h>
#include <ArduinoJson.h>
#include "core/PeripheralExecution.h"
#include "core/AsyncExecTypes.h"
#include "core/SensorConfigEpoch.h"
#include "core/ScreenOutputIdentity.h"
inline void convertFromJson(JsonVariantConst source, String& destination) { destination=source.as<std::string>(); }
 enum class PanelRuleInputKind : uint8_t { TRIGGER, BOOLEAN, NUMBER, UNSUPPORTED };
 struct PanelNumericConstraints {
  double minimum=-std::numeric_limits<double>::max();
  double maximum=std::numeric_limits<double>::max();
  bool integerOnly=false,bounded=false;
 };
 enum class ScreenActionKind { SET_BOOLEAN, SET_NUMBER, TRIGGER, SYSTEM_RESTART, SYSTEM_ACTION, MOTOR_COMMAND };
struct MotorControlService {
 static MotorControlService& instance(){static MotorControlService service;return service;}
 unsigned calls=0; String receivedRef,receivedAction; int receivedParameter=-1; FastBee::OrdinaryControlContext captured;
 bool submit(const String& ref,const String& action,int parameter,const String&,uint32_t&,String&,
  const FastBee::OrdinaryControlContext* context=nullptr){
  assert(action=="readStatus" ? !context : context!=nullptr);
  if(context)captured=*context;++calls;receivedRef=ref;receivedAction=action;receivedParameter=parameter;return true;
 }
};
enum class RestartReason { USER_COMMAND };
struct SystemRebooter {
 static bool isScheduled(){return false;}
 static void scheduleReboot(const char*,unsigned long,RestartReason){assert(false);}
};
int panelLockDepth=0; bool panelLockBusy=false;
struct PanelLock {
 bool acquired;
 explicit PanelLock(void*,uint32_t=0):acquired(!panelLockBusy){if(acquired)++panelLockDepth;}
 ~PanelLock(){if(acquired)--panelLockDepth;}
 bool locked()const{return acquired;}
};
struct ScreenPanelSnapshot { static constexpr uint32_t MAX_CARDS=24; };
struct PeripheralManager {
 unsigned begins=0,finishes=0;bool allowed=true,cancelled=false;
 FastBee::OrdinaryControlContext captured;
 static PeripheralManager& getInstance(){static PeripheralManager value;return value;}
 bool beginOrdinaryControl(FastBee::OrdinaryControl::Source source,uint64_t actor,uint32_t hold,
  bool overrideConfirmed,uint64_t generation,const String&,uint32_t epoch,
  const FastBee::UartEventOrigin&,FastBee::OrdinaryControlContext& context){
  assert(panelLockDepth==0);++begins;
  if(!allowed || !FastBee::ScreenOutputIdentity::matches(actor))return false;
  context.request.actor={source,actor};context.request.holdMs=hold;
  context.request.overrideConfirmed=overrideConfirmed;context.request.reviewedGeneration=generation;
  context.configEpoch=epoch;context.request.operation=begins;captured=context;return true;
 }
 void finishOrdinaryControl(const FastBee::OrdinaryControlContext&,bool cancel){assert(panelLockDepth==0);++finishes;cancelled=cancel;}
};
bool validIdentifier(const String& id) { return !id.isEmpty(); }
struct PeriphExecManager {
 PeriphExecRule rule; int calls=0; String received; bool accepted=true,lockAfterSubmit=false;
 bool pending=false,missing=false;
 std::vector<AsyncExecResult> getRecentResults(){
  assert(panelLockDepth==0);
  if(missing)return {};
  AsyncExecResult r;r.operationId=42;r.status=pending?AsyncExecStatus::RUNNING:AsyncExecStatus::COMPLETED;
  return {r};
 }
 void (*afterSnapshot)()=nullptr;
 FastBee::OrdinaryControlContext captured;
 static PeriphExecManager& getInstance(){static PeriphExecManager value;return value;}
 bool getRuleSnapshot(const String&,PeriphExecRule& out){out=rule;if(afterSnapshot)afterSnapshot();return true;}
 bool runOnce(const String&,const String& value,String*,AsyncExecResult* result,const FastBee::OrdinaryControlContext* control,uint64_t expectedRevision){
  if(!expectedRevision || rule.runtimeRevision!=expectedRevision)return false;
  assert(panelLockDepth==0 && control);captured=*control;
  ++calls;received=value;result->operationId=42;panelLockBusy=lockAfterSubmit;return accepted;
 }
};
JsonDocument remoteChoices;
 INPUT_FUNCTIONS
 PanelRuleInputKind resolvePanelRuleInputKind(const PeriphExecRule& rule,PanelNumericConstraints* numeric=nullptr) {
  return panelRuleInputKind(rule,remoteChoices.as<JsonArrayConst>(),numeric);
}
struct ScreenPanelManager {
 JsonDocument config; void* _mutex=nullptr;bool _persisted=true;uint32_t _revision=1;
 bool _restartSaveFailed=false,_restartWithoutHistorySave=false;
 std::array<String,24> _operationCardIds{}; std::array<uint32_t,24> _operationIds{};
 bool copyConfig(JsonDocument& out,uint32_t& revision,bool& persisted)const {
  out.set(config.as<JsonVariantConst>());revision=_revision;persisted=_persisted;return true;
 }
  static String ruleFingerprint(const PeriphExecRule&);
  bool dispatchAction(const char*,ScreenActionKind,bool,uint32_t&,String&);
  bool dispatchAction(const char*,ScreenActionKind,const String&,uint32_t&,String&,const char* expectedControlRef=nullptr,uint32_t expectedRevision=0,bool voiceConfirmed=false,uint32_t voiceEpoch=0,const char* voiceTarget=nullptr);
 };
METHODS
int main(){
 auto& exec=PeriphExecManager::getInstance();
 exec.rule.id="write";exec.rule.enabled=true;exec.rule.allowPanelControl=true;exec.rule.runtimeRevision=1;
  ExecAction action;action.actionType=17;action.actionValue="5:$value";
  action.useReceivedValue=true;exec.rule.actions.push_back(action);
 ScreenPanelManager panel;
 FastBee::ScreenOutputIdentity::publish(panel._revision);
 auto page=panel.config["pages"].add<JsonObject>();
 auto card=page["cards"].add<JsonObject>();
  card["id"]="button";card["kind"]="control";card["visualType"]="number";card["controlRef"]="rule.write";
  card["precision"]=0;card["rangeMin"]=0;card["rangeMax"]=1000;card["step"]=5;card["initialValue"]=0;
  card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
  uint32_t operation=999;String error;
  assert(panel.dispatchAction("button",ScreenActionKind::SET_NUMBER,String("125"),operation,error));
  assert(exec.calls==1 && exec.received=="125" && operation==42);
  assert(exec.captured.request.actor.source==FastBee::OrdinaryControl::Source::Screen);
  assert(exec.captured.request.actor.identity==((uint64_t(1)<<32U)|1U));
  assert(exec.captured.request.holdMs==30000 && !exec.captured.request.overrideConfirmed);
  assert(exec.captured.configEpoch==FastBee::SensorConfigEpoch::current());
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_NUMBER,String("126"),operation,error));
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_NUMBER,String("5:125"),operation,error));
  assert(exec.calls==1 && operation==0);
  exec.rule.actions[0].actionValue="5:100";
  card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_NUMBER,String("125"),operation,error));
  assert(exec.calls==1 && error.indexOf("fixed-value")>=0);
  card["visualType"]="action";
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,true,operation,error) && exec.calls==1);
  exec.rule.actions[0].useReceivedValue=false;
  card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
  assert(panel.dispatchAction("button",ScreenActionKind::TRIGGER,true,operation,error));
  assert(exec.calls==2 && exec.received.isEmpty() && operation==42);
  card["visualType"]="switch";
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,true,operation,error) && exec.calls==2);
  exec.rule.actions[0].useReceivedValue=true;
  exec.rule.actions[0].actionType=static_cast<uint8_t>(ExecActionType::ACTION_REMOTE_CHANNEL);
  exec.rule.actions[0].actionValue="";
 exec.rule.actions[0].targetPeriphId="lamp";
 auto remote=remoteChoices.to<JsonArray>().add<JsonObject>();
 remote["controlRef"]="remote.lamp";remote["type"]="switch";
 card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
  assert(panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,true,operation,error) && exec.received=="on");
  assert(panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,false,operation,error) && exec.received=="off");
  assert(exec.calls==4);
 remote["type"]="action"; // Channel semantics changed without changing the rule fingerprint.
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,true,operation,error) && exec.calls==4);
  remote["type"]="switch";exec.rule.allowPanelControl=false;
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,true,operation,error) && exec.calls==4);
  exec.rule.allowPanelControl=true;exec.rule.actions[0].actionValue="changed";
  assert(!panel.dispatchAction("button",ScreenActionKind::SET_BOOLEAN,true,operation,error) && exec.calls==4);
  card["kind"]="control";card["visualType"]="motor";card["controlRef"]="motor.new";
  auto& motors=MotorControlService::instance();
  assert(!panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("forward"),operation,error,"motor.old"));
  assert(motors.calls==0 && error.indexOf("binding changed")>=0);
  assert(!panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("reverse"),operation,error,""));
  // An already approved session cannot cross a settings save. Stop still
  // works on the same motor, but never on a newly bound device.
  for(const char* command:{"forward","reverse","setPulse:10","setSpeed:10"}){
    assert(!panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String(command),operation,error,"motor.new",2));
    assert(error=="CONTROL_PANEL_REVISION_UNCONFIRMED");
  }
  assert(!panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("stop"),operation,error,"motor.old"));
  assert(motors.calls==0);
  assert(panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("stop"),operation,error,"motor.new"));
  assert(motors.calls==1 && motors.receivedRef=="motor.new");
  assert(motors.captured.request.actor.source==FastBee::OrdinaryControl::Source::Screen);
  assert(motors.captured.request.actor.identity==((uint64_t(1)<<32U)|1U));
  assert(motors.captured.request.holdMs==30000 && !motors.captured.request.overrideConfirmed);
  assert(panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("forward"),operation,error,"motor.new"));
  assert(motors.calls==2);
  // Existing callers without a UI expectation retain their previous API contract.
  assert(panel.dispatchAction("button",ScreenActionKind::MOTOR_COMMAND,String("readStatus"),operation,error));
  assert(motors.calls==3);
  // Fixed, explicitly panel-enabled rules remain generic. Relay coil/register
  // and GPIO actions must not pass through the motor command path.
  card["visualType"]="action";card["controlRef"]="rule.write";
  exec.rule.enabled=true;exec.rule.allowPanelControl=true;
  for (auto type : {ExecActionType::ACTION_MODBUS_COIL_WRITE,
                    ExecActionType::ACTION_MODBUS_REG_WRITE,
                    ExecActionType::ACTION_HIGH, ExecActionType::ACTION_LOW,
                    ExecActionType::ACTION_SET_PWM}) {
    exec.rule.actions[0].actionType=static_cast<uint8_t>(type);
    exec.rule.actions[0].useReceivedValue=false;
    exec.rule.actions[0].targetPeriphId="configured-output";
    exec.rule.actions[0].actionValue="0:1";
    card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
    const int previous=exec.calls;
    const auto byVoice=[&](uint32_t rev,uint32_t epoch=FastBee::SensorConfigEpoch::current(),const char* target="output.configured-output") {
      return panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error,"rule.write",rev,true,epoch,target);
    };
    assert(!byVoice(0) && !byVoice(panel._revision+1) && exec.calls==previous);
    if(type==ExecActionType::ACTION_HIGH || type==ExecActionType::ACTION_LOW) {
      assert(!byVoice(panel._revision,FastBee::SensorConfigEpoch::current()+1) && exec.calls==previous);
      assert(!byVoice(panel._revision,0));
      assert(!byVoice(panel._revision,FastBee::SensorConfigEpoch::current(),"output.other"));
      assert(!byVoice(panel._revision,FastBee::SensorConfigEpoch::current(),nullptr));
      exec.pending=true;assert(!byVoice(panel._revision));exec.pending=false;
      exec.missing=true;assert(!byVoice(panel._revision));exec.missing=false;
      assert(exec.calls==previous);
      exec.afterSnapshot=[](){++PeriphExecManager::getInstance().rule.runtimeRevision;};
      assert(!byVoice(panel._revision) && exec.calls==previous);
      exec.afterSnapshot=nullptr;
      const auto fixed=exec.rule.actions.front();
      exec.rule.actions.push_back(fixed);
      card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
      assert(!byVoice(panel._revision) && exec.calls==previous);
      exec.rule.actions.pop_back();
      card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
      assert(byVoice(panel._revision) && exec.calls==previous+1 && operation==42);
    } else {
      assert(!byVoice(panel._revision) && exec.calls==previous);
    }
    const int afterVoice=exec.calls;
    assert(panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
    assert(exec.calls==afterVoice+1 && operation==42 && motors.calls==3);
    exec.rule.allowPanelControl=false;
    assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
    exec.rule.allowPanelControl=true;exec.rule.actions[0].targetPeriphId="changed-output";
    assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
    assert(exec.calls==afterVoice+1 && motors.calls==3);
  }
  exec.rule.actions[0].targetPeriphId="configured-output";
  card["bindingFingerprint"]=ScreenPanelManager::ruleFingerprint(exec.rule).c_str();
  const int callsBeforeRejections=exec.calls;
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error,"rule.write",2));
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error,"rule.other",1));
  for(uint32_t invalid : {uint32_t(0),UINT32_MAX}) {
    panel._revision=invalid;FastBee::ScreenOutputIdentity::publish(invalid);
    assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  }
  panel._revision=1;FastBee::ScreenOutputIdentity::publish(1);
  auto& pm=PeripheralManager::getInstance();const unsigned previousFinishes=pm.finishes;pm.allowed=false;
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  assert(exec.calls==callsBeforeRejections);pm.allowed=true;
  panelLockBusy=true;
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  panelLockBusy=false;
  static ScreenPanelManager* changingPanel=&panel;
  exec.afterSnapshot=[](){++changingPanel->_revision;FastBee::ScreenOutputIdentity::publish(changingPanel->_revision);};
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  assert(exec.calls==callsBeforeRejections);exec.afterSnapshot=nullptr;
  exec.accepted=false;
  assert(!panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  assert(pm.finishes==previousFinishes+1 && pm.cancelled);exec.accepted=true;
  exec.lockAfterSubmit=true;
  assert(panel.dispatchAction("button",ScreenActionKind::TRIGGER,String(""),operation,error));
  assert(operation==42 && pm.finishes==previousFinishes+1 && exec.calls==callsBeforeRejections+2);
  panelLockBusy=false;exec.lockAfterSubmit=false;
  // Stable identity uses saved card ordinal across pages, not the visible index.
  card["id"]="first";
  auto secondPage=panel.config["pages"].add<JsonObject>();
  auto laterCard=secondPage["cards"].add<JsonObject>();laterCard.set(card);
  laterCard["id"]="later";
  assert(panel.dispatchAction("later",ScreenActionKind::TRIGGER,String(""),operation,error));
  assert(exec.captured.request.actor.identity==((uint64_t(panel._revision)<<32U)|2U));
  // A voice confirmation binds the exact saved motor, panel revision and peripheral epoch.
  card["visualType"]="motor";card["controlRef"]="motor.new";
  const auto motorByVoice=[&](const char* command,const char* ref,uint32_t rev,uint32_t epoch) {
    return panel.dispatchAction("first",ScreenActionKind::MOTOR_COMMAND,String(command),operation,error,
                                ref,rev,true,epoch);
  };
  const unsigned beforeMotors=motors.calls, beforeBegins=pm.begins, beforeFinishes=pm.finishes;
  const int beforeRules=exec.calls;
  const uint32_t rev=panel._revision, stale=FastBee::SensorConfigEpoch::current();
  FastBee::SensorConfigEpoch::advance();
  const uint32_t epoch=FastBee::SensorConfigEpoch::current();
  assert(epoch && epoch!=stale);
  card.remove("requireConfirmation");
  assert(!motorByVoice("forward","motor.new",rev,epoch));
  card["requireConfirmation"]=false;
  assert(!motorByVoice("reverse","motor.new",rev,epoch));
  card["requireConfirmation"]=true;
  assert(!motorByVoice("forward",nullptr,rev,epoch));
  assert(!motorByVoice("forward","",rev,epoch));
  assert(!motorByVoice("reverse","motor.old",rev,epoch));
  assert(!motorByVoice("stop","motor.new",0,epoch));
  assert(!motorByVoice("stop","motor.new",rev+1,epoch));
  assert(!motorByVoice("forward","motor.new",rev,0));
  assert(!motorByVoice("forward","motor.new",rev,stale));
  card["controlRef"]="";
  assert(!motorByVoice("stop","motor.new",rev,epoch));
  card["controlRef"]="motor.new";
  for(const char* denied:{"","forward:1","reverse:0","stop:0","readStatus","speed:10","pulse:100",
                          "Forward","forward ","reset","unknown"})
    assert(!motorByVoice(denied,"motor.new",rev,epoch));
  assert(motors.calls==beforeMotors && pm.begins==beforeBegins && pm.finishes==beforeFinishes);
  unsigned admitted=0;
  for(const char* command:{"forward","reverse","stop"}) {
    assert(motorByVoice(command,"motor.new",rev,epoch));
    ++admitted;
    assert(motors.calls==beforeMotors+admitted && motors.receivedRef=="motor.new");
    assert(motors.receivedAction==command && motors.receivedParameter==0);
    assert(motors.captured.configEpoch==epoch && !motors.captured.request.overrideConfirmed);
    assert(motors.captured.request.actor.source==FastBee::OrdinaryControl::Source::Screen);
    assert(motors.captured.request.actor.identity==((uint64_t(rev)<<32U)|1U));
    assert(pm.begins==beforeBegins+admitted && pm.finishes==beforeFinishes+admitted && !pm.cancelled);
  }
  assert(exec.calls==beforeRules);
  // Zero and exhausted revisions cannot revalidate a stale actor.
  FastBee::ScreenOutputIdentity::publish(0);assert(!FastBee::ScreenOutputIdentity::matches(exec.captured.request.actor.identity));
  FastBee::ScreenOutputIdentity::publish(UINT32_MAX);assert(FastBee::ScreenOutputIdentity::current()==0);
  assert(!FastBee::ScreenOutputIdentity::matches(uint64_t(UINT32_MAX)<<32U|1U));
 }
 '''.replace("INPUT_FUNCTIONS", "\n".join(bodies[:7])).replace("METHODS", "\n".join(bodies[7:]))
        with tempfile.TemporaryDirectory(prefix="fastbee-panel-input-") as directory:
            temporary = pathlib.Path(directory)
            cpp = temporary / "dispatch.cpp"
            executable = temporary / ("dispatch.exe" if os.name == "nt" else "dispatch")
            cpp.write_text(code, encoding="utf-8")
            env = dict(os.environ)
            env["PATH"] = str(pathlib.Path(compiler).parent) + os.pathsep + env.get("PATH", "")
            build = subprocess.run([compiler, "-std=c++17", "-DUNIT_TEST",
                                    "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                                    f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
                                    f"-I{next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h')).parent}",
                                    str(cpp), "-o", str(executable)],
                                   capture_output=True, text=True, timeout=60, env=env)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10, env=env)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_history_routes_are_independent_and_screen_ui_requires_panel(self):
        shared_guard = (
            "#if FASTBEE_ENABLE_SCREEN_PANEL || FASTBEE_ENABLE_POINT_HISTORY"
        )
        self.assertIn(shared_guard, ROUTE_HEADER)
        self.assertIn(shared_guard, ROUTE)
        self.assertGreaterEqual(WEB_HEADER.count(shared_guard), 2)
        self.assertGreaterEqual(WEB_MANAGER.count(shared_guard), 3)

        setup = braced_block(
            ROUTE, "void ScreenPanelRouteHandler::setupRoutes(AsyncWebServer* server)"
        )
        panel_guard = setup.index("#if FASTBEE_ENABLE_SCREEN_PANEL")
        panel_route = setup.index('"/api/screen-panel/config"', panel_guard)
        history_guard = setup.index("#if FASTBEE_ENABLE_POINT_HISTORY", panel_route)
        history_route = setup.index('"/api/periph-exec/history"', history_guard)
        self.assertLess(panel_guard, panel_route)
        self.assertLess(history_guard, history_route)
        self.assertIn(
            "#if FASTBEE_ENABLE_SCREEN_UI && !FASTBEE_ENABLE_SCREEN_PANEL",
            FEATURE_FLAGS,
        )
        self.assertIn(
            '#error "FASTBEE_ENABLE_SCREEN_UI requires FASTBEE_ENABLE_SCREEN_PANEL"',
            FEATURE_FLAGS,
        )

        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        source = '#include "core/FeatureFlags.h"\nint main() { return 0; }\n'
        with tempfile.TemporaryDirectory(prefix="fastbee-feature-flags-") as directory:
            temporary = pathlib.Path(directory)
            (temporary / "ArduinoJson.h").write_text(
                "class JsonDocument {};\n", encoding="utf-8"
            )
            common = [
                compiler,
                "-std=c++17",
                "-fsyntax-only",
                "-x",
                "c++",
                "-",
                f"-I{temporary}",
                f"-I{ROOT / 'include'}",
                "-DFASTBEE_ENABLE_SCREEN_PANEL=0",
                "-DFASTBEE_ENABLE_POINT_HISTORY=1",
            ]
            valid = subprocess.run(
                common + ["-DFASTBEE_ENABLE_SCREEN_UI=0"],
                input=source,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=30,
            )
            self.assertEqual(valid.returncode, 0, valid.stdout + valid.stderr)
            invalid = subprocess.run(
                common + ["-DFASTBEE_ENABLE_SCREEN_UI=1"],
                input=source,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=30,
            )
            self.assertNotEqual(invalid.returncode, 0)
            self.assertIn(
                "FASTBEE_ENABLE_SCREEN_UI requires FASTBEE_ENABLE_SCREEN_PANEL",
                invalid.stdout + invalid.stderr,
            )

    def test_async_snapshot_uses_local_helpers_and_no_arduino_string(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        types = (ROOT / "include/core/AsyncExecTypes.h").read_text(encoding="utf-8")
        definitions = []
        for name in ("AsyncExecStatus", "AsyncExecError"):
            marker = f"enum class {name} : uint8_t"
            definitions.append(marker + " {" + braced_block(types, marker) + "};")
        for marker in (
            "const char* panelAsyncExecErrorName(AsyncExecError error)",
            "bool panelAsyncExecStatusIsTerminal(AsyncExecStatus status)",
        ):
            definitions.append(marker + " {" + braced_block(MANAGER, marker) + "}")
        dispatch = (ROOT / "include/core/NativeOutputDispatch.h").read_text(encoding="utf-8")
        marker = "inline void rememberOrdinaryControlResult(const OrdinaryControlResult& current,\n                                         OrdinaryControlResult* aggregate)"
        definitions.append("namespace FastBee { " + marker + " {" + braced_block(dispatch, marker) + "} }")
        terminal = "struct TerminalOperation"
        definitions.append(terminal + " {" + braced_block(HEADER, terminal) + "};")
        # Exercise both recording and consuming the actual terminal state without
        # Arduino String or route-handler symbols. Either dependency must fail here.
        loop = "\n".join(marker + " {" + braced_block(MANAGER, marker) + "}" for marker in (
            "for (const auto& operation : recentOperations)",
            "if (terminal.id == cardOut.operationId)",
        ))
        with tempfile.TemporaryDirectory(prefix="fastbee-panel-async-") as directory:
            temporary = pathlib.Path(directory)
            (temporary / "panel_async_definitions.inc").write_text(
                "\n".join(definitions), encoding="utf-8"
            )
            (temporary / "panel_async_loop.inc").write_text(loop, encoding="utf-8")
            executable = temporary / ("panel_async.exe" if os.name == "nt" else "panel_async")
            result = subprocess.run(
                [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 f"-I{temporary}", f"-I{ROOT / 'include'}",
                 str(ROOT / "test/unit/cpp/screen_panel_async_harness.cpp"),
                 "-o", str(executable)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run(
                [str(executable)], capture_output=True, text=True, timeout=15
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_renderer_snapshot_is_bounded_and_not_stack_duplicated(self):
        for token in (
            "MAX_PAGES = 8",
            "MAX_CARDS = 24",
            "MAX_HISTORY = 10",
            "ScreenPanelSlice<ScreenPanelBarValue, 4>",
            "uint8_t brightnessPercent",
            "uint32_t idleSleepSeconds",
        ):
            self.assertIn(token, HEADER)
        self.assertNotIn("ScreenPanelSnapshot snapshot;", MANAGER)
        self.assertIn("new (std::nothrow) ScreenPanelSnapshot()", MANAGER)
        self.assertIn("rebuildPanelLayout(out,", MANAGER)
        self.assertNotIn("memset(&out, 0, sizeof(out))", MANAGER)

    def test_config_save_serializes_revision_check_write_and_publish(self):
        save = braced_block(
            MANAGER, "ScreenPanelManager::SaveResult ScreenPanelManager::saveConfig("
        )
        lock_at = save.index("PanelLock lock(_mutex)")
        revision_at = save.index("expectedRevision != _revision", lock_at)
        write_at = save.index("writeEnvelope(", revision_at)
        publish_at = save.index("_configJson = std::move(serialized)", write_at)
        self.assertLess(lock_at, revision_at)
        self.assertLess(revision_at, write_at)
        self.assertLess(write_at, publish_at)
        self.assertEqual(save.count("PanelLock lock(_mutex)"), 1)

    def test_photo_pixels_require_explicit_designer_read_and_stay_out_of_managed_snapshots(self):
        get = braced_block(ROUTE, "void ScreenPanelRouteHandler::handleGetConfig(")
        self.assertLess(get.index("requireAuth(request)"), get.index('getParamValue(request, "photo", "") != "1"'))
        self.assertLess(get.index("projectPhoto(config)"), get.index('response["config"].set'))
        managed = (ROOT / "src/core/ManagedConfigApplyService.cpp").read_text(encoding="utf-8")
        adapter = braced_block(managed, "class ScreenPanelAdapter final")
        self.assertIn("projectPhoto(output)", adapter)
        self.assertIn("restoreLocalPhoto(layout", adapter)
        self.assertEqual(adapter.count("!resolvePhoto(candidate, layout, revision, error)"), 2)

    def test_panel_routes_enforce_read_auth_and_write_developer_mode(self):
        setup = braced_block(
            ROUTE, "void ScreenPanelRouteHandler::setupRoutes(AsyncWebServer* server)"
        )
        for path in (
            '"/api/screen-panel/config"',
            '"/api/screen-panel/choices"',
            '"/api/screen-panel/state"',
            '"/api/periph-exec/history"',
            '"/api/periph-exec/history/config"',
        ):
            self.assertIn(path, setup)

        for marker in (
            "void ScreenPanelRouteHandler::handleGetConfig(",
            "void ScreenPanelRouteHandler::handleChoices(",
            "void ScreenPanelRouteHandler::handleState(",
            "void ScreenPanelRouteHandler::handleHistory(",
            "void ScreenPanelRouteHandler::handleGetHistoryConfig(",
        ):
            self.assertIn("requireAuth(request)", braced_block(ROUTE, marker))
        get_config = braced_block(ROUTE, "void ScreenPanelRouteHandler::handleGetConfig(")
        self.assertLess(get_config.index("requireAuth(request)"), get_config.index('getParamValue(request, "preset"'))
        self.assertIn('preset != "1"', get_config)
        self.assertIn("ScreenPanelManager::makeDefaultConfig(config)", get_config)
        self.assertIn("preview.overflowed()", get_config)
        self.assertNotIn("saveConfig(", get_config)
        for marker in (
            "void ScreenPanelRouteHandler::handleSaveConfig(",
            "void ScreenPanelRouteHandler::handleSaveHistoryConfig(",
        ):
            block = braced_block(ROUTE, marker)
            self.assertIn("requireAuth(request)", block)
            self.assertIn("requireDeveloperMode(request)", block)
        self.assertIn("currentRevision", ROUTE)
        self.assertIn("sendJsonResponse(request, 409", ROUTE)

    def test_point_history_is_bounded_deduplicated_and_deadline_flushed(self):
        for token in (
            "MAX_SOURCES = 24",
            "MAX_SAMPLES_PER_SOURCE = 10",
            "FLUSH_DEADLINE_MS = 180000",
            "FLUSH_COALESCE_MIN_MS = 120000",
            "PEER_WRITE_WINDOW_MS = 2000",
            "MAX_FILE_BYTES = 64 * 1024",
        ):
            self.assertIn(token, HISTORY_HEADER)
        record = braced_block(HISTORY, "bool PointHistory::recordSample(")
        self.assertIn("!std::isfinite(value)", record)
        self.assertIn("sample.sampleIdentity == sampleIdentity", record)
        self.assertIn("series->head = (series->head + 1)", record)
        self.assertNotIn("sample.value == value", record)
        tick = braced_block(HISTORY, "void PointHistory::tick(uint32_t nowMs)")
        self.assertIn("FLUSH_DEADLINE_MS", tick)
        self.assertIn("FLUSH_COALESCE_MIN_MS", tick)
        self.assertIn("lastFlashWriteMs", tick)
        self.assertIn('out["points"]', HISTORY)
        flush = braced_block(HISTORY, "bool PointHistory::flushNow(uint32_t timeoutMs)")
        self.assertIn("if (!_initialized) return true", flush)
        pause = braced_block(HISTORY, "bool PointHistory::pauseWrites(uint32_t timeoutMs)")
        self.assertIn("_writesPaused = false", pause)

    def test_restart_touch_path_is_nonblocking_and_force_is_fail_closed(self):
        dispatch = braced_block(
            MANAGER,
            "bool ScreenPanelManager::dispatchAction(const char* cardId, ScreenActionKind kind,\n"
            "                                        const String& value, uint32_t& operationId,",
        )
        self.assertNotIn("flushNow", dispatch)
        self.assertIn("target && !_restartSaveFailed", dispatch)
        self.assertIn('"Panel restart without history"', dispatch)
        self.assertIn("notifyRestartSaveFailure", MANAGER)
        self.assertIn("consumeRestartWithoutHistorySave", MANAGER)
        self.assertIn('String("history_save_failed")', MANAGER)

    def test_peripheral_rules_persist_panel_and_history_permissions(self):
        self.assertIn("bool allowPanelControl = false", PERIPH_TYPES)
        self.assertIn("bool recordHistory = false", PERIPH_TYPES)
        validation_start = PERIPH_MANAGER.index(
            "bool PeriphExecManager::validateRuleActionsLocked("
        )
        validation_end = PERIPH_MANAGER.index(
            "bool PeriphExecManager::addRuleLocked(", validation_start
        )
        validation = PERIPH_MANAGER[validation_start:validation_end]
        self.assertIn("isPanelSafeAction(action.actionType)", validation)
        self.assertIn("rule.recordHistory && !hasRecordableAction", validation)
        self.assertIn("ACTION_REMOTE_READ", validation)


if __name__ == "__main__":
    unittest.main()
