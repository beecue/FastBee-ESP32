"""Exercise production GT911 register polling, release and orientation."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test.unit.test_panel_runtime_regressions import block

ROOT = Path(__file__).resolve().parents[2]


class Gt911BackendTests(unittest.TestCase):
    def test_gt911_chip_checksum_is_independent_of_the_working_copy(self):
        # Filtered boot shape. Do not use the existing deployment verdict as evidence.
        from scripts.idf.jc1060_acceptance import V3_BLOCKS, V3_PARAMS, gt911

        def receipt(chip, valid, residue):
            tag = "D0E6CD35" if chip == "EB" else "12345678"
            return dict(
                signals={"ESP-ROM:esp32p4": 1, "JC_V3_TOUCH_READY": 1}, panic=False,
                gtArms=0, gtResult=[], gtUnverified=0, sourceFailures=0, profileFaults=0,
                startup=[f"JC_V3_GT911_REPORT_ONLY width=1085 height=600 configRejected={1-valid} reads=3 live=1"],
                gt911=["GT911: device product=39313100 fw=0x1060 reported=1085x600 config=1024x600"] + [
                    f"GT911: config attempt={i} version=0x63 maxPoints=5 switch1=0x0D refresh=20ms "
                    f"checksum=0x{chip} fresh=0x00 valid={valid}" for i in (1, 2, 3)],
                blocks=V3_BLOCKS, paramsSha=[V3_PARAMS], vendorVersion=[["63", "63"]],
                configCheck=[[chip, chip, chip, "C9", "0", tag]],
                profiles=[["00", "4663", chip, "C9", "1"]], source=[["00", residue, str(valid)]],
                configAudit=[f"JC_V3_GT911_AUDIT matched=1 bytes=184 checksum={chip} fresh=0 retries=0"],
                linear=[["185", "1", chip, "C9", "1"]], linearCount=1, linearBeforeReady=True,
                cache=[f"JC_V3_GT911_CACHE device={chip} local=C9 verified=1"], io=[[0, 0, 0, 0, 1]] * 2)

        legacy = receipt("EB", 0, "22")
        result = gt911(legacy)
        self.assertEqual(result["failed"], ["CHIP_CHECKSUM"])
        self.assertFalse(result["ready"] or result["chipValid"])
        self.assertTrue(result["ramValid"] and result["touchReady"] and result["reportOnly"])
        self.assertEqual((result["expected"], result["residue"]), ("C9", "22"))
        self.assertIsNone(gt911(dict(legacy, source=[["00", "22", "1"]]))["chipValid"])
        self.assertEqual(gt911(dict(legacy, chipRam=[["0", "1"]]))["failed"], ["CHIP_CHECKSUM"])
        self.assertIsNone(gt911(dict(legacy, chipRam=[["1", "1"]]))["chipValid"])
        wrong_tag = [["EB", "EB", "EB", "C9", "0", "D0E6CD34"]]
        self.assertIsNone(gt911(dict(legacy, configCheck=wrong_tag))["chipValid"])
        valid = receipt("C9", 1, "00")
        self.assertTrue(gt911(valid)["ready"])
        self.assertTrue(gt911(dict(valid, chipRam=[["1", "1"]]))["ready"])
        for flags in (None, [], "11", [None], [["0", "1"]], [["1", "0"]], [["1", "1"]] * 2,
                      [["1"]], [["1", "1", "1"]], [[1, 1]], [[True, True]]):
            with self.subTest(chipRam=flags):
                self.assertFalse(gt911(dict(valid, chipRam=flags))["ready"])
        for key in valid:
            self.assertFalse(gt911({k: v for k, v in valid.items() if k != key})["ready"], key)
        for change in (dict(panic=True), dict(gtArms=1), dict(profileFaults=1), dict(linearBeforeReady=False),
                       dict(linearCount=2), dict(gt911=valid["gt911"][:-1]), dict(startup=legacy["startup"]),
                       dict(configCheck=valid["configCheck"] * 2), dict(configCheck=[None]),
                       dict(configCheck=[["C9", "C9", "EB", "C9", "0", "12345678"]]),
                       dict(configCheck=[["C9", "C9", "C9", "C9", "1", "12345678"]]),
                       dict(configCheck=[["C9", "C9", "C9", "C9", "0", "ZZZZZZZZ"]]),
                       dict(blocks=V3_BLOCKS[::-1]), dict(paramsSha=["0" * 64]), dict(vendorVersion=[["62", "63"]]),
                       dict(io=[[0, 0, 0, 0, 0]] * 2), dict(io=[True]), dict(cache=legacy["cache"])):
            self.assertFalse(gt911({**valid, **change})["ready"], change)

    def test_gt911_table_reader_rejects_truncation_and_invalid_tokens(self):
        from scripts.idf.jc1060_acceptance import read_gt911_table

        params = b"\x63" + bytes(range(183))
        for suffix in (b"", b"\x90", b"\x90\x00", b"\x90\x01"):
            payload = params + suffix
            for prefix in (b"", b"\x80\x47"):
                raw = prefix + payload
                text = b"{\n" + b", ".join(f"0x{v:02X}".encode() for v in raw) + b"\n}"
                self.assertEqual(read_gt911_table(raw, "bin"), payload)
                self.assertEqual(read_gt911_table(text, "hex"), payload)
        plain = params.hex(" ").encode()
        self.assertEqual(read_gt911_table(plain.ljust(8192), "hex"), params)
        for raw in (b"", params[:-1], params + b"\x90\x02", params + bytes(3),
                    b"\x80\x48" + params + b"\x90\x00", b"\x80\x47" + params + b"\x90\xff"):
            with self.assertRaises(ValueError):
                read_gt911_table(raw, "bin")
        for bad in (plain.ljust(8193), b"{" + plain, plain + b"}", plain + b" 90 02",
                    b"\xff " + plain, b"0xG1 " + plain, b"0 " + plain, b"000 " + plain):
            with self.assertRaises(ValueError):
                read_gt911_table(bad, "hex")
        with self.assertRaises(ValueError):
            read_gt911_table(plain, "text")

    def test_gt911_table_comparison_requires_matching_module_and_parameter_bytes(self):
        from hashlib import sha256
        from unittest.mock import patch
        from scripts.idf import jc1060_acceptance as acceptance

        # Synthetic table with checksum D9. FB leaves the same 0x22 residue as the observed board.
        params = b"\x63" + bytes(range(1, 184))
        blocks = [[reg, str(len(part)), str(sum(part)), sha256(part).hexdigest()] for reg, part in
                  (("8047", params[:112]), ("80B7", params[112:142]), ("80D5", params[142:]))]
        compare = acceptance.compare_gt911_table
        with patch.multiple(acceptance, V3_PARAMS=sha256(params).hexdigest(), V3_BLOCKS=blocks):
            for suffix, valid, fresh in ((b"", None, None), (b"\xd9", True, None),
                                         (b"\xd9\x00", True, 0), (b"\xd9\x01", True, 1),
                                         (b"\xfb\x00", False, 0)):
                result = compare(params + suffix, 0)
                self.assertEqual(result["differentRanges"], [])
                self.assertTrue(result["moduleMatches"] and result["parametersMatch"])
                self.assertEqual(result["calculatedChecksum"], "D9")
                self.assertEqual(result["checksum"], f"{suffix[0]:02X}" if suffix else None)
                self.assertIs(result["checksumValid"], valid)
                self.assertEqual(result["fresh"], fresh)
                self.assertEqual(result["sameParametersValidChecksum"], valid is True)
                self.assertEqual(result["provenance"], "NOT_VERIFIED")
                self.assertIs(result["deviceWrite"], False)

            # Opposite changes within one block preserve both its sum and the full checksum.
            table = params + b"\xd9\x00"
            for i, region in ((110, "8047-80B6"), (112, "80B7-80D4"), (142, "80D5-80FE")):
                changed = bytearray(table)
                changed[i], changed[i + 1] = changed[i + 1], changed[i]
                result = compare(bytes(changed), 0)
                self.assertTrue(result["checksumValid"])
                self.assertEqual(result["differentRanges"], [region])
                self.assertFalse(result["parametersMatch"] or result["sameParametersValidChecksum"])
            other = compare(table, 5)
            self.assertTrue(other["parametersMatch"] and other["checksumValid"])
            self.assertFalse(other["moduleMatches"] or other["sameParametersValidChecksum"])
            with patch.object(acceptance, "V3_PARAMS", "0" * 64):
                self.assertFalse(compare(table, 0)["parametersMatch"])
            incorrect_sum = [row.copy() for row in blocks]
            incorrect_sum[1][2] = "0"
            with patch.object(acceptance, "V3_BLOCKS", incorrect_sum):
                self.assertEqual(compare(table, 0)["differentRanges"], ["80B7-80D4"])
            for malformed in (table[:183], table + b"0", params + b"\xd9\x02"):
                with self.assertRaises(ValueError):
                    compare(malformed, 0)
            for module in (-1, 6, False, "0"):
                with self.assertRaises(ValueError):
                    compare(table, module)

    def test_production_register_protocol_and_rotation(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
        backend = (ROOT / "include/screen/ScreenBackend.h").read_text(encoding="utf-8")
        source = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <memory>
#include <map>
#include <cstdio>
#include <cstdlib>
#include "core/RuntimeResourceSnapshot.h"
#undef assert
#define assert(condition) do { if (!(condition)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); std::exit(86); } } while (false)
class String : public std::string {
public: using std::string::string; using std::string::operator=;
 bool isEmpty() const {return empty();}
};
#include "config.inc"
enum{INPUT=0,OUTPUT=1,LOW=0,HIGH=1};
void pinMode(uint8_t,int){}
void digitalWrite(uint8_t,int){}
uint32_t now=0;
uint32_t millis(){return now;}
void delay(uint32_t ms){now+=ms;}
struct Logger {
 unsigned pollLogs=0;
 std::string cache,io,check,audit,vendor,profile,params,source,linear;
 std::vector<std::string> blocks;
 template<class...Args> void capture(const char* format,Args...args){
   char line[160];
   if(strstr(format,"JC_V3_GT911_LINEAR")){
     std::snprintf(line,sizeof(line),format,args...);linear=line;
   }
   if(strstr(format,"JC_V3_GT911_SOURCE")||strstr(format,"JC_V3_GT911_BLOCK")){
     std::snprintf(line,sizeof(line),format,args...);
     if(strstr(format,"_SOURCE"))source=line;else blocks.emplace_back(line);
   }
   if(strstr(format,"JC_V3_GT911_PROFILE")||strstr(format,"JC_V3_GT911_PARAMS")){
     std::snprintf(line,sizeof(line),format,args...);
     (strstr(format,"_PROFILE")?profile:params)=line;
   }
   if(strstr(format,"JC_V3_GT911_CHECK")||strstr(format,"JC_V3_GT911_AUDIT")||strstr(format,"JC_V3_GT911_VENDOR")){
     std::snprintf(line,sizeof(line),format,args...);
     (strstr(format,"_CHECK")?check:strstr(format,"_VENDOR")?vendor:audit)=line;
   }
 }
 template<class...Args> void infof(const char* format,Args...args){
   capture(format,args...);
   if(strstr(format,"GT911: polls=")) ++pollLogs;
   if(strstr(format,"JC_V3_GT911_CACHE")||strstr(format,"JC_V3_GT911_IO")){
     char line[128];std::snprintf(line,sizeof(line),format,args...);
     (strstr(format,"_CACHE")?cache:io)=line;
   }
 }
 template<class...Args> void warningf(const char* f,Args...a){capture(f,a...);}
} LOGGER;
void initConfig();
struct TwoWire {
 uint8_t getBusNum() const{return 0;}
 uint16_t getTimeOut() const{return 20;}
 uint8_t registers[65536]{};
 uint8_t address=0,present=0x14;
 bool both=false;
 uint8_t timeoutAt=0,shortAt=0;
 uint16_t reg=0,readAt=0,failRead=0;
 uint16_t failWrite=0;
 unsigned failWriteCount=0;
 bool failAck=false;
 bool failVerify=false;
 bool coordinateMode=false;
 uint32_t configReadyAt=0;
 unsigned configStarts=0,checksumReads=0,freshReads=0;
 unsigned freshBusy=0,failConfigPass=0,busyFreshRead=0;
 uint8_t burst=0; bool badOverlap=false,badPair=false,badVersion=false,badId=false;
 unsigned tailReads=0,moduleReads=0;
 std::vector<unsigned> singleReads;
 bool unstableConfig=false,unstablePoint=false;
 bool changeAfterFirst=false,unstableStatus=false;
 unsigned idleReads=0,statusReads=0;
 unsigned failOnce=0,stallMs=0,changeOnce=0,switchStatusAt=0;
 std::vector<unsigned> chunks;
 size_t remaining=0;
 unsigned clears=0;
 std::vector<uint8_t> sent;
 std::vector<uint16_t> writes;
 void beginTransmission(uint8_t addr){
#if FASTBEE_JC_V3_APP
   assert(addr==0x5d);
#endif
   address=addr;sent.clear();
 }
 size_t write(uint8_t byte){sent.push_back(byte);return 1;}
 size_t write(const uint8_t* data,size_t n){sent.insert(sent.end(),data,data+n);return n;}
 int endTransmission(bool=true){
   if(!both && address!=present)return 2;
   if(sent.empty())return address==timeoutAt ? 5 : 0;
   assert(sent.size()>=2);reg=(sent[0]<<8)|sent[1];
   if(sent.size()>2){
     writes.push_back(reg);
#if FASTBEE_JC_V3_APP
     assert((reg==0x814e || reg==0x8040) && sent.size()==3 && sent[2]==0);
#endif
     if(failAck)return 4;
     if(reg==failWrite && failWriteCount>0){--failWriteCount;return 4;}
     assert(sent.size()==3);
     assert(reg==0x8040 || reg==0x814e || reg==0x804c || reg==0x80ff || reg==0x8100);
     if(reg==0x8040){assert(sent[2]==0);coordinateMode=true;}
     if(reg==0x814e){assert(sent[2]==0);++clears;}
     registers[reg]=sent[2];
   }
   return 0;
 }
 size_t requestFrom(uint8_t addr,uint8_t count){
#if FASTBEE_JC_V3_APP
   if(reg==0x814a){assert(count==1);++moduleReads;}
   if(moduleReads>=2 && reg>=0x8047 && reg<=0x8100 && count==1)singleReads.push_back(reg);
   if(reg==0x8047 && count!=1){
     ++configStarts;
     chunks.push_back(count);
     if(configStarts==failConfigPass){remaining=0;return 0;}
     if(changeAfterFirst && count==11){
       ++registers[0x8067];--registers[0x8068]; // unchanged sum
     }
     if(unstableConfig)registers[0x8067]^=4;
   }
   if(reg==0x814e){
     ++statusReads;
     if(statusReads==switchStatusAt)registers[0x814e]=0x81;
     if(failOnce){--failOnce;now+=stallMs;remaining=0;return 0;}
     if(count==9 && (unstablePoint || changeOnce)){
       if(changeOnce)--changeOnce;
       registers[0x8150]^=1;
     }
     if(idleReads && !--idleReads)registers[0x814e]=0x80;
     if(unstableStatus)registers[0x814e]^=1;
   }
   if(reg>=0x8047 && reg<0x80ff){
     assert(count<=16 && reg+count<=0x8100);
     if(reg+count==0x8100)++tailReads;
   }
   if(reg==0x80ff){assert(count==1);++checksumReads;}
   if(reg==0x8100){
     assert(count==1);++freshReads;
     if(freshBusy)registers[0x8100]=--freshBusy ? 1 : 0;
   }
#endif
   if((!both && addr!=present) || reg==failRead || (failVerify && reg==0x804c && !writes.empty())){remaining=0;return 0;}
   if(reg==0x8047 && configReadyAt && now>=configReadyAt){configReadyAt=0;initConfig();}
   readAt=reg;remaining=count-(addr==shortAt && count>0);return remaining;
 }
 size_t available(){return remaining;}
 int read(){
   assert(remaining);--remaining;const auto address=readAt++;
   if(address==0x8100 && busyFreshRead && freshReads==busyFreshRead)return 1;
   if(badVersion && address==0x8047 && !remaining)return registers[address]^1;
   if(badId && address==0x8140 && remaining==2)return '8';
   if(badOverlap && reg==0x80f0 && address==0x80fd)return registers[address]^1;
   if(badPair && reg==0x80fe && address==0x80ff)return registers[address]^1;
   if(burst && reg<0x80ff && address==0x80ff)return burst;
   return registers[address];
 }
} wire;
namespace FastBee {
class I2CBusManager {
public:
 std::map<const void*,uint8_t> owners;
 uint8_t busyAddress=0;
 static I2CBusManager& instance(){static I2CBusManager m;return m;}
 bool acquire(const void* p,int,int,uint32_t,String&,ResourceConsumerRole role){
   assert(role==ResourceConsumerRole::Touch);
   owners.emplace(p,0);return true;
 }
 bool claimAddress(const void* p,uint8_t a,String&){
   if(a==busyAddress)return false;
   owners.at(p)=a;return true;
 }
 bool ownsAddress(const void* p,uint8_t a){return owners.count(p) && owners.at(p)==a;}
 bool release(const void* p,uint32_t){owners.erase(p);return true;}
 void deferRelease(const void* p){owners.erase(p);}
 TwoWire* wire(const void* p){return owners.count(p)?&::wire:nullptr;}
};
int failLockAt=-1;
class I2CBusLock {
 bool good;
public:
 explicit I2CBusLock(uint32_t):good(failLockAt<=0 || --failLockAt!=0){}
 bool locked(){return good;}
};
}
#if FASTBEE_JC_V3_APP
constexpr int ESP_OK=0;
unsigned linearMode=0,linearReads=0;
int i2cWriteReadNonStop(uint8_t num,uint16_t addr,const uint8_t* ptr,size_t size,
                        uint8_t* data,size_t n,uint32_t timeout,size_t* count){
 assert(num==0&&addr==0x5d&&size==2&&ptr[0]==0x80&&ptr[1]==0x47&&n==185&&timeout==20);
 ++linearReads;
 *count=n;
 memcpy(data,wire.registers+0x8047,n);
 if(linearMode==1){++data[111];--data[112];}
 if(linearMode==2)data[184]=0xc9;
 if(linearMode>=3){memset(data,0xee,n);*count=linearMode==3?184:n;}
 return linearMode==4?-1:ESP_OK;
}
bool digestFail=false;
uint8_t reference[184];
int mbedtls_sha256(const uint8_t* p,size_t n,uint8_t* out,int is224){
 // Feed the measured digest only for a byte-exact synthetic fixture.
 const uint8_t measured[32]={
   0x07,0x76,0x54,0x28,0x5c,0x48,0xaf,0xae,0xaa,0x0b,0xed,0x4f,0x0a,0x45,0x0e,0x08,
   0x07,0x4f,0x42,0x5d,0x86,0x5e,0xd3,0x22,0x50,0x03,0x3f,0x28,0xc6,0xc1,0xc4,0xa5};
 assert(!is224);
 if(digestFail)return -1;
 if(n==184 && !memcmp(reference,p,n))memcpy(out,measured,32);
 else {
   assert(n==184 || n==112 || n==30 || n==42);
   if(n!=184)assert(!memcmp(p,reference+(n==112?0:n==30?112:142),n));
   memset(out,0xab,32);
 }
 return 0;
}
#endif
#include "Gt911TouchBackend.cpp"
void initConfig(){
 // Nonzero vendor fields prove initialization preserves every other byte.
 for(unsigned i=0;i<184;++i)wire.registers[0x8047+i]=i*7+3;
 wire.registers[0x8048]=0xe0;wire.registers[0x8049]=1;
 wire.registers[0x804a]=0xe0;wire.registers[0x804b]=1;
 wire.registers[0x804c]=0xa5;
 uint8_t sum=0;for(unsigned i=0;i<184;++i)sum+=wire.registers[0x8047+i];
 wire.registers[0x80ff]=0-sum;wire.registers[0x8100]=0;
 wire.writes.clear();wire.failRead=wire.failWrite=0;wire.failWriteCount=0;
 wire.coordinateMode=false;
 wire.registers[0x814e]=0x81; // Latched startup data must not become a tap.
}
void report(uint8_t status,uint16_t x=0,uint16_t y=0){
 wire.registers[0x814e]=wire.coordinateMode?status:0;
 wire.registers[0x814f]=3;
 wire.registers[0x8150]=x;wire.registers[0x8151]=x>>8;
 wire.registers[0x8152]=y;wire.registers[0x8153]=y>>8;
 now+=20;
}
void expectTap(FastBee::Screen::ITouchBackend& touch,int rawX,int rawY,int x,int y){
 FastBee::Screen::TouchPoint point;
 const unsigned before=wire.clears;
 report(0x81,rawX,rawY);
 assert(touch.poll(point)&&point.pressed&&!point.cancelled&&point.contactId==3);
 assert(point.x==x&&point.y==y);
 report(0x80);
 assert(touch.poll(point)&&!point.pressed&&!point.cancelled&&point.contactId==3);
 assert(point.x==x&&point.y==y&&wire.clears==before+2);
}
int main(){
 using namespace FastBee::Screen;
 memcpy(wire.registers+0x8140,"911",4);
 initConfig();
 uint8_t original[186];memcpy(original,wire.registers+0x8047,sizeof(original));
 DisplayConfigParams c{};strcpy(c.touchBackend,"gt911");
#if FASTBEE_JC_P4_DISPLAY
 strcpy(c.backend,"dsi");strcpy(c.driver,"jd9165");strcpy(c.controlBackend,"none");
 c.mosi=c.sclk=c.cs=c.dc=c.touchRst=c.touchInt=c.controlSda=c.controlScl=-1;
 c.rgbDe=c.rgbVsync=c.rgbHsync=c.rgbPclk=-1;memset(c.rgbDataPins,-1,sizeof(c.rgbDataPins));
 c.touchSda=7;c.touchScl=8;c.rst=5;c.backlight=23;c.backlightActiveHigh=true;
 c.width=1024;c.height=600;c.i2cFrequency=100000;c.bufferLines=16;c.colorDepth=16;
 String error; auto t=createTouchBackend(c,error);
#if FASTBEE_JC_V3_APP
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_JC_WIRING"&&wire.writes.empty());
 c.rst=-1;
 // Only the other address is present. Never fall back to it on V3.
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_NOT_FOUND"&&wire.writes.empty());
 wire.present=0x5d;
#endif
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_JC_RESOLUTION"&&wire.writes.empty());
 c.touchRst=22;assert(!t->begin(c,error)&&wire.writes.empty());c.touchRst=-1;
 c.rst=-1;
 wire.both=true;
#if !FASTBEE_JC_V3_APP
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_AMBIGUOUS"&&wire.writes.empty());
#endif
 assert(FastBee::I2CBusManager::instance().owners.empty());
 for(int addr:{0x5d,0x14})for(int fault=0;fault<4;++fault){
   if(FASTBEE_JC_V3_APP && addr==0x14)continue;
   wire.timeoutAt=fault==0?addr:0;
   wire.shortAt=fault==1?addr:0;
   FastBee::failLockAt=fault<2?-1:(addr==0x5d?2:4)+(fault-2);
   assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_PROBE_FAILED"&&wire.writes.empty());
   assert(FastBee::I2CBusManager::instance().owners.empty());
 }
 wire.timeoutAt=wire.shortAt=0;
 FastBee::failLockAt=-1;
 wire.both=false;
 wire.registers[0x8143]='A';
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_NOT_FOUND"&&wire.writes.empty());
 assert(FastBee::I2CBusManager::instance().owners.empty());
 wire.registers[0x8143]=0;
 for(int r=0;r<4;r++){
   c.rotation=r;initConfig();wire.present=(r&1)?0x14:0x5d;
#if FASTBEE_JC_V3_APP
   // Dual responders and primary alone must both work after teardown.
   wire.both=r%2==0;wire.present=0x5d;
   if(r)assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_JC_WIRING"&&wire.writes.empty());
   c.rotation=0;
#endif
   wire.registers[0x8048]=0;wire.registers[0x8049]=4;
   wire.registers[0x804a]=0x58;wire.registers[0x804b]=2;
   uint8_t sum=0;for(unsigned i=0;i<184;++i)sum+=wire.registers[0x8047+i];
   wire.registers[0x80ff]=0-sum;
   memcpy(original,wire.registers+0x8047,186);
#if FASTBEE_JC_V3_APP
   if(r==0){
     auto& bus=FastBee::I2CBusManager::instance();
     for(uint8_t busy:{0x5d,0x14}){
       bus.busyAddress=busy;
       unsigned starts=wire.configStarts;
       assert(!t->begin(c,error)&&bus.owners.empty()&&wire.configStarts==starts&&wire.writes.empty());
     }
     bus.busyAddress=0;
     // F12 observed a stable but invalid configuration, while the live
     // product registers independently report 1085 x 600. Synthetic RAM.
     uint8_t savedId[10];memcpy(savedId,wire.registers+0x8140,10);
     const uint8_t active[]={0x60,0x10,0x3d,0x04,0x58,0x02};
     memcpy(wire.registers+0x8144,active,6);
     wire.registers[0x8047]=0x63;wire.registers[0x804d]=0x0d;wire.registers[0x8056]=15;
     uint8_t total=0;for(unsigned i=0;i<184;++i)total+=wire.registers[0x8047+i];
     wire.registers[0x80fe]+=uint8_t(0-total-0xc9);
     memcpy(reference,wire.registers+0x8047,184);
     wire.registers[0x80ff]=0xeb;
     wire.registers[0x814e]=0x80;
     // A transient fault must not promote the next C9 read to a generic
     // 1024-wide panel. Three attempts with one unusable pass are not proof.
     for(int checksum:{0xc9,0xeb})for(unsigned pass:{1U,2U,3U})for(bool busy:{false,true}){
       wire.registers[0x80ff]=checksum;
       wire.configStarts=wire.freshReads=0;
       wire.failConfigPass=busy?0:pass;
       // The second and third passes also read Fresh before their first chunk.
       wire.busyFreshRead=busy?2*pass-1:0;
       assert(!t->begin(c,error)&&!t->ready()&&wire.writes.empty()&&bus.owners.empty());
       assert(error==(pass<3?"SCREEN_TOUCH_GT911_CONFIG_CONFIRM":
                     busy?"SCREEN_TOUCH_GT911_CONFIG_PENDING":"SCREEN_TOUCH_GT911_CONFIG_READ_FAILED"));
       assert(wire.configStarts==3&&!linearReads);
       if(busy)assert(wire.freshReads>=wire.busyFreshRead);
       wire.failConfigPass=wire.busyFreshRead=0;
     }
     // Recomputing a valid raw checksum cannot convert the measured 1085-wide
     // controller to ordinary mode, even if its config still says 1024.
     for(int reg:{0x8047,0x8067,0x80fe}){
       ++wire.registers[reg];
       uint8_t sum=0;
       for(int i=0x8047;i<0x80ff;++i)sum+=wire.registers[i];
       wire.registers[0x80ff]=0-sum;
       assert(wire.registers[0x80ff]==0xc8);
       assert(!t->begin(c,error)&&!t->ready()&&wire.writes.empty()&&bus.owners.empty());
       assert(error=="SCREEN_TOUCH_GT911_CONFIG_CHANGED");
       --wire.registers[reg];
     }
     wire.registers[0x80ff]=0xeb;
     // Losing a tail read, inconsistent overlap or a third checksum value
     // must never authorize a write. Test a corrected and a legacy panel.
     wire.badId=true;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());wire.badId=false;
     wire.badVersion=true;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());wire.badVersion=false;
     assert(LOGGER.vendor.find("version=62 bulk=63")!=std::string::npos);
     wire.failRead=0x80fe;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());
     wire.failRead=0;wire.badOverlap=true;
     assert(!t->begin(c,error)&&wire.writes.empty());wire.badOverlap=false;
     wire.badPair=true;
     assert(!t->begin(c,error)&&wire.writes.empty());wire.badPair=false;
     wire.burst=0xaa;assert(!t->begin(c,error)&&wire.writes.empty());
     wire.burst=0;
     // Even when all three reads agree, changes with the same sum cannot
     // qualify another electrode map for the measured board exception.
     for(int reg:{0x8067,0x80b7,0x80d5,0x80fd}){
       ++wire.registers[reg];--wire.registers[reg+1];
       assert(!t->begin(c,error)&&!t->ready()&&wire.writes.empty()&&bus.owners.empty());
       assert(LOGGER.source=="JC_V3_GT911_SOURCE matched=0");
       --wire.registers[reg];++wire.registers[reg+1];
     }
     wire.failRead=0x814a;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());wire.failRead=0;
     digestFail=true;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());digestFail=false;
     assert(!linearReads);
     for(linearMode=1;linearMode<=4;++linearMode){
       wire.registers[0x814e]=0x80;LOGGER.linear.clear();
       if(linearMode<=2){
         assert(!t->begin(c,error)&&!t->ready()&&wire.writes.empty()&&bus.owners.empty());
         assert(LOGGER.linear=="JC_V3_GT911_LINEAR conflict=1");
       }else{
         // Discard every partial byte. Only the verified snapshots qualify.
         assert(t->begin(c,error)&&t->ready());
         assert(LOGGER.linear=="JC_V3_GT911_LINEAR bytes=0 matched=0 chip=EB ram=C9 ready=1");
         for(auto reg:wire.writes)assert(reg==0x814e);
         t->end();wire.writes.clear();
       }
       assert(linearReads==linearMode&&wire.registers[0x80ff]==0xeb&&!wire.registers[0x8100]);
     }
     linearMode=0;
     for(unsigned mode=0;mode<6;++mode){
       wire.registers[0x80ff]=mode==0?0xc9:0xeb;
       wire.burst=mode==1?0xc9:0;
       wire.registers[0x814e]=0x80;wire.coordinateMode=true;
       wire.tailReads=0;LOGGER.audit.clear();
       now=UINT32_MAX-2100;
       if(mode==1){
         assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());
         assert(LOGGER.check.find("single=EB pair=C9 tail=C9")!=std::string::npos);
         continue;
       }
       assert(t->begin(c,error)&&t->ready()&&wire.tailReads==2);
       assert(LOGGER.linear.find(mode==0?"bytes=185 matched=1 chip=C9 ram=C9 ready=1":
                                         "bytes=185 matched=1 chip=EB ram=C9 ready=1")!=std::string::npos);
       assert(LOGGER.vendor.find("version=63 bulk=63")!=std::string::npos);
       assert(LOGGER.check.find(mode==0?
             "single=C9 pair=C9 tail=C9":"single=EB pair=EB tail=EB")!=std::string::npos);
       if(mode==0 || mode==2){
         // Both the verified and report-only map use the live 1085 columns.
         // Fixed expectations include the centre rounding boundary and the
         // three icon centres of the JC 1024 x 600 desktop.
         const int raw[]={0,542,1084},logical[]={0,511,1023};
         for(int i=0;i<3;++i)for(int y:{0,300,599})expectTap(*t,raw[i],y,logical[i],y);
         expectTap(*t,331,245,312,245);
         expectTap(*t,543,245,512,245);
         expectTap(*t,755,245,712,245);
         // An invalid first sample must not slide into a new control tap.
         TouchPoint bad;
         for(int issue=0;issue<3;++issue){
           report(0x81,issue==0?65535:543,issue==1?600:245);
           if(issue==2)wire.registers[0x814f]=5;
           assert(!t->poll(bad)&&t->ready());
           report(0x81,543,245);assert(!t->poll(bad));
           report(0x80);assert(t->poll(bad)&&!bad.pressed&&!bad.cancelled);
         }
         expectTap(*t,1083,598,1022,598);
       }
       TouchPoint p;now+=5500;
       // Ignore the delayed check while a finger owns the gesture.
       report(0x81,1084,599);assert(t->poll(p)&&p.pressed&&p.x==1023&&p.y==599);
       report(0x80);assert(t->poll(p)&&!p.pressed);
       if(mode==2 || mode==3)wire.failRead=0x8047;
       if(mode==4){++wire.registers[0x8067];--wire.registers[0x8068];}
       if(mode==5)wire.registers[0x8100]=1;
       for(int n=0;n<24 && t->ready();++n){
         now+=250;report(0x80);assert(!t->poll(p));
         if(mode==2&&n==1)wire.failRead=0;
       }
       assert((LOGGER.audit.find("matched=1")!=std::string::npos)==(mode<3));
       if(mode<3)assert(wire.tailReads==3);
       if(mode==2)assert(LOGGER.audit.find("retries=1")!=std::string::npos);
       if(mode==3)assert(LOGGER.audit.find("received=0")!=std::string::npos);
       assert(t->ready()==(mode<4));
       for(auto reg:wire.writes)assert(reg==0x814e);
       t->end();wire.writes.clear();wire.failRead=0;
       if(mode==4){--wire.registers[0x8067];++wire.registers[0x8068];}
       wire.registers[0x8100]=0;
     }
     now=0;wire.burst=0;wire.registers[0x80ff]=0xeb;wire.registers[0x814e]=0x80;
     // Independently addressed readback, including both ends of the table.
     for(int mode=0;mode<10;++mode){
       wire.registers[0x80ff]=mode==1?0xc9:0xeb;
       wire.registers[0x814a]=mode==2?1:mode==3?6:0;
       wire.registers[0x814e]=0x80;
       wire.burst=0;digestFail=false;
       wire.moduleReads=0;wire.singleReads.clear();
       LOGGER.profile.clear();LOGGER.params.clear();LOGGER.audit.clear();LOGGER.blocks.clear();
       now=UINT32_MAX-8000;
       if(mode==2||mode==3){
         assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());
         continue;
       }
       assert(t->begin(c,error)&&t->ready());
       assert(LOGGER.source.find(mode==1?"matched=1 residue=00 valid=1":"matched=1 residue=22 valid=0")!=std::string::npos);
       digestFail=mode==4;
       uint8_t raw[186];memcpy(raw,wire.registers+0x8047,sizeof(raw));
       TouchPoint p;now+=5300;
       for(int n=0;n<218 && t->ready();++n){
         if(n==17 && mode==5)wire.registers[0x814a]=4;
         if(n==17 && mode==6)wire.registers[0x8100]=1;
         if(n==17 && mode==7)wire.failRead=0x8067;
         if(n==17 && mode==8){++wire.registers[0x8067];--wire.registers[0x8068];}
         if(n==49 && mode==8)wire.failRead=0x8067; // mismatch followed by short reads
         if(n==17 && mode==9)wire.registers[0x80ff]=0xc9;
         now+=n<16?250:60;report(0x80);assert(!t->poll(p));
       }
       if(mode<=4){
         assert(wire.moduleReads==3&&wire.singleReads.size()==186);
         for(unsigned j=0;j<186;j++)assert(wire.singleReads[j]==0x8047+j);
         assert(!memcmp(raw,wire.registers+0x8047,186));
         if(mode==4)assert(LOGGER.profile.find("consistent=0")!=std::string::npos);
         else assert(LOGGER.profile.find(mode==1?"chip=C9 ram=C9 valid=1 fresh=0 chipValid=1 ramValid=1":
                                                "chip=EB ram=C9 valid=1 fresh=0 chipValid=0 ramValid=1")!=std::string::npos);
         now+=30000;report(0x80);assert(!t->poll(p)&&t->ready());
       }else assert(LOGGER.profile.empty()&&LOGGER.audit.find("matched=0")!=std::string::npos);
       assert(t->ready()==(mode<=4||mode==7));
       assert((LOGGER.params.find("sha256=07765428")!=std::string::npos)==(mode==0||mode==1));
       if(mode<2){
         assert(LOGGER.blocks.size()==3);
         assert(LOGGER.blocks[0].find("reg=8047 bytes=112 ")!=std::string::npos);
         assert(LOGGER.blocks[1].find("reg=80B7 bytes=30 ")!=std::string::npos);
         assert(LOGGER.blocks[2].find("reg=80D5 bytes=42 ")!=std::string::npos);
       }else assert(LOGGER.blocks.empty());
       for(auto reg:wire.writes)assert(reg==0x814e);
       t->end();wire.writes.clear();wire.failRead=0;
       memcpy(wire.registers+0x8047,raw,sizeof(raw));
     }
     now=0;wire.burst=0;wire.registers[0x814a]=0;wire.moduleReads=0;
     wire.unstableConfig=true;
     assert(!t->begin(c,error)&&bus.owners.empty()&&wire.writes.empty());
     wire.unstableConfig=false;wire.registers[0x8067]^=4;
     for(int reg:{0x8144,0x8146,0x8047,0x804c,0x804d,0x8056,0x80fe,0x80ff}){
       wire.registers[reg]^=1;
       assert(!t->begin(c,error)&&bus.owners.empty()&&wire.writes.empty());
       wire.registers[reg]^=1;
     }
     --wire.registers[0x80fe];++wire.registers[0x80ff]; // same residual, different pair
     assert(!t->begin(c,error)&&bus.owners.empty()&&wire.writes.empty());
     ++wire.registers[0x80fe];--wire.registers[0x80ff];
     wire.changeAfterFirst=true;
     assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_CONFIG_CHANGED"&&wire.writes.empty());
     wire.changeAfterFirst=false;--wire.registers[0x8067];++wire.registers[0x8068];
     wire.failRead=0x8052; // second transaction of the 11-byte pass
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());
     wire.failRead=0;
     wire.unstableStatus=true;
     assert(!t->begin(c,error)&&wire.writes.empty());
     wire.unstableStatus=false;
     wire.registers[0x814e]=0;wire.statusReads=0;
     assert(!t->begin(c,error)&&wire.statusReads==4&&wire.writes.empty()&&bus.owners.empty());
     wire.idleReads=3;wire.chunks.clear();
     assert(t->begin(c,error)&&t->ready()&&wire.idleReads==0);
     assert((wire.chunks==std::vector<unsigned>{16,11,8}));
     assert(wire.writes.size()==1&&wire.writes[0]==0x814e);
     t->end();wire.writes.clear();
     wire.registers[0x814e]=0xff;
     assert(!t->begin(c,error)&&wire.writes.empty()&&bus.owners.empty());
     wire.registers[0x814e]=0x81;wire.failAck=true;
     assert(!t->begin(c,error)&&bus.owners.empty()&&wire.writes.size()==1&&wire.writes[0]==0x814e);
     wire.failAck=false;wire.writes.clear();
     // The controller is already reporting. Only status ACKs are allowed.
     wire.coordinateMode=true;
     uint8_t snapshot[186];memcpy(snapshot,wire.registers+0x8047,186);
     unsigned before=wire.configStarts;
     now+=35000; // A late reinitialization starts a new diagnostic interval.
     unsigned logs=LOGGER.pollLogs;
     assert(t->begin(c,error)&&t->ready()&&error.empty()&&wire.configStarts==before+3);
     assert(LOGGER.cache=="JC_V3_GT911_CACHE device=EB local=C9 verified=1");
     assert(!memcmp(snapshot,wire.registers+0x8047,186));
     TouchPoint point;
     report(0x81,120,120);assert(!t->poll(point));
     assert(LOGGER.pollLogs==logs);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     now+=30000;report(0);assert(!t->poll(point)&&LOGGER.pollLogs==logs+1);
     report(0x81,300,200);assert(t->poll(point)&&point.pressed);
     report(0x81,1085,200);assert(t->poll(point)&&point.cancelled);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     report(0x81,500,200);assert(t->poll(point)&&point.pressed);
     report(0x82);assert(t->poll(point)&&point.cancelled);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     // A transient bus error must reread, validate, and ACK just once.
     before=wire.clears;wire.failOnce=1;
     report(0x81,240,120);assert(t->poll(point)&&point.pressed&&wire.clears==before+1);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     // A lost sample during release cannot commit a stale control action.
     report(0x81,240,120);assert(t->poll(point)&&point.pressed);
     wire.failOnce=1;report(0x80);
     assert(t->poll(point)&&point.cancelled&&!point.pressed);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     // Once the retry budget is consumed, leave the report unacknowledged.
     now=UINT32_MAX-23;wire.failOnce=1;wire.stallMs=8;before=wire.clears;
     report(0x81,300,150);assert(!t->poll(point)&&wire.clears==before&&t->ready());
     wire.stallMs=0;assert(t->poll(point)&&point.pressed&&wire.clears==before+1);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     wire.failAck=true;before=wire.writes.size();
     report(0x81,320,140);assert(!t->poll(point)&&wire.writes.size()==before+1);
     wire.failAck=false;report(0x80);assert(!t->poll(point));
     // An in-flight coordinate change is not an I2C transfer error.
     wire.changeOnce=2;before=wire.clears;
     report(0x81,350,150);assert(t->poll(point)&&point.pressed&&wire.clears==before+1);
     report(0x80);assert(t->poll(point)&&!point.pressed);
     report(0x81,500,200);wire.unstablePoint=true;
     before=wire.clears;assert(!t->poll(point)&&wire.clears==before);
     wire.unstablePoint=false;
     // Never turn two fingers into a new press during confirmation.
     wire.switchStatusAt=wire.statusReads+2;
     report(0x82);assert(!t->poll(point)&&wire.clears==before);
     report(0x81,500,200);assert(!t->poll(point));
     report(0x80);assert(t->poll(point)&&!point.pressed);
     now+=30000;report(0);assert(!t->poll(point));
     assert(LOGGER.io=="JC_V3_GT911_IO bus=3 changed=4 retry=4 recovered=2 cache=1");
     report(0xff);assert(!t->poll(point)&&!t->ready());
     t->end();assert(bus.owners.empty());
     for(auto reg:wire.writes)assert(reg==0x814e);
     assert(!memcmp(snapshot,wire.registers+0x8047,186));
     memcpy(wire.registers+0x8140,savedId,10);
     memcpy(wire.registers+0x8047,original,186);
     wire.registers[0x814e]=0x81;wire.writes.clear();wire.coordinateMode=false;
     // Even a valid sum cannot authorize mode/status writes during a refresh.
     wire.registers[0x8100]=1;
     assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_CONFIG_PENDING"&&wire.writes.empty());
     assert(FastBee::I2CBusManager::instance().owners.empty());
     wire.registers[0x8100]=0;
     for(uint16_t reg:{0x8057,0x80f7,0x80ff,0x8100}){
       wire.failRead=reg;
       assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_CONFIG_READ_FAILED"&&wire.writes.empty());
       assert(FastBee::I2CBusManager::instance().owners.empty());
     }
     wire.failRead=0;
     wire.configStarts=wire.checksumReads=wire.freshReads=0;
     wire.freshBusy=3;
     assert(t->begin(c,error)&&error.empty()&&wire.configStarts==3);
     assert(wire.checksumReads==3&&wire.freshReads==3&&wire.writes.size()==2);
     t->end();wire.writes.clear();
     assert(FastBee::I2CBusManager::instance().owners.empty());
   }
   wire.registers[0x80ff]^=1;
   assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_CONFIG_CHECKSUM_INVALID"&&wire.writes.empty());
   wire.registers[0x80ff]^=1;
   assert(FastBee::I2CBusManager::instance().owners.empty());
#endif
   assert(t->begin(c,error)&&t->ready());TouchPoint p;
   assert(FastBee::I2CBusManager::instance().owners.size()==2);
   for(int n=0;n<3;n++)for(int x:{0,512,1023})for(int y:{0,300,599}){
     const int xs[]={x,y,1023-x,599-y},ys[]={y,1023-x,599-y,x};
     report(0x81,x,y);assert(t->poll(p)&&p.pressed&&p.x==xs[c.rotation]&&p.y==ys[c.rotation]);
     report(0x80);assert(t->poll(p)&&!p.pressed);
   }
   report(0x81,1023,599);assert(t->poll(p)&&p.pressed);
   report(0x81,1024,599);assert(t->poll(p)&&p.cancelled);
   report(0x81,42,52);assert(!t->poll(p));
   report(0x80);assert(t->poll(p)&&!p.pressed);
   report(0x81,42,52);assert(t->poll(p)&&p.pressed);
   report(0x82);assert(t->poll(p)&&p.cancelled);
   report(0x81,40,50);assert(!t->poll(p));
   report(0x80);assert(t->poll(p)&&!p.pressed);
   wire.failRead=0x814e;assert(!t->poll(p));now+=2100;assert(!t->poll(p)&&!t->ready());
   t->end();assert(FastBee::I2CBusManager::instance().owners.empty());
   assert(memcmp(original,wire.registers+0x8047,186)==0);
   for(auto reg:wire.writes)assert(reg==0x8040||reg==0x814e);
 }
 return 0;
#else
 c.touchSda=15;c.touchScl=7;c.touchRst=c.touchInt=-1;
 c.i2cFrequency=100000;
 // The JC V3 profile forbids rotation. Exercise scaling before rotation
 // on a generic 320 x 480 display with a non-matching GT911 sensor grid.
 for(int r=0;r<4;++r){
   initConfig();c.width=320;c.height=480;c.rotation=r;
   wire.registers[0x8048]=0x3d;wire.registers[0x8049]=0x04;
   wire.registers[0x804a]=0x58;wire.registers[0x804b]=0x02;
   uint8_t sum=0;for(unsigned i=0;i<184;++i)sum+=wire.registers[0x8047+i];
   wire.registers[0x80ff]=0-sum;
   String error;auto t=createTouchBackend(c,error);
   assert(t&&t->begin(c,error)&&t->ready());
   const int rawX[]={0,542,1084},nativeX[]={0,159,319};
   const int rawY[]={0,300,599},nativeY[]={0,239,479};
   for(int i=0;i<3;++i)for(int j=0;j<3;++j){
     const int x=nativeX[i],y=nativeY[j];
     const int xs[]={x,y,319-x,479-y},ys[]={y,319-x,479-y,x};
     expectTap(*t,rawX[i],rawY[j],xs[r],ys[r]);
   }
   t->end();assert(FastBee::I2CBusManager::instance().owners.empty());
 }
 // Exercise both non-square panels at the corners, edge midpoints and center.
 for(int width:{320,800})for(int r=0;r<4;++r){
   initConfig();
   c.width=width;c.height=480;c.rotation=r;
   wire.registers[0x8048]=width&255;wire.registers[0x8049]=width>>8;
   uint8_t sum=0;for(unsigned i=0;i<184;++i)sum+=wire.registers[0x8047+i];
   wire.registers[0x80ff]=0-sum;
   String error;auto t=createTouchBackend(c,error);
   assert(t && t->begin(c,error) && t->ready());
   TouchPoint p;
   for(int x:{0,width/2,width-1})for(int y:{0,240,479}){
     const int xs[]={x,y,width-1-x,479-y},ys[]={y,width-1-x,479-y,x};
     report(0x81,x,y);assert(t->poll(p)&&p.pressed&&p.x==xs[r]&&p.y==ys[r]);
     report(0x80);assert(t->poll(p)&&!p.pressed);
   }
   t->end();assert(FastBee::I2CBusManager::instance().owners.empty());
 }
 c.width=c.height=480;c.i2cFrequency=100000;
 for(int rotation=0;rotation<4;++rotation){
   initConfig();
   c.rotation=rotation;String error;auto t=createTouchBackend(c,error);
   assert(t && t->begin(c,error) && t->ready());
   assert(wire.coordinateMode && wire.registers[0x814e]==0);
   assert(wire.registers[0x804c]==0xa1); // preserve reserved high nibble
   assert(wire.writes.size()>=3 && wire.writes[0]==0x804c && wire.writes[1]==0x80ff && wire.writes[2]==0x8100);
   uint8_t sum=0;for(unsigned i=0;i<185;++i)sum+=wire.registers[0x8047+i];
   assert(sum==0 && wire.registers[0x8100]==1);
   for(unsigned i=0;i<184;++i)if(i!=5)assert(original[i]==wire.registers[0x8047+i]);
   TouchPoint p;
   assert(!t->poll(p)); // Startup residue must not escape as a first tap.
   unsigned before=wire.clears;
   report(1,70,110);assert(!t->poll(p) && wire.clears==before);
   // Feed physical pixels produced by each display rotation; touch must be
   // the inverse transform and return the same logical target (70,110).
   const uint16_t xs[]={70,369,409,110},ys[]={110,70,369,409};
   report(0x81,xs[rotation],ys[rotation]);
   assert(t->poll(p) && p.pressed && p.x==70 && p.y==110 && p.contactId==3);
   report(0);assert(!t->poll(p)); // no new packet is not a release
   report(0x80);assert(t->poll(p) && !p.pressed && p.x==70 && p.y==110);
   report(0x80);assert(!t->poll(p)); // release exactly once
   report(0x86);assert(!t->poll(p));
   report(0x80);t->poll(p);
   for(int issue=0;issue<5;++issue){
     report(0x81,110,80);assert(t->poll(p)&&p.pressed&&!p.cancelled);
     report(issue==2?0x82:0x81,issue==0?480:110,issue==1?65535:80);
     if(issue==3)wire.registers[0x814f]=4;
     if(issue==4){report(0);now+=1000;}
     assert(t->poll(p)&&p.cancelled&&!p.pressed);
     report(0x81,90,100);assert(!t->poll(p));
     report(0x80);assert(t->poll(p)&&!p.pressed&&!p.cancelled);
   }
   report(0x81,200,300);wire.failRead=0x814f;before=wire.clears;
   assert(!t->poll(p) && wire.clears==before);
   wire.failRead=0;assert(t->poll(p) && p.pressed);
   report(0x80);wire.failAck=true;assert(t->poll(p)&&p.cancelled&&!p.pressed);
   wire.failAck=false;assert(t->poll(p) && !p.pressed);
   wire.failRead=0x814e;assert(!t->poll(p));wire.failRead=0;
   now+=30000;assert(!t->poll(p)); // bounded diagnostics do not fabricate input
   // Sustained I2C failure relinquishes readiness, never a synthetic tap.
   report(0x81,200,300);assert(t->poll(p) && p.pressed);
   wire.failRead=0x814e;assert(t->poll(p) && p.cancelled && t->ready());
   now+=1999;assert(!t->poll(p) && t->ready());
   ++now;assert(!t->poll(p) && !t->ready());
   wire.failRead=0;assert(!t->poll(p));
   t->end();assert(FastBee::I2CBusManager::instance().owners.empty() && !t->ready());
 }
 wire.present=0x5d;String error;auto t=createTouchBackend(c,error);
 assert(t->begin(c,error));t->end();
 // A responding bus address cannot identify a GT911 or authorize writes.
 initConfig();memcpy(wire.registers+0x8140,"1151",4);
 assert(!t->begin(c,error)&&error=="SCREEN_TOUCH_GT911_ID_INVALID"&&wire.writes.empty());
 memcpy(wire.registers+0x8140,"911",4);
 // Power-on ID can be readable before the vendor config has loaded.
 initConfig();memset(wire.registers+0x8047,0,186);
 wire.configReadyAt=now+70;
 assert(t->begin(c,error) && t->ready() && error.empty());
 assert(wire.registers[0x804c]==0xa1 && wire.registers[0x8048]==0xe0);
 assert(wire.coordinateMode && wire.registers[0x814e]==0);
 t->end();
 // An ACK on configuration alone cannot establish coordinate reporting.
 for(uint16_t fail: {0x8040,0x814e}){
   initConfig();wire.failWrite=fail;wire.failWriteCount=1;
   assert(!t->begin(c,error) && !t->ready());
   assert(error==(fail==0x8040?"SCREEN_TOUCH_GT911_MODE_WRITE_FAILED":"SCREEN_TOUCH_GT911_STATUS_CLEAR_FAILED"));
   assert(FastBee::I2CBusManager::instance().owners.empty());
   wire.failWrite=0;
   assert(t->begin(c,error) && error.empty() && t->ready());
   TouchPoint p;
   assert(!t->poll(p));
   report(0x81,90,120);assert(t->poll(p)&&p.pressed);
   report(0x81,90,200);assert(t->poll(p)&&p.pressed); // first-boot drag
   report(0x80);assert(t->poll(p)&&!p.pressed);
   t->end();
 }
 // An incomplete config read must not stage any writes.
 for(unsigned offset=0;offset<186;offset+=32){
   initConfig();wire.failRead=0x8047+offset;
   assert(!t->begin(c,error) && !t->ready());
   assert(error=="SCREEN_TOUCH_GT911_CONFIG_READ_FAILED" && wire.writes.empty());
   assert(FastBee::I2CBusManager::instance().owners.empty());
 }
 initConfig();wire.registers[0x8051]^=1;
 assert(!t->begin(c,error) && error=="SCREEN_TOUCH_GT911_CONFIG_CHECKSUM_INVALID" && wire.writes.empty());
 // A zero-filled configuration sums to zero but is not a usable panel map.
 for(unsigned mutation=0;mutation<4;++mutation){
   initConfig();
   if(mutation<2){
     memset(wire.registers+0x8047,0,186);
     if(mutation==1){wire.registers[0x804c]=1;wire.registers[0x80ff]=0xff;}
   }else{
     wire.registers[0x804c]=mutation==2?0:6;
     uint8_t sum=0;for(unsigned i=0;i<184;++i)sum+=wire.registers[0x8047+i];
     wire.registers[0x80ff]=0-sum;
   }
   assert(!t->begin(c,error) && error=="SCREEN_TOUCH_GT911_CONFIG_INVALID");
   assert(wire.writes.empty() && !t->ready() && FastBee::I2CBusManager::instance().owners.empty());
 }
 // Each failed write refuses activation and restores the original config.
 for(uint16_t fail: {0x804c,0x80ff,0x8100}){
   initConfig();wire.failWrite=fail;wire.failWriteCount=1;
   assert(!t->begin(c,error) && !t->ready());
   assert(error=="SCREEN_TOUCH_GT911_CONFIG_WRITE_FAILED");
   assert(FastBee::I2CBusManager::instance().owners.empty());
   assert(memcmp(original,wire.registers+0x8047,185)==0);
 }
 initConfig();wire.failWrite=0x80ff;wire.failWriteCount=10;
 assert(!t->begin(c,error) && error=="SCREEN_TOUCH_GT911_CONFIG_RESTORE_FAILED");
 assert(!t->ready() && FastBee::I2CBusManager::instance().owners.empty());
 assert(wire.writes.back()!=0x8100); // never apply incomplete restoration
 initConfig();wire.failVerify=true;
 assert(!t->begin(c,error) && error=="SCREEN_TOUCH_GT911_CONFIG_VERIFY_FAILED");
 assert(!t->ready() && FastBee::I2CBusManager::instance().owners.empty());
 wire.failVerify=false;
 initConfig();
 wire.present=0x20;assert(!t->begin(c,error) && error=="SCREEN_TOUCH_GT911_NOT_FOUND");
 assert(FastBee::I2CBusManager::instance().owners.empty());
#endif
}
'''
        with tempfile.TemporaryDirectory(prefix="fastbee-gt911-") as directory:
            base = Path(directory)
            (base / "config.inc").write_text("struct DisplayConfigParams " + block(config, "struct DisplayConfigParams") + ";", encoding="utf-8")
            for name in ["Arduino.h", "core/FeatureFlags.h", "core/I2CBusManager.h", "Wire.h", "systems/LoggerSystem.h",
                         "esp32-hal-i2c.h", "mbedtls/sha256.h"]:
                target = base / name
                target.parent.mkdir(exist_ok=True, parents=True)
                target.write_text("#pragma once\n", encoding="utf-8")
            (base / "screen").mkdir()
            (base / "screen/ScreenBackend.h").write_text(backend.replace('#include "core/PeripheralConfig.h"', ''), encoding="utf-8")
            cpp = base / "test.cpp"
            cpp.write_text(source, encoding="utf-8")
            exe = base / ("test.exe" if os.name == "nt" else "test")
            for jc, v3 in ((0, 0), (1, 0), (1, 1)):
                self.run_backend([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                  f"-DFASTBEE_JC_V3_APP={v3}", f"-DFASTBEE_JC_P4_DISPLAY={jc}",
                                  f"-DFASTBEE_BOARD_JC1060P470C={jc}",
                                  "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DARDUINO_ARCH_ESP32=1", f"-I{base}",
                                  f"-I{ROOT / 'include'}", f"-I{ROOT / 'src/screen'}", str(cpp), "-o", str(exe)], exe)

    def run_backend(self, command, exe):
        compiler = command[0]
        with self.subTest(profile=command[5:7]):
            result = subprocess.run(command,
                                    capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=40)
            self.assertEqual(result.returncode, 0,
                             f"compile exit={result.returncode} compiler={compiler}\n{result.stdout or ''}{result.stderr or ''}")
            result = subprocess.run([str(exe)], capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=10)
            self.assertEqual(result.returncode, 0,
                             f"runtime exit={result.returncode}\n{result.stdout or ''}{result.stderr or ''}")


if __name__ == "__main__":
    unittest.main()
