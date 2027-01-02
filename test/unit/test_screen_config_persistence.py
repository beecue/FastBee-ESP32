"""Real screen save/envelope methods with filesystem and lock fault injection."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test.unit.screen_panel_fixture import scene_types

ROOT = Path(__file__).resolve().parents[2]
HARNESS = r'''
#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <array>
#include <cassert>
#include "screen/ScreenThemeVocabulary.h"
#include "utils/CheckedText.h"
#include "core/ScreenOutputIdentity.h"
inline void convertToJson(const String& text, JsonVariant out) { out.set(std::string(text)); }
inline void convertFromJson(JsonVariantConst in, String& out) { out=in.as<std::string>(); }
static bool busy=false,mutexFails=false;static std::string scenario;
namespace FastBee {
struct RemoteResourceManager {
 static RemoteResourceManager& instance(){static RemoteResourceManager manager;return manager;}
 void appendChoices(JsonArray sources,JsonArray) {
  if(scenario!="custom_weather")return;
  auto c=sources.add<JsonObject>();c["sourceRef"]="weather.previous";c["type"]="weather";c["available"]=false;
  auto n=sources.add<JsonObject>();n["sourceRef"]="weather.previous.temperature";n["type"]="number";
 }
};
}
void* xSemaphoreCreateMutex(){return mutexFails?nullptr:reinterpret_cast<void*>(1);}
struct ScreenPanelMigration { static bool upgrade(JsonObject){return true;} };
bool backupPanelBeforeTouchMigration(const String&){return false;}
struct PanelLock { explicit PanelLock(void*){} bool locked()const{return !busy;} };
struct ScreenPanelManager {
 enum class SaveResult {SAVED,STORAGE_ERROR,INVALID_CONFIG,BUSY,REVISION_CONFLICT};
 static constexpr size_t MAX_CONFIG_BYTES=20*1024;
 static constexpr const char* CONFIG_FILE="/config/screen_panel.json";
 bool _initialized=true,_persisted=true,_applied=true,_restartRequired=false;
 void* _mutex=nullptr; uint32_t _revision=7;
 String _configJson="old",_displayRef="old-display",_applicationError;
 char _activePageId[41]="old-page";
 bool initialize();
 bool readLayoutLocked(String& text) const;
 bool copyConfig(JsonDocument&,uint32_t&,bool&) const;
 bool releaseActiveLayout();
 void reportRenderedRevision(uint32_t);
 enum class LayoutRead { MISSING, CORRUPT, UNAVAILABLE, VALID };
 bool _recoveredFromBackup=false;
 LayoutRead loadConfigFile(const String&,String&,uint32_t&,bool* =nullptr)const;
 bool loadInitialLayout(String&,uint32_t&,bool&,bool&,bool&)const;
 static void makeDefaultConfig(JsonDocument&);
 static bool validateDefaults(JsonVariantConst,JsonDocument&,String&);
 static bool validateConfig(JsonVariantConst in,JsonDocument& out,String&){
  return (scenario!="init_no_memory" || !in["displayRef"].is<const char*>()) && out.set(in);
 }
 bool validateAndBindReferences(JsonDocument&,String&)const{return true;}
 uint32_t revision()const{return _revision;}
 bool validateCandidate(JsonVariantConst,JsonDocument&,String&)const;
 SaveResult saveConfig(JsonVariantConst,uint32_t,String&);
 bool writeEnvelope(JsonVariantConst,uint32_t)const;
};
METHODS
DEFAULT_LAYOUTS
static void checkSettingsRow(JsonVariantConst config){
 assert(config["settings"]["allowSystemRestart"]==true);
 auto cards=config["pages"][3]["cards"].as<JsonArrayConst>();
 const bool audio=cards[0]["systemActionId"]=="local-audio";
 assert(cards.size()==(audio?8:6));
 if(audio){
  assert(cards[2]["systemActionId"]=="volume" && cards[2]["visualType"]=="slider");
  assert(cards[2]["actionValue"].isNull());
 }
 assert(cards[cards.size()-5]["systemActionId"]=="sleep-time");
 assert(cards[cards.size()-4]["systemActionId"]=="confirm-idle");
 const char* ids[]={"touch-beep","sleep","restart"};
 for(int i=0;i<3;++i){
  auto card=cards[cards.size()-3+i];
  assert(card["id"]==ids[i] && card["systemActionId"]==ids[i] && card["kind"]=="system");
  assert(card["visualType"]==(i==0?"switch":"action") && card["requireConfirmation"]==(i==2));
  auto rect=card["rect"];
  assert(rect["x"]==16+i*152 && rect["y"]==(audio?348:328) && rect["w"]==144 && rect["h"]==(audio?116:136));
 }
}
int main(int argc,char**argv){
 assert(argc==2);const std::string mode=argv[1];
 scenario=mode;
 ScreenPanelManager manager;String error;JsonDocument config;
 if(mode=="generic_defaults"){
  for(auto make:{genericBoard,noScreen,noMotor,noWeather}){
   make(config);
   assert(config["settings"]["allowSystemRestart"]==false);
   assert(config["settings"]["homePageId"]=="home" && config["settings"]["bottomNavPageIds"].size()==1);
   assert(config["pages"].size()==1 && config["pages"][0]["id"]=="home");
   assert(config["pages"][0]["layoutMode"]=="template" && config["pages"][0]["cards"].size()==0);
  }
  for(auto make:{waveshare,noAudio,noVoice}){
   make(config);
   JsonDocument validated;
   assert(ScreenPanelManager::validateDefaults(config.as<JsonVariantConst>(),validated,error));
   assert(config.as<JsonVariantConst>()==validated.as<JsonVariantConst>());
   auto pages=config["pages"].as<JsonArrayConst>(),nav=config["settings"]["bottomNavPageIds"].as<JsonArrayConst>();
   assert(pages.size()==4 && nav.size()==4 && nav[0]=="overview" && nav[1]=="status" && nav[2]=="motor" && nav[3]=="home");
   assert(pages[0]["cards"][1]["sourceRef"]=="weather.local" && pages[1]["title"]=="状态");
   auto status=pages[1]["cards"].as<JsonArrayConst>();
   assert(status.size()==3 && status[0]["sourceRef"]=="system.uptime" && status[1]["sourceRef"]=="system.freeHeap");
   assert(status[2]["sourceRef"]=="system.wifiRssi" && status[2]["historyMode"]=="recent10");
   assert(pages[2]["cards"][0]["controlRef"]=="" && pages[2]["cards"][0]["requireConfirmation"]==true);
   auto settings=pages[3]["cards"].as<JsonArrayConst>();
   checkSettingsRow(config.as<JsonVariantConst>());
   if(make!=noVoice)assert(settings[0]["systemActionId"]=="brightness" && settings[1]["systemActionId"]=="sleep-time");
   else assert(settings[0]["systemActionId"]=="local-audio" && settings[1]["systemActionId"]=="brightness");
  }
  scenario="custom_weather";
  ScreenPanelManager::makeDefaultConfig(config);
  assert(config["pages"][0]["cards"][1]["sourceRef"]=="weather.previous");
  return 0;
 }
 if(mode.rfind("init_",0)==0){
  manager._initialized=false;FastBee::ScreenOutputIdentity::publish(0);
  std::string primary = ScreenPanelManager::CONFIG_FILE;
  std::string backup = primary+".bak";
  const std::string valid=R"({"storageVersion":1,"revision":7,"touchUiMigration":2,"config":{"displayRef":"display","settings":{"homePageId":"home"}}})";
  if(mode!="init_missing")LittleFS.files[primary]=valid;
  if(mode=="init_max")LittleFS.files[primary].replace(valid.find(":7"),2,":4294967295");
  if(mode=="init_migration_failed")LittleFS.files[primary].replace(valid.find(":2,"),3,":1,");
  if(mode=="init_parse_fail" || mode=="init_both_corrupt" || mode=="init_recovered") LittleFS.files[primary]="{";
  if(mode=="init_both_corrupt")LittleFS.files[backup]="{";
  if(mode=="init_recovered")LittleFS.files[backup]=valid;
  if(mode=="init_future" || mode=="init_no_memory"){
   if(mode=="init_future")LittleFS.files[primary].replace(valid.find(":1,"),3,":9,");
   LittleFS.files[backup]=R"({"storageVersion":1,"revision":5,"config":{"settings":{"homePageId":"old"}}})";
  }
  auto before=LittleFS.files;
  if(mode=="init_future" || mode=="init_no_memory" || mode=="init_both_corrupt"){
   uint32_t rev;bool persisted;
   assert(!manager.copyConfig(config,rev,persisted));
  }
  mutexFails=mode=="init_lock_fail";
  const bool success=manager.initialize();
  const bool expected=mode!="init_lock_fail" && mode!="init_parse_fail" && mode!="init_future"
                      && mode!="init_no_memory" && mode!="init_both_corrupt";
  assert(LittleFS.files==before && !LittleFS.writeOpens);
  assert(success==expected && manager._initialized==expected);
  const uint32_t published=(mode=="init_existing" || mode=="init_migration_failed" || mode=="init_recovered")?7:0;
  assert(FastBee::ScreenOutputIdentity::current()==published);
  if(mode=="init_recovered"){
   assert(manager._persisted && manager._recoveredFromBackup && manager._revision==7);
   uint32_t r;bool persisted;
   assert(manager.copyConfig(config,r,persisted) && r==7 && persisted);
   assert(manager.saveConfig(config.as<JsonVariantConst>(),7,error)==ScreenPanelManager::SaveResult::SAVED);
   assert(LittleFS.files.at(backup)==valid && LittleFS.files.at(primary+".invalid")=="{");
   assert(!manager._recoveredFromBackup && manager.copyConfig(config,r,persisted) && r==8 && persisted);
  }
  if(mode=="init_existing"){
   assert(manager._persisted && !strcmp(manager._activePageId,"home") && manager._displayRef=="display");
   assert(manager._revision==7 && !LittleFS.writeOpens);
   assert(manager._configJson.isEmpty());
   uint32_t r=0;bool persisted=false;
   assert(manager.copyConfig(config,r,persisted) && persisted && r==7 && manager._configJson.isEmpty());
   manager._revision=8;
   assert(!manager.copyConfig(config,r,persisted));  // old backup is not the live revision
   assert(config["settings"]["allowSystemRestart"].isNull());
  }
  if(mode=="init_missing"){
   assert(!manager._persisted && manager._revision==1 && !strcmp(manager._activePageId,"overview"));
   uint32_t r=0;bool persisted=true;
   assert(!LittleFS.writeOpens && manager._configJson.isEmpty());
   assert(manager.copyConfig(config,r,persisted) && !persisted && r==1);
   JsonDocument validated;
   assert(ScreenPanelManager::validateDefaults(config.as<JsonVariantConst>(),validated,error));
   assert(validated.as<JsonVariantConst>()==config.as<JsonVariantConst>());
   {
    JsonDocument styled(config), saved;
    styled["settings"]["palette"]["text"]="#aBcDeF";
    styled["pages"][0]["palette"]["background"]="#000000";
    styled["pages"][0]["pixelArt"]="80010000000000000000000000000000000000000000000000000000000000FF";
    auto card=styled["pages"][0]["cards"][3].as<JsonObject>();
    card["palette"]["accent"]="#123456";
    card["highAt"]=30.5;
    card["highColor"]="#ff0000";
    String reason;
    assert(ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    assert(saved.as<JsonVariantConst>()==styled.as<JsonVariantConst>());
    for(const char* bad:{"","ABC","80010000000000000000000000000000000000000000000000000000000000ff"}){
     styled["pages"][0]["pixelArt"]=bad;
     assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    }
    styled["pages"][0].remove("pixelArt");
    auto action=styled["pages"][1]["cards"][0].as<JsonObject>();
    action["pixelArt"]="80010000000000000000000000000000000000000000000000000000000000FF";
    assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    action.remove("pixelArt");
    action["highAt"]=0;
    action["highColor"]="#ff0000";
    assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    action.remove("highAt");
    action.remove("highColor");
    for(const char* bad:{"#fff","1234567","#gg0000","#ff00000","red",""}){
     card["highColor"]=bad;
     assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    }
    card.remove("highColor");
    assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    card.remove("highAt");
    card["palette"]["accent"]=123;
    assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
    card["palette"].remove("accent");
    styled["settings"]["palette"]["unknown"]="#ffff00";
    assert(!ScreenPanelManager::validateDefaults(styled.as<JsonVariantConst>(),saved,reason));
   }
   assert(config["displayRef"].isNull());
   auto pages=config["pages"].as<JsonArrayConst>();
   auto nav=config["settings"]["bottomNavPageIds"].as<JsonArrayConst>();
   const char* ids[]={"overview","voice","motor","home"};
   const char* titles[]={"首页","语音","电机","设置"};
   assert(pages.size()==4 && nav.size()==4);
   for(size_t i=0;i<4;++i){
    assert(nav[i]==ids[i] && pages[i]["id"]==ids[i] && pages[i]["title"]==titles[i]);
    assert(pages[i]["layoutMode"]=="canvas" && pages[i]["logicalWidth"]==480 && pages[i]["logicalHeight"]==480);
   }
   auto overview=pages[0]["cards"].as<JsonArrayConst>();
   assert(overview.size()==4 && overview[0]["kind"]=="clock");
   assert(overview[1]["kind"]=="weather" && overview[1]["visualType"]=="weather");
   assert(overview[1]["sourceRef"]=="weather.local" && overview[1]["precision"]==1);
   assert(overview[2]["sourceRef"]=="system.network" && overview[3]["sourceRef"]=="system.wifiRssi");
   for(size_t i=0;i<4;++i){
    auto bounds=overview[i]["rect"].as<JsonObjectConst>();
    assert(bounds["w"]==216 && bounds["h"]==(i<2?320:112));
    assert(bounds["x"]==(i%2?248:16) && bounds["y"]==(i<2?16:352));
   }
   assert(pages[1]["cards"].size()==1 && pages[1]["cards"][0]["systemActionId"]=="voice-chat");
   JsonObjectConst motor=pages[2]["cards"][0];
   assert(pages[2]["cards"].size()==1 && motor["visualType"]=="motor");
   assert(motor["controlRef"]=="" && motor["bindingFingerprint"].isNull() && motor["requireConfirmation"]==true);
   auto audio=pages[3]["cards"].as<JsonArrayConst>();
   assert(audio[0]["systemActionId"]=="local-audio");
   assert(audio[1]["systemActionId"]=="brightness" && audio[1]["actionValue"]==70);
   checkSettingsRow(config.as<JsonVariantConst>());
   for(int which=0;which<3;which++){
    JsonDocument invalid,normalized;String reason;
    assert(invalid.set(config.as<JsonVariantConst>()));
    auto slider=invalid["pages"][3]["cards"][2].as<JsonObject>();
    if(which==0)slider["actionValue"]=80;
    if(which==1)slider["visualType"]="action";
    if(which==2)slider["requireConfirmation"]=true;
    assert(!ScreenPanelManager::validateDefaults(invalid.as<JsonVariantConst>(),normalized,reason));
   }
   for(bool denyPermission:{true,false}){
    JsonDocument unsafe,normalized;String reason;
    assert(unsafe.set(config.as<JsonVariantConst>()));
    if(denyPermission)unsafe["settings"]["allowSystemRestart"]=false;
    else unsafe["pages"][3]["cards"][7]["requireConfirmation"]=false;
    assert(!ScreenPanelManager::validateDefaults(unsafe.as<JsonVariantConst>(),normalized,reason));
    assert(std::string(reason.c_str()).find("restart requires permission and confirmation")!=std::string::npos);
   }
   assert(manager.saveConfig(validated.as<JsonVariantConst>(),1,error)==ScreenPanelManager::SaveResult::SAVED);
   JsonDocument envelope;
   assert(!deserializeJson(envelope,LittleFS.files.at(ScreenPanelManager::CONFIG_FILE)));
   assert(envelope["revision"]==2 && envelope["config"].as<JsonVariantConst>()==config.as<JsonVariantConst>());
  }
  if(mode=="init_migration_failed")assert(manager._revision==7 && !manager._applicationError.isEmpty());
  if(mode=="init_max")assert(manager._revision==UINT32_MAX);
  return 0;
 }
 FastBee::ScreenOutputIdentity::publish(7);
 assert(!deserializeJson(config,R"({"schemaVersion":1,"displayRef":"display","settings":{"homePageId":"home"},"pages":[{"id":"home"}],"label":"sensor.temp"})"));
 const std::string path=ScreenPanelManager::CONFIG_FILE;
 LittleFS.files[path]="OLD";
 if(mode=="busy")busy=true;
 if(mode=="exhausted")manager._revision=UINT32_MAX;
 if(mode=="open")LittleFS.failOpenWrite=path+".tmp";
 if(mode=="short")LittleFS.writeLimit=8;
 if(mode=="corrupt")LittleFS.mutateJsonOnClose=true;
 if(mode=="rename" || mode=="backup"){
  LittleFS.failRenameFrom=path+".tmp";LittleFS.failRenameTo=path;
 }
 if(mode=="backup"){
  LittleFS.files.erase(path);LittleFS.files[path+".bak"]="ONLY_COMMITTED";
 }
 const uint32_t expected=mode=="conflict"?6:manager._revision;
 const auto result=manager.saveConfig(config.as<JsonVariantConst>(),expected,error);
 if(mode=="success"){
  assert(result==ScreenPanelManager::SaveResult::SAVED);
  assert(manager._revision==8 && manager._displayRef=="display" && !strcmp(manager._activePageId,"home"));
  assert(manager._persisted && !manager._applied);
  assert(FastBee::ScreenOutputIdentity::current()==8);
  assert(!FastBee::ScreenOutputIdentity::matches((uint64_t(7)<<32U)|1U));
  JsonDocument runtime,stored;
  assert(!deserializeJson(runtime,manager._configJson.c_str()));
  assert(!deserializeJson(stored,LittleFS.files.at(path)));
  assert(stored["revision"]==8 && stored["touchUiMigration"]==2);
  assert(stored["config"].as<JsonVariantConst>()==runtime.as<JsonVariantConst>());
 }else{
  assert(result!=ScreenPanelManager::SaveResult::SAVED);
  assert(manager._configJson=="old" && manager._displayRef=="old-display" && !strcmp(manager._activePageId,"old-page"));
  assert(manager._revision==(mode=="exhausted"?UINT32_MAX:7));
  assert(FastBee::ScreenOutputIdentity::current()==7);
  if(mode=="backup")assert(LittleFS.files.at(path+".bak")=="ONLY_COMMITTED");
  else assert(LittleFS.files.at(path)=="OLD");
 }
}
'''


class ScreenConfigPersistenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            raise RuntimeError('C++17 compiler required')
        source = (ROOT / 'src/core/ScreenPanelManager.cpp').read_text(encoding='utf-8')
        save = source[source.index('bool ScreenPanelManager::validateCandidate('):source.index('bool ScreenPanelManager::queueSetting(')]
        # Only the persistence method belongs here, not the adjacent UI helpers.
        write = source[source.index('bool ScreenPanelManager::writeEnvelope('):source.index('static bool supportsTouchFeedback(')]
        initialize = source[source.index('bool ScreenPanelManager::initialize()'):source.index('bool ScreenPanelManager::validateConfig(')]
        # Exercise the actual factory and schema validator without involving any live device services.
        header = (ROOT / 'include/core/ScreenPanelManager.h').read_text(encoding='utf-8')
        types = scene_types(header)
        helpers = source[source.index('template <size_t N>\nbool onlyKeys('):source.index('const char* qualityName(')]
        helpers += source[source.index('bool readFinitePanelNumber('):source.index('bool fixedModbusAddressTemplate(')]
        validate = source[source.index('bool ScreenPanelManager::validateConfig('):source.index('String ScreenPanelManager::ruleFingerprint(')]
        factory = source[source.index('void ScreenPanelManager::makeDefaultConfig('):source.index('namespace {\n\nstruct PanelLayoutSize')]
        flags = ('FASTBEE_BOARD_OSPTEK_4PRO', 'FASTBEE_ENABLE_SCREEN_UI', 'FASTBEE_ENABLE_AUDIO',
                 'FASTBEE_ENABLE_VOICE_CHAT', 'FASTBEE_ENABLE_MODBUS', 'FASTBEE_ENABLE_REMOTE_RESOURCES')
        layouts = types + helpers + ''.join(f'#undef {flag}\n#define {flag} 1\n' for flag in flags)
        layouts += factory + validate.replace('ScreenPanelManager::validateConfig', 'ScreenPanelManager::validateDefaults')
        for flag, name in zip(flags, ('genericBoard', 'noScreen', 'noAudio', 'noVoice', 'noMotor', 'noWeather')):
            layouts += f'#undef {flag}\n#define {flag} 0\n'
            layouts += factory.replace('ScreenPanelManager::makeDefaultConfig', name)
            layouts += f'#undef {flag}\n#define {flag} 1\n'
        layouts += '#define FASTBEE_RGB_REQUIRE_BOUNCE 1\n'
        for flag in ('FASTBEE_BOARD_OSPTEK_4PRO', 'FASTBEE_ENABLE_AUDIO', 'FASTBEE_ENABLE_VOICE_CHAT'):
            layouts += f'#undef {flag}\n#define {flag} 0\n'
        layouts += factory.replace('ScreenPanelManager::makeDefaultConfig', 'waveshare')
        cls.temp = tempfile.TemporaryDirectory(prefix='fastbee-screen-config-')
        path = Path(cls.temp.name) / 'harness.cpp'
        path.write_text(HARNESS.replace('METHODS', initialize + '\n' + save + '\n' + write)
                        .replace('DEFAULT_LAYOUTS', layouts), encoding='utf-8')
        cls.binary = path.with_suffix('.exe' if os.name == 'nt' else '')
        includes = ['test/unit/fixtures/point_history', 'test/mocks',
                    '.pio/libdeps/esp32s3-F16R8/ArduinoJson/src', 'include']
        result = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra',
                                 '-DFASTBEE_ENABLE_SCREEN_UI=0', '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0',
                                 '-DARDUINOJSON_ENABLE_STD_STRING=1',
                                 *['-I' + str(ROOT / item) for item in includes],
                                 str(path), '-o', str(cls.binary)], capture_output=True, text=True, timeout=60)
        if result.returncode:
            cls.temp.cleanup()
            raise AssertionError(result.stdout + result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_durable_save_and_preservation(self):
        for mode in ('success', 'busy', 'conflict', 'exhausted', 'open', 'short', 'corrupt', 'rename', 'backup',
                     'init_lock_fail', 'init_parse_fail', 'init_missing', 'init_existing', 'init_max', 'init_migration_failed',
                     'init_future', 'init_both_corrupt', 'init_no_memory', 'init_recovered', 'generic_defaults'):
            with self.subTest(mode=mode):
                result = subprocess.run([str(self.binary), mode], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

if __name__ == '__main__':
    unittest.main()
