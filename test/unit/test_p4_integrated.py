"""The measured trial must never switch other builds to the COM11 layout."""
from pathlib import Path
import subprocess
import tempfile
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
with patch.object(sys, 'path', [str(ROOT / 'scripts/idf'), *sys.path]):
    import p4_integrated as trial


class IntegratedP4Tests(unittest.TestCase):
    def setUp(self):
        self.ini = (ROOT / 'platformio.ini').read_text(encoding='utf-8-sig')
        self.stats = {k: dict(pid=0x2145, internal=80*1024, size=1024000)
                      for k in ('person', 'capture')}

    def test_concurrent_profile_is_board_only(self):
        normal = trial.app.options(self.ini)
        profile = trial.Trial(self.stats, self.ini)
        for feature in ('CAMERA', 'CAMERA_PERSON'):
            self.assertIn('-DFASTBEE_ENABLE_' + feature + '=0', normal)
            self.assertIn('-DFASTBEE_ENABLE_' + feature + '=1', profile.flags)
        self.assertNotIn('-DFASTBEE_HIWONDER_CAMERA_TRIAL=1', normal)
        self.assertIn('-DFASTBEE_HIWONDER_CAMERA_TRIAL=1', profile.flags)
        self.assertIn('FASTBEE_CAMERA_RAM_BYTES 266240', profile.header)
        self.assertIn('FASTBEE_CAMERA_MIN_DRAM_KB 356', profile.header)
        self.assertEqual(normal, trial.app.options(self.ini))
        self.assertNotEqual(trial.OFFSETS['littlefs.bin'], trial.base.OFFSETS['littlefs.bin'])

    def test_measured_peak_gate(self):
        for peak in (0, -1, 96*1024+1):
            self.stats['capture']['internal'] = peak
            with self.assertRaises(ValueError):
                trial.Trial(self.stats, self.ini)

    def test_trial_preflight_only_accepts_valid_active_slot(self):
        source = (ROOT / 'src/core/PeripheralPreflightRouteSupport.cpp').read_text(encoding='utf-8')
        body = source[source.index('bool compiledBoardProfileSupported()'):source.index('namespace {')]
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as directory:
            cpp = Path(directory) / 'trial.cpp'
            exe = cpp.with_suffix('.exe')
            cpp.write_text("""
#include <cassert>
#include <string>
#define CHIP_IS_ESP32P4 1
#define FASTBEE_BOARD_HIWONDER_P4C5_CAM 1
#define FASTBEE_ENABLE_CAMERA 1
struct String : std::string { using std::string::string; bool isEmpty() const {return empty();} };
namespace FastBee {
enum class BoardProfileId { HIWONDER_P4C5_CAM = 6, OTHER = 7 };
struct BoardProfile { BoardProfileId id; const char* key; };
BoardProfile local{BoardProfileId::HIWONDER_P4C5_CAM, "hiwonder-p4c5-cam"};
const BoardProfile& getCompiledBoardProfile() {return local;}
namespace Camera { bool present=false; const int* compiledSlot(){static int pin;return present?&pin:nullptr;} }
""" + body + """
}
int main() {
    using namespace FastBee;
    assert(!compiledBoardProfileSupported() && !resolveBoardProfile("6"));
    Camera::present=true;
    assert(compiledBoardProfileSupported());
    for (auto key : {"", "6", "hiwonder-p4c5-cam"}) assert(resolveBoardProfile(key)==&local);
    assert(!resolveBoardProfile("0") && !resolveBoardProfile("7"));
    local.id=BoardProfileId::OTHER;
    assert(!compiledBoardProfileSupported() && !resolveBoardProfile(""));
}
""", encoding='utf-8')
            subprocess.run(['g++', '-std=c++17', '-DFASTBEE_HIWONDER_CAMERA_TRIAL=1',
                            str(cpp), '-o', str(exe)], check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_usb_host_is_not_the_initialization_flag(self):
        main = (ROOT / 'src/main.cpp').read_text(encoding='utf-8')
        setup = main.split('Serial.begin(115200);', 1)[1]
        self.assertIn('#if FASTBEE_HIWONDER_CAMERA_TRIAL', setup.split('esp_log_set_vprintf', 1)[0])
        self.assertLess(setup.index('Serial.setDebugOutput(true)'), setup.index('esp_log_set_vprintf'))
        self.assertIn('Serial.vprintf(format, args)', setup)
        self.assertLess(setup.index('Serial.setTxTimeoutMs(1)'), setup.index('Serial.setDebugOutput(true)'))
        logger = (ROOT / 'src/systems/LoggerSystem.cpp').read_text(encoding='utf-8')
        self.assertEqual(len([section for section in logger.split('#if !FASTBEE_HIWONDER_CAMERA_TRIAL')[1:]
                              if 'Serial.begin(' in section.split('#endif', 1)[0]]), 2)

    def test_local_preview_bounded_lifetime(self):
        header = (ROOT/'include/camera/LocalPreview.h').read_text(encoding='utf-8')
        self.assertNotIn('inline LocalPreview localPreview;', header)
        self.assertIn('static LocalPreview instance;', header)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as folder:
            stub = Path(folder)
            (stub / 'esp_timer.h').write_text(
                '#include <cstdint>\nint64_t nowUs=1000000;\n'
                'int64_t esp_timer_get_time(){return nowUs;}\n')
            (stub / 'esp_heap_caps.h').write_text('''
#include <cstdlib>
constexpr int MALLOC_CAP_SPIRAM=1, MALLOC_CAP_8BIT=2;
size_t budget=16000000;
int count=0;
size_t heap_caps_get_free_size(int){return budget;}
size_t heap_caps_get_largest_free_block(int){return budget;}
void* heap_caps_malloc(size_t n,int){++count;return std::malloc(n);}
void heap_caps_free(void* p){--count;std::free(p);}
''')
            (stub / 'preview.cpp').write_text('''
#include "camera/LocalPreview.h"
#include <cassert>
using namespace FastBee::Camera;
int main(){
    auto& p=localPreview();
    static uint8_t src[640*480*2]{};
    src[2564]=0xbe;src[2565]=0x12;
    p.offer(src,sizeof(src));
    assert(!count && !p.wanted() && !p.request());
    p.offer(src,sizeof(src)-1);
    budget=4096;
    p.offer(src,sizeof(src));
    assert(!count && p.limited());
    budget=16000000;
    nowUs+=999999;
    p.offer(src,sizeof(src));
    assert(!count && p.limited());
    nowUs++;
    p.offer(src,sizeof(src));
    assert(!p.limited());
    auto f=p.request();
    assert(f && f.get()[642]==0xbe && f.get()[643]==0x12);
    nowUs+=500000;
    p.offer(src,sizeof(src));
    assert(count==1 && !p.request());
    p.clear();
    assert(!p.wanted() && count==1);
    f.reset();
    assert(!count && !p.request());
    p.offer(src,sizeof(src));
    nowUs+=1101000;
    assert(!p.request() && !count);
    p.offer(src,sizeof(src));
    nowUs+=2500000;
    assert(!p.wanted() && !count);
    assert(!p.request());
    p.offer(src,sizeof(src));
    assert(count==1);
    p.clear();
    assert(!count && !p.wanted());
}
''')
            exe = stub / 'preview.exe'
            subprocess.run(['g++','-std=c++17','-Wextra','-Wall','-Werror','-I',folder,
                            '-I',str(ROOT/'include'),'-DESP_PLATFORM=1','-DFASTBEE_HIWONDER_CAMERA_TRIAL=1',
                            str(stub/'preview.cpp'),'-o',str(exe)],check=True,timeout=60)
            subprocess.run([str(exe)],check=True,timeout=8)

    def test_trial_diagnostics_are_measured(self):
        headers = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as folder:
            exe = Path(folder) / 'trial.exe'
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'include'), '-I', str(headers.parent),
                            '-DFASTBEE_HIWONDER_CAMERA_TRIAL=1', '-DFASTBEE_ENABLE_CAMERA=1',
                            '-DFASTBEE_ENABLE_CAMERA_PERSON=1',
                            str(ROOT / 'test/unit/cpp/camera_runtime.cpp'), '-o', str(exe)],
                           check=True, timeout=90)
            subprocess.run([str(exe)], check=True, timeout=10)
            # Repeat on the real trial path with the platform clock instrumented.
            esp = Path(folder) / 'live.exe'
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'test/unit/fixtures/camera_trio'),
                            '-I', str(ROOT / 'include'), '-I', str(headers.parent),
                            '-DESP_PLATFORM=1', '-DCAMERA_RUNTIME_MOCK_CLOCK=1', '-DNOMINMAX',
                            '-DFASTBEE_HIWONDER_CAMERA_TRIAL=1', '-DFASTBEE_ENABLE_CAMERA=1',
                            '-DFASTBEE_ENABLE_CAMERA_PERSON=1',
                            str(ROOT / 'test/unit/cpp/camera_runtime.cpp'), '-o', str(esp)],
                           check=True, timeout=90)
            subprocess.run([str(esp)], check=True, timeout=10)
        src = (ROOT / 'include/camera/p4/CameraPlatform.h').read_text(encoding='utf-8')
        self.assertIn('if (result.valid) {', src.split('detector_.process(', 1)[1].split('++samplesValid_', 1)[0])
        self.assertIn('static_cast<uint32_t>(micros() - started)', src)

    def test_bitrate_only_changes_the_hiwonder_trial(self):
        src = (ROOT / 'include/camera/p4/H264Encoder.h').read_text(encoding='utf-8')
        config = src.split('config.gop = config.fps = 15;', 1)[1].split('esp_h264_enc_hw_new', 1)[0]
        self.assertIn('#if FASTBEE_HIWONDER_CAMERA_TRIAL', config)
        trial, normal = config.split('#else')
        self.assertIn('config.rc = {240000, 22, 46};', trial)
        self.assertIn('config.rc = {1000000, 10, 45};', normal)
        self.assertIn('Width = 640, Height = 480', src)

    def test_p4_media_bursts_are_bounded(self):
        text = (ROOT / 'include/camera/gb/Endpoint.h').read_text(encoding='utf-8')
        guard = '#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)'
        self.assertEqual(text.count('.markVideo()'), 1)
        self.assertIn('if (mediaOpen_) media_.markVideo();', text)
        udp = (ROOT / 'include/camera/gb/Udp.h').read_text(encoding='utf-8')
        self.assertEqual(udp.count('void markVideo() {'), 1)
        mark = udp.split('void markVideo() {', 1)[1].split('    }', 1)[0]
        code = text.split('const bool result = dialog_.pump', 1)[1]
        body, end = code.split(guard, 1)[1].split('#endif', 1)[0].split('#else', 1)
        self.assertIn('registered(clock()) && peerCurrent() && media_.write(bytes, n)', end)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as folder:
            cpp = Path(folder) / 'burst.cpp'
            exe = cpp.with_suffix('.exe')
            cpp.write_text("""
#include <cassert>
#include <cstdint>
#define pdMS_TO_TICKS(n) (n)
enum { IPPROTO_IP=0, IP_TOS=1 };
static int marked=0;
int setsockopt(int fd, int level, int option, const char* tos, unsigned length) {
    assert(fd==7 && level==IPPROTO_IP && option==IP_TOS);
    assert(*reinterpret_cast<const int*>(tos)==136 && length==sizeof(int));
    ++marked;
    return -1;
}
int main() {
    int Invalid=-1, socket_=Invalid;
    auto markVideo=[&](){
""" + mark + """
    };
    markVideo();
    assert(!marked);
    socket_=7;
    markVideo();
    assert(marked==1 && socket_==7);
    bool firstPacket=true, allowed=true, paced_=false;
    uint32_t firstAt=0, now=UINT32_MAX-1;
    uint32_t lastPacket_=0, mediaAccepted_=0, mediaRejected_=0, mediaTimeouts_=0;
    struct Socket {
        bool accept=true;
        bool write(const uint8_t*, unsigned) { return accept; }
    } media_;
    const uint8_t bytes[]={0};
    const unsigned n=sizeof(bytes);
    auto clock=[&](){return now;};
    auto registered=[&](uint32_t t){assert(t==now);return true;};
    auto peerCurrent=[&](){return allowed;};
    bool revoke=false;
    unsigned delay=0;
    auto vTaskDelay=[&](uint32_t ticks){delay=ticks;now+=ticks;if(revoke)allowed=false;};
    auto send=[&](){
""" + body + """
    };
    assert(send() && now==UINT32_MAX-1);
    assert(send() && now==10 && delay==12);
    now=firstAt+96;
    assert(send() && delay==8 && now==firstAt+104);
    firstPacket=true;
    const auto prior=now;
    assert(send() && delay==8 && now==prior+8 && now==firstAt);
    revoke=true;
    assert(!send() && mediaAccepted_==4 && !mediaRejected_);
    revoke=false;
    allowed=true;
    now=firstAt+232;
    assert(!send() && mediaTimeouts_==1);
    firstPacket=true;
    media_.accept=false;
    const auto lastAccepted=lastPacket_;
    delay=0;
    assert(!send() && mediaRejected_==1 && mediaAccepted_==4);
    assert(lastPacket_==lastAccepted && !delay);
    mediaTimeouts_=mediaAccepted_=mediaRejected_=UINT32_MAX;
    assert(!send() && mediaRejected_==UINT32_MAX && lastPacket_==lastAccepted);
    media_.accept=true;
    assert(send() && mediaAccepted_==UINT32_MAX && lastPacket_==now);
    now=firstAt+232;
    assert(!send() && mediaTimeouts_==UINT32_MAX);
}
""", encoding='utf-8')
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Werror', str(cpp), '-o', str(exe)],
                           check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_hwcdc_patch_is_pinned_and_exclusive(self):
        import os
        core = Path(os.environ.get('PLATFORMIO_CORE_DIR') or Path.home() / '.platformio')
        sdk = core / 'packages/framework-arduinoespressif32/cores/esp32/HWCDC.cpp'
        if not sdk.is_file():
            self.skipTest('Requires the reviewed Arduino P4 component')
        self.assertEqual(trial.entry.sha(sdk), trial.CDC_SOURCE)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as folder:
            work = Path(folder)
            target = work / trial.CDC
            target.parent.mkdir(parents=True)
            target.write_bytes(sdk.read_bytes())
            with patch.object(trial.entry, "ROOT", ROOT):
                trial.stage_cdc(work)
                patched = target.read_text(encoding='utf-8')
                self.assertEqual(patched.count('usb_serial_jtag_ll_txfifo_flush();'), 2)
                self.assertEqual(patched.count('kickTxEndpoint();'), 6)
                self.assertIn('if (!tx_feeding && usb_serial_jtag_ll_txfifo_writable())', patched)
                block = patched.split('tx_feeding = true;', 1)[1].split('tx_feeding = false;', 1)[0]
                self.assertIn('usb_serial_jtag_ll_write_txfifo(queued_buff, queued_size)', block)
                self.assertIn('usb_serial_jtag_ll_txfifo_flush();', block)
                with self.assertRaises(ValueError):
                    trial.stage_cdc(work)
            self.assertEqual(trial.entry.sha(sdk), trial.CDC_SOURCE)

    def test_foreground_supervisor_and_live_lease(self):
        src = (ROOT / 'src/core/FastBeeFramework.cpp').read_text(encoding='utf-8')
        self.assertEqual(src.count('slot->owner->supervise('), 1)
        code = src.split('bool refreshCameraOwner(', 1)[1].split('#endif', 1)[0]
        code = 'bool refreshCameraOwner(' + code
        self.assertIn('ensureCameraSupervisor(network.get());', src)
        self.assertIn('if (!closeCameraSupervisor())', src)
        runtime = (ROOT / 'include/core/CameraRuntime.h').read_text(encoding='utf-8')
        self.assertIn('uint32_t(clock() - refreshed) < 1500', runtime)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as directory:
            cpp = Path(directory) / 'lease.cpp'
            exe = cpp.with_suffix('.exe')
            cpp.write_text("""
#include <cassert>
#include <cstdint>
#include <atomic>
#define FASTBEE_HIWONDER_CAMERA_TRIAL 1
#define pdMS_TO_TICKS(n) (n)
constexpr int tskIDLE_PRIORITY=0, pdPASS=1;
int creates=0, ticks=0;
bool enabled=true, viaWifi=true, access=true;
void (*worker)(void*)=nullptr;
int xTaskCreate(void (*fn)(void*), const char*, unsigned bytes, void*, int, void*) {
    assert(bytes==6144);
    if (++creates==1) return 0;
    worker=fn;
    return pdPASS;
}
void vTaskDelete(void*) {}
void vTaskDelay(int ms) {
    assert(ms==250);
    if (++ticks==480) enabled=false;
}
enum class NetworkType { NET_WIFI };
struct FBNetworkManager {
    bool ok=true;
    bool acquireWorkerBudgetBaselineRead() const {return access;}
    bool isNetworkConnected() const { return ok; }
    bool networkTransitionAvailable() const { return true; }
    NetworkType getNetworkType() const { return NetworkType::NET_WIFI; }
} current, *network=&current;
constexpr int WL_CONNECTED=1;
using IPAddress=const uint8_t*;
struct Wifi {
    int status() const {return WL_CONNECTED;}
    uint8_t ip[4]{10,0,0,7},mask[4]{255,255,255,0};
    IPAddress localIP() {return ip;}
    IPAddress subnetMask() {return mask;}
} WiFi;
uint64_t esp_timer_get_time(){return 0;}
namespace FastBee {
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() {static RuntimeFeatureManager r;return r;}
    bool shouldEnable(const char*) {return enabled;}
};
struct MemoryBudget {
    static uint32_t dram8Free(){return 320000;}
    static uint32_t dram8Largest(){return 110000;}
};
namespace Camera {
struct Lease {
    int n=0; uint32_t ip=0;
    int ticket() {return n;}
    void publish(int t,uint32_t i,uint32_t m,uint64_t){assert(t==n && m==0xffffff00);ip=i;++n;}
    void revoke(){ip=0;++n;}
};
Lease& networkLease(){static Lease l;return l;}
struct Slot {
    int polls=0;
    Slot* owner=this;
    bool needsSta() const {return viaWifi;}
    void supervise(bool active,bool){assert(active==enabled);++polls;}
};
Slot* compiledSlot(){static Slot s;return &s;}
}
}
""" + code + """
#endif
int main(){
    using namespace FastBee::Camera;
    ensureCameraSupervisor(network);
    assert(!cameraSupervisorRunning && !worker);
    ensureCameraSupervisor(network);
    ensureCameraSupervisor(network);
    assert(creates==2 && cameraSupervisorRunning);
    // No foreground loop calls during a two-minute Web hold.
    worker(network);
    assert(ticks==480 && compiledSlot()->polls==481 && !cameraSupervisorRunning);
    assert(!networkLease().ip);
    ensureCameraSupervisor(network);assert(creates==2);
    enabled=true;
    refreshCameraOwner(network);assert(networkLease().ip==0x0a000007);
    current.ok=false;refreshCameraOwner(network);assert(!networkLease().ip);
    current.ok=true;WiFi.ip[3]=9;refreshCameraOwner(network);
    assert(networkLease().ip==0x0a000009);
    access=false;refreshCameraOwner(network);assert(!networkLease().ip);
    access=true;viaWifi=false;refreshCameraOwner(network);assert(!networkLease().ip);
    assert(closeCameraSupervisor());
    ensureCameraSupervisor(network);assert(creates==2);
}
""", encoding='utf-8')
            subprocess.run(['g++','-std=c++17',str(cpp),'-o',str(exe)],check=True,timeout=30)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_external_dma_allocation_and_query_use_distinct_capabilities(self):
        src = (ROOT / 'include/camera/p4/CameraPlatform.h').read_text(encoding='utf-8')
        self.assertIn('heap_caps_get_largest_free_block(external)', src)
        self.assertIn('external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;', src)
        self.assertIn('CaptureCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;', src)
        self.assertIn('heap_caps_aligned_alloc(alignment, bytes, CaptureCaps)', src)
        self.assertIn('alignment, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT', src)
        method = src[src.index('    bool admit(Stage stage'):src.index('    uint8_t* reserveCapture')]
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as directory:
            cpp = Path(directory) / 'admit.cpp'
            exe = cpp.with_suffix('.exe')
            cpp.write_text("""
#include <cassert>
#define SOC_PSRAM_DMA_CAPABLE 1
enum class Stage { Capture, Detection, Encoder };
struct H264Encoder { static constexpr int FrameBytes = 460800; };
struct Resources {
    int psramBlock, dmaBlock;
    bool meets(int n) const {return dmaBlock>=n;}
};
struct Board {
    Resources r{614400,65536};
    static constexpr int CaptureBytes=614400;
    void *encoded_=nullptr,*captureInput_=nullptr;
    bool entropy=true;
    bool verified(int) const {return true;}
    bool entropyReady() const {return entropy;}
    Resources resources() const {return r;}
    int floor(Stage,bool) const {return 65536;}
""" + method + """
};
int main() {
    Board b;
    assert(b.admit(Stage::Capture,false) && b.admit(Stage::Encoder,false));
    b.r.psramBlock--;assert(!b.admit(Stage::Capture,false));
    b.r.psramBlock=460799;assert(!b.admit(Stage::Encoder,false));
    b.captureInput_=b.encoded_=&b;
    assert(b.admit(Stage::Capture,true) && b.admit(Stage::Encoder,true));
    b.entropy=false;assert(!b.admit(Stage::Encoder,true));
    b.r.dmaBlock--;assert(!b.admit(Stage::Capture,true));
}
""", encoding='utf-8')
            subprocess.run(['g++','-std=c++17',str(cpp),'-o',str(exe)],check=True,timeout=30)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_preserve_low_flash_and_single_app(self):
        cursor = 8 << 20
        for name in ('factory', 'nvs', 'spiffs'):
            part = trial.PARTS[name]
            self.assertEqual(part['offset'], cursor)
            self.assertEqual(part['size'] % 4096, 0)
            cursor += part['size']
        self.assertEqual(cursor, 16 << 20)
        self.assertEqual(trial.PARTS['nvs']['size'], 65536)
        self.assertEqual(trial.OFFSETS['littlefs.bin'], trial.PARTS['spiffs']['offset'])
        self.assertEqual(len(trial.PARTS), 3)

