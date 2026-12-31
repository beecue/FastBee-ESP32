"""Run the production display binding, request and persistence paths."""
from pathlib import Path
import unittest
from test.unit import test_panel_runtime_regressions as helpers
from test.unit import test_generic_peripheral_route_contract as route_helpers

ROOT = Path(__file__).resolve().parents[2]


class TouchBuzzerConfigTests(unittest.TestCase):
    compile_run = helpers.PanelRuntimeRegressionTests.compile_run

    def test_s3_mcp_display_transport(self):
        bridge = (ROOT / 'src/core/AiMcpToolBridge.cpp').read_text(encoding='utf-8')
        methods = []
        for name in ('text', 'integer', 'validPin', 'validDisplayBinding'):
            start = bridge.index('bool ' + name + '(')
            methods.append(bridge[start:bridge.index('{', start)] + helpers.block(bridge, 'bool ' + name + '('))
        json = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h')).parent
        self.compile_run(r'''
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_SPIRAM_MODE_OCT 1
#define FASTBEE_USE_PSRAM 1
#define FASTBEE_ENABLE_SCREEN_UI 1
#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <cstring>
#include "core/ChipConfig.h"
#include "core/FeatureFlags.h"
METHODS
int main(){
 JsonDocument panel;
 assert(!deserializeJson(panel,R"({"backend":"spi_tft","driver":"st7796","touchBackend":"cst816d",
  "width":320,"height":480,"spiFrequency":8000000,"pins":{"mosi":1,"sclk":2,"cs":3,"dc":4,
  "touchSda":5,"touchScl":6}})"));
 auto valid=[&](){return validDisplayBinding(panel.as<JsonVariantConst>());};
 assert(valid());
 panel["spiFrequency"]=7999999;assert(!valid());
 panel["driver"]="st7789";panel["width"]=240;panel["height"]=320;
 panel["spiFrequency"]=3999999;assert(!valid());
 panel["spiFrequency"]=4000000;assert(valid());
 panel.remove("spiFrequency");assert(valid());
 panel["pins"]["touchSda"]=2;assert(!valid());
 assert(!deserializeJson(panel,R"({"backend":"rgb","driver":"rgb565","rgbInitProfile":"rgb_800x480",
  "width":800,"height":480,"rgbFrequency":18000000,"touchBackend":"gt911",
  "pins":{"rgbDataPins":[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15],
  "rgbDe":16,"rgbHsync":17,"rgbVsync":18,"rgbPclk":38,"touchSda":39,"touchScl":40}})"));
 assert(valid());
 panel["pins"]["rgbPclk"]=19;assert(!valid()); // S3 USB
 panel["pins"]["rgbPclk"]=38;panel["pins"]["mosi"]=41;assert(!valid());
 panel["pins"]["mosi"]=-1;panel["touchBackend"]="cst816d";assert(!valid());
 panel["touchBackend"]="gt911";panel["rgbFrequency"]=16000000;assert(!valid());
}
'''.replace('METHODS', '\n'.join(methods)), [ROOT / 'test/mocks', ROOT / 'include', json])

    def test_display_duration_roundtrip_default_and_rejected_inputs(self):
        persistence = (ROOT / 'src/core/PeripheralManagerPersistence.cpp').read_text(encoding='utf-8')
        marker = 'else if (config.type == PeripheralType::SCREEN_DISPLAY)'
        save_at = persistence.index(marker)
        load_at = persistence.rindex(marker, 0, persistence.index('const char* backend = params["backend"]'))
        save = 'void saveDisplay(JsonObject params,const PeripheralConfig& config)' + helpers.block(persistence[save_at:], marker)
        load = 'void loadDisplay(JsonObject params,PeripheralConfig& config,String& parseError)' + helpers.block(persistence[load_at:], marker)
        definitions = '\n'.join(route_helpers.definition(name) for name in (
            'readDisplayRequestInteger',
            'applyDisplayRequestParameters', 'addDisplayParams'))
        json = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h')).parent
        self.compile_run(r'''
#define CONFIG_IDF_TARGET_ESP32S3 1
#define FASTBEE_USE_PSRAM 1
#include "core/ChipConfig.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include "network/FixedJsonField.cpp"
#include <math.h>
#include "core/PeripheralConfig.h"
#include <cassert>
#include <map>
#include <cstring>
static_assert(CHIP_IS_ESP32S3 && CHIP_MAX_PWM_CH == 8);
size_t strlcpy(char* to,const char* from,size_t n){if(n)snprintf(to,n,"%s",from);return strlen(from);}
struct AsyncWebServerRequest{std::map<std::string,String> fields;bool hasParam(const char* n,bool=false){return fields.count(n);}};
#include "core/PeripheralFormFields.h"
struct HarnessFormFields final : public FastBee::PeripheralFormFields {
 explicit HarnessFormFields(AsyncWebServerRequest* r):request(r){}
 bool has(const char* n) const override{return request->hasParam(n,true)||request->hasParam(n);}
 String value(const char* n,const char* fallback) const override{
  auto found=request->fields.find(n);
  return found==request->fields.end()?String(fallback):found->second;
 }
 int intValue(const char* n,int fallback) const override{
  auto found=request->fields.find(n);
  return found==request->fields.end()?fallback:found->second.toInt();
 }
 bool boolValue(const char* n,bool fallback) const override{
  auto found=request->fields.find(n);
  return found==request->fields.end()?fallback
      :(found->second.equalsIgnoreCase("true")||found->second=="1");
 }
private:
 AsyncWebServerRequest* request;
};
using FastBee::PeripheralFormFields;
DEFINITIONS
SAVE
LOAD
int main(){
 PeripheralConfig c;c.type=PeripheralType::SCREEN_DISPLAY;initializeDisplayDefaults(c);
 c.params.display.rgbFrequency=12000000;c.params.display.hsyncPulseWidth=8;c.params.display.vsyncPulseWidth=8;
 assert(c.params.display.touchBuzzerDurationMs==30);
 AsyncWebServerRequest empty;String error;HarnessFormFields emptyForm(&empty);
 assert(applyDisplayRequestParameters(emptyForm,c,false,error));
 JsonDocument stored;saveDisplay(stored.to<JsonObject>(),c);
 stored.remove("touchBuzzerDurationMs");PeripheralConfig legacy;legacy.type=PeripheralType::SCREEN_DISPLAY;initializeDisplayDefaults(legacy);
 loadDisplay(stored.as<JsonObject>(),legacy,error);assert(error.isEmpty()&&legacy.params.display.touchBuzzerDurationMs==30);
 // A legacy SPI screen may have no RGB timings. Saving unrelated settings
 // must keep both the request and the next boot readable.
 for (const char* key:{"rgbFrequency","hsyncPulseWidth","vsyncPulseWidth"}) stored.remove(key);
 initializeDisplayDefaults(legacy);error="";
 loadDisplay(stored.as<JsonObject>(),legacy,error);assert(error.isEmpty());
 assert(applyDisplayRequestParameters(emptyForm,legacy,false,error));
 stored.clear();saveDisplay(stored.to<JsonObject>(),legacy);
 initializeDisplayDefaults(legacy);error="";
 loadDisplay(stored.as<JsonObject>(),legacy,error);assert(error.isEmpty());
 assert(!strcmp(legacy.params.display.backend,"spi_tft"));
 assert(legacy.params.display.rgbFrequency==0 && legacy.params.display.hsyncPulseWidth==0 &&
        legacy.params.display.vsyncPulseWidth==0);
 AsyncWebServerRequest zero;zero.fields["rgbFrequency"]="0";HarnessFormFields zeroForm(&zero);
 assert(applyDisplayRequestParameters(zeroForm,legacy,false,error));
 zero.fields["rgbFrequency"]="999999";error="";
 assert(!applyDisplayRequestParameters(zeroForm,legacy,false,error));
 stored["rgbFrequency"]=999999;error="";
 loadDisplay(stored.as<JsonObject>(),legacy,error);assert(!error.isEmpty());
 stored["backend"]="rgb";stored["driver"]="st7701";
 for(const char* invalid:{"rgbFrequency","hsyncPulseWidth","vsyncPulseWidth"}){
  stored["rgbFrequency"]=12000000;stored["hsyncPulseWidth"]=8;stored["vsyncPulseWidth"]=8;
  stored[invalid]=0;initializeDisplayDefaults(legacy);error="";
  loadDisplay(stored.as<JsonObject>(),legacy,error);assert(!error.isEmpty());
 }
 error="";
 for(unsigned value:{20,30,45,60,100,150}){
  AsyncWebServerRequest request;request.fields["touchBuzzerDurationMs"]=String(value);
  HarnessFormFields form(&request);
  assert(applyDisplayRequestParameters(form,c,false,error));assert(c.params.display.touchBuzzerDurationMs==value);
  JsonDocument response;addDisplayParams(response.to<JsonObject>(),c);assert(response["touchBuzzerDurationMs"]==value);
  stored.clear();saveDisplay(stored.to<JsonObject>(),c);assert(stored["touchBuzzerDurationMs"]==value);
  initializeDisplayDefaults(legacy);error="";loadDisplay(stored.as<JsonObject>(),legacy,error);
  assert(error.isEmpty()&&legacy.params.display.touchBuzzerDurationMs==value);
 }
 for(const char* invalid:{"19","151","-1","256","30.5","30ms","","99999999999999999999999"}){
  auto before=c;AsyncWebServerRequest request;request.fields["touchBuzzerDurationMs"]=invalid;
  HarnessFormFields form(&request);
  assert(!applyDisplayRequestParameters(form,c,false,error));
  assert(memcmp(&before.params.display,&c.params.display,sizeof(c.params.display))==0);
 }
 for(int invalid:{-1,0,19,151,256}){
  stored["touchBuzzerDurationMs"]=invalid;initializeDisplayDefaults(legacy);error="";
  loadDisplay(stored.as<JsonObject>(),legacy,error);assert(!error.isEmpty()&&legacy.params.display.touchBuzzerDurationMs==30);
 }
 stored["touchBuzzerDurationMs"]="60";initializeDisplayDefaults(legacy);error="";
 loadDisplay(stored.as<JsonObject>(),legacy,error);assert(!error.isEmpty());
 AsyncWebServerRequest x;
 x.fields={{"touchBackend","xpt2046"},{"touchCs","2"},{"touchMiso","3"},{"touchInt","4"},
           {"touchXMin","3800"},{"touchXMax","200"},{"touchYMin","180"},{"touchYMax","3800"}};
 HarnessFormFields form(&x); error="";
 assert(!applyDisplayRequestParameters(form,c,false,error)); // no assumed axis swap
 x.fields["touchSwapXY"]="1";error="";
 assert(applyDisplayRequestParameters(form,c,false,error));
 assert(c.params.display.usesXpt2046() && !c.params.display.usesI2cTouch());
 assert(c.params.display.pinAt(6)==2 && c.params.display.pinAt(7)==3 && c.params.display.pinAt(8)==4);
 JsonDocument xpt; addDisplayParams(xpt.to<JsonObject>(),c);
 assert(xpt["pins"]["touchMiso"]==3 && xpt["touchXMin"]==3800 && xpt["touchSwapXY"]==1);
 stored.clear(); saveDisplay(stored.to<JsonObject>(),c);
 assert(stored["pins"]["touchCs"]==2 && stored["touchYMax"]==3800);
 initializeDisplayDefaults(legacy);error="";loadDisplay(stored.as<JsonObject>(),legacy,error);
 assert(error.isEmpty() && legacy.params.display.xptCalibrationValid());
 for(const char* key:{"touchSwapXY","touchXMin","touchXMax","touchYMin","touchYMax"}){
  auto copy=stored;copy.remove(key);initializeDisplayDefaults(legacy);error="";
  loadDisplay(copy.as<JsonObject>(),legacy,error);
  assert(!error.isEmpty());
 }
 for(const char* key:{"touchMiso","touchCs"}){
  auto copy=stored;copy["pins"][key]=256;initializeDisplayDefaults(legacy);error="";
  loadDisplay(copy.as<JsonObject>(),legacy,error);
  assert(!error.isEmpty());
 }
 for(const auto& bad:std::map<std::string,String>{{"touchScl","0"},{"touchXMax","3600"},
             {"touchYMin","4096"},{"touchCs","3"},{"touchSwapXY","2"},{"touchMiso","-1"}}){
  auto before=c;auto next=x;next.fields[bad.first]=bad.second; HarnessFormFields invalid(&next);error="";
  assert(!applyDisplayRequestParameters(invalid,c,false,error));
  assert(!memcmp(&before.params.display,&c.params.display,sizeof(c.params.display)));
 }

 // The form, stored file and API projection must agree on the native rather
 // than rotated dimensions. The CST address is not a GT911 fallback.
 initializeDisplayDefaults(c);
 AsyncWebServerRequest tft;
 tft.fields={{"displayDriver","st7796"},{"width","320"},{"height","480"},{"rotation","3"},
             {"mosi","11"},{"sclk","12"},{"dc","13"},{"cs","10"},{"spiFrequency","10000000"},
             {"touchBackend","cst816d"},{"touchSda","8"},{"touchScl","9"}};
 HarnessFormFields tftForm(&tft);
 assert(applyDisplayRequestParameters(tftForm,c,false,error));
 auto roundtrip=[&](){
    stored.clear();saveDisplay(stored.to<JsonObject>(),c);
    initializeDisplayDefaults(legacy);error="";loadDisplay(stored.as<JsonObject>(),legacy,error);
    assert(error.isEmpty());
    JsonDocument api;addDisplayParams(api.to<JsonObject>(),legacy);
    assert(api["driver"]==stored["driver"] && api["touchBackend"]==stored["touchBackend"]);
    assert(api["width"]==stored["width"] && api["height"]==stored["height"]);
 };
 roundtrip();
 const auto& d=legacy.params.display;
 assert(d.matchesSt7796() && d.rotation==3 && d.usesI2cTouch());
 assert(d.claimsTouchAddress(0x15) && !d.claimsTouchAddress(0x14) && !d.claimsTouchAddress(0x5d));
 auto reject=[&](AsyncWebServerRequest request,const char* key,const char* value){
   auto before=c;request.fields[key]=value;HarnessFormFields bad(&request);error="";
   assert(!applyDisplayRequestParameters(bad,c,false,error));
   assert(!memcmp(&before.params.display,&c.params.display,sizeof(c.params.display)));
 };
 reject(tft,"height","320");reject(tft,"spiFrequency","12000001");
 reject(tft,"displayDriver","ili9341");
 reject(tft,"controlAddress","32");
 reject(tft,"spiFrequency","7999999");
 auto switched=tft;
 switched.fields["displayBackend"]="spi_tft";
 auto small=tft;
 small.fields["displayDriver"]="st7789";small.fields["width"]="240";small.fields["height"]="320";
 reject(small,"spiFrequency","3999999");
 tft.fields["touchBackend"]="none";tft.fields.erase("touchSda");tft.fields.erase("touchScl");
 reject(tft,"controlBackend","tca9554");
 initializeDisplayDefaults(c);
 AsyncWebServerRequest wide;
 wide.fields={{"displayBackend","rgb"},{"displayDriver","rgb565"},{"rgbInitProfile","rgb_800x480"},
              {"width","800"},{"height","480"},{"rgbFrequency","18000000"},{"pclkActiveNeg","true"},
              {"hsyncPulseWidth","1"},{"hsyncBackPorch","40"},{"hsyncFrontPorch","20"},
              {"vsyncPulseWidth","1"},{"vsyncBackPorch","10"},{"vsyncFrontPorch","5"},
              {"rgbDe","38"},{"rgbHsync","39"},{"rgbVsync","40"},{"rgbPclk","41"}};
 for(int i=0;i<16;++i) wide.fields["rgbData"+std::to_string(i)]=String(i+1);
 HarnessFormFields rgbForm(&wide);
 assert(applyDisplayRequestParameters(rgbForm,c,false,error));
 roundtrip();assert(d.matchesRgb800() && d.rgbDataPins[15]==16);
 reject(wide,"rgbFrequency","17999999");reject(wide,"touchBackend","cst816d");
 reject(wide,"width","480");reject(wide,"cs","7");reject(wide,"controlBackend","tca9554");
 reject(wide,"pclkActiveNeg","0");reject(wide,"backlightChannel","256");
 for(const auto& bad:std::map<std::string,int>{{"width",66336},{"rotation",256},{"backlightChannel",256},
     {"hsyncPulseWidth",2},{"controlAddress",32},{"rgbFrequency",16000000}}){
    auto copy=stored;copy[bad.first.c_str()]=bad.second;initializeDisplayDefaults(legacy);error="";
    loadDisplay(copy.as<JsonObject>(),legacy,error);assert(!error.isEmpty());
 }

 // Edit the reloaded display in place. SPI forms omit the hidden RGB fields.
 roundtrip();c.params.display=d;
 assert(applyDisplayRequestParameters(emptyForm,c,false,error) && c.params.display.matchesRgb800());
 reject(switched,"rgbInitProfile","rgb_800x480");
 reject(switched,"rgbFrequency","18000000");
 reject(switched,"spiFrequency","7999999");
 HarnessFormFields toSpi(&switched);error="";
 assert(applyDisplayRequestParameters(toSpi,c,false,error));
 roundtrip();
 assert(d.matchesSt7796() && d.claimsTouchAddress(0x15) && d.spiFrequency==10000000 && d.rotation==3);
 assert(!strcmp(d.rgbInitProfile,"st7701_type1") && !d.rgbFrequency && !d.pclkActiveNeg);
 assert(!d.hsyncPulseWidth && !d.hsyncFrontPorch && !d.hsyncBackPorch);
 assert(!d.vsyncPulseWidth && !d.vsyncFrontPorch && !d.vsyncBackPorch);
 assert(d.rgbDe==-1 && d.rgbVsync==-1 && d.rgbHsync==-1 && d.rgbPclk==-1);
 for(auto pin:d.rgbDataPins)assert(pin==-1);
 c.params.display=d;
 for(const char* key:{"mosi","sclk","cs","dc","touchSda","touchScl"})wide.fields[key]="-1";
 wide.fields["touchBackend"]="none";
 assert(applyDisplayRequestParameters(rgbForm,c,false,error));
 roundtrip();assert(d.matchesRgb800() && d.rgbDataPins[15]==16);
}
'''.replace('DEFINITIONS', definitions).replace('SAVE', save).replace('LOAD', load),
                         [ROOT / 'test/mocks', ROOT / 'include', ROOT / 'src', json])


if __name__ == '__main__':
    unittest.main()
