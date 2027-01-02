"""JC V3 control bus and migration rehearsal. No hardware or serial traffic."""
import os
from copy import deepcopy
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    import jc1060_acceptance as acceptance
    import jc1060_fit as layout
    import jc1060_slot as slot
    import jc1060_firmware as firmware
finally:
    sys.path.pop(0)


class JcV3Tests(unittest.TestCase):
    def test_native_gb_media_and_settings(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler)
        headers = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / ("jc-gb.exe" if os.name == "nt" else "jc-gb")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DFASTBEE_JC_V3_GB=1", "-I", str(headers.parent), "-I", str(ROOT / "include"),
                            str(ROOT / "test/unit/cpp/jc_gb_media.cpp"), "-o", str(exe)], check=True, timeout=90)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_sta_boot_and_retry_reuse_the_c6_transport(self):
        source = (ROOT / "src/network/NetworkManager.cpp").read_text(encoding="utf8")
        start = source.index("void FBNetworkManager::startBootStaRetryScan()")
        retry = source[start:source.index("\n}", start) + 2]
        hal = """bool hostedDeinitWiFi() {
  hosted_wifi_active = false;
  if (!hosted_ble_active) {
    return hostedDeinit();
  }
  return true;
}"""

        def substitute(text, old, new):
            self.assertEqual(text.count(old), 1)
            return text.replace(old, new)

        unit = r"""
#include <cassert>
#define FASTBEE_JC_V3_APP 1
#define LOG_INFO(...) ((void)0)
#define LOG_INFOF(...) ((void)0)
bool hosted_wifi_active=true, hosted_ble_active=false, hosted_initialized=true;
unsigned long millis() { return 100; }
struct Dns { void stopMDNS() {} };
struct Radio {
    int calls=0;
    void disconnectAsync(bool off, bool erase) { assert(!off && !erase); ++calls; }
} WiFi;
enum class BootStaRetryScanState { DRIVER_NULL_SETTLE, AUTH_COOLDOWN };
struct FBNetworkManager {
    Dns* dnsManager=nullptr;
    unsigned _bootConnectRetries=0, _bootStaRetryCandidateCount=1;
    unsigned long _bootStaRetryScanStartedAt=0, _authRetryCooldownMs=0;
    bool _bootStaRetryScanInProgress=false;
    BootStaRetryScanState _bootStaRetryScanState=BootStaRetryScanState::AUTH_COOLDOWN;
    void startBootStaRetryScan();
};
""" + retry + "\n" + firmware.host.retain_board_transport(hal, substitute) + r"""
int main() {
    FBNetworkManager manager;
    manager.startBootStaRetryScan();
    assert(!WiFi.calls && manager._bootStaRetryScanInProgress);
    assert(manager._bootStaRetryScanState==BootStaRetryScanState::DRIVER_NULL_SETTLE);
    ++manager._bootConnectRetries;
    manager.startBootStaRetryScan();
    assert(WiFi.calls==1);
    manager._authRetryCooldownMs=60000;
    manager.startBootStaRetryScan();
    assert(WiFi.calls==2 && manager._bootStaRetryScanState==BootStaRetryScanState::AUTH_COOLDOWN);
    assert(hostedDeinitWiFi() && !hosted_wifi_active && hosted_initialized);
    hosted_initialized=false;
    assert(!hostedDeinitWiFi());
}
"""
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "jc-sta.exe"
            subprocess.run([compiler, "-std=c++17", "-x", "c++", "-", "-o", str(exe)],
                           input=unit, text=True, encoding="utf8", timeout=60, check=True)
            subprocess.run([str(exe)], timeout=10, check=True)

    def test_local_monitor_access_and_revocation(self):
        route = (ROOT / "src/network/handlers/ScreenPanelRouteHandler.cpp").read_text(encoding="utf8")
        self.assertIn('server->on(AsyncURIMatcher::exact("/api/screen-panel/monitor"), HTTP_POST', route)
        handler = route[route.index("namespace Still ="):].split("#endif", 1)[0]
        cc = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(cc, "C++17 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-monitor-") as work:
            (Path(work) / "monitor.inc").write_text(handler, encoding="utf8")
            exe = Path(work) / ("monitor.exe" if os.name == "nt" else "monitor")
            subprocess.run([cc, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", work,
                            str(ROOT / "test/unit/cpp/jc_monitor.cpp"), "-o", str(exe)], check=True, timeout=60)
            subprocess.run([str(exe)], check=True, timeout=8)

    def test_c6_live_acceptance(self):
        # Production collects only these non-sensitive fields for one reset.
        samples = acceptance.link_samples(
            "JC_V3_C6_LINK ms=30001 tx=1 peer=1 ram=1\r\n"
            "JC_V3_C6_LINK ms=60002 tx=1 peer=1 ram=1\n"
            "JC_V3_C6_LINK ms=90003 tx=1 peer=1 ram=1\n")
        self.assertEqual(len(samples), 3)
        for ver, mode in (("2.3.2", "legacy232"), ("2.12.3", "native2123")):
            boot = dict(seconds=135.02, panic=False, resetReason=["USB"],
                        signals={"Loaded app from partition at offset 0x20000": 1,
                                 "JC_V3_SLOT_READY": 1, "JC_V3_BOOT_DRAWN": 1,
                                 "ESP-ROM:esp32p4": 1, "[STEP3]": 1,
                                 "[Hosted] RPC ready": 1, "[STEP13]": 2},
                        startup=["JC_V3_C6_EN_RELEASED", "JC_V3_SDIO_FIRST base=0 count=35 poll=0",
                                 f"JC_V3_C6_PROFILE host=2.12.3 mode={mode}"],
                        hostedEvents=[f"[Hosted] RPC ready, slave={ver} elapsed=2533 ms"],
                        rpcFailures=[], transportDetails=[], linkSamples=samples)
            self.assertTrue(acceptance.hosted(boot)["ready"])
            boot["hostedEvents"].append("Transport active")
            boot["startup"].append("JC_V3_WIFI_RAM_READY")
            self.assertTrue(acceptance.hosted(boot)["ready"])
            for overrides in (dict(seconds=129), dict(panic=True), dict(resetReason=["USB", "WDT"]),
                              dict(startup=boot["startup"][1:]), dict(rpcFailures=["RPC timeout"]),
                              dict(transportDetails=["SDIO_STOP"]), dict(linkSamples=[]),
                              dict(startup=boot["startup"] + ["Transport TX not ready"]),
                              dict(hostedEvents=boot["hostedEvents"] + ["No response from slave"]),
                              dict(hostedEvents=["[Hosted] RPC ready, slave=2.3.1 elapsed=30 ms"]),
                              dict(hostedEvents=boot["hostedEvents"] * 2),
                              dict(linkSamples=samples[::-1]), dict(linkSamples=samples[:2]),
                              dict(linkSamples=samples + [[180000, 1, 1, 1]]),
                              dict(linkSamples=[samples[2], samples[2]])):
                self.assertFalse(acceptance.hosted({**boot, **overrides})["ready"], overrides)
            for index in range(1, 4):
                failed = deepcopy(boot)
                failed["linkSamples"][1][index] = 0
                self.assertFalse(acceptance.hosted(failed)["ready"])
            for marker in ("JC_V3_LOCAL_ONLY", "[Hosted] RPC unavailable", "Rebooting"):
                failed = deepcopy(boot)
                failed["signals"][marker] = 1
                self.assertFalse(acceptance.hosted(failed)["ready"])
            boot["startup"][2] = "JC_V3_C6_PROFILE host=2.12.3 mode=unsupported"
            self.assertFalse(acceptance.hosted(boot)["ready"])

    def test_c6_versioned_requests(self):
        framework = (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf8")
        link = framework.split("bool startHostedLink()", 1)[1].split("\n}", 1)[0]
        self.assertLess(link.index("hostedGetSlaveVersion"), link.index("jc_v3_c6_select"))
        self.assertLess(link.index("if (!profile)"), link.index('Serial.printf("[Hosted] RPC ready'))
        self.assertIn("JC_V3_C6_VERSION_REJECTED", link)
        with self.assertRaisesRegex(ValueError, "Hosted RPC schema"):
            firmware.host.adapt_rpc("changed source", "", "")
        cc = shutil.which("gcc") or shutil.which("clang") or shutil.which("g++")
        self.assertIsNotNone(cc, "C11 compiler required")
        program = r"""
#include <assert.h>
#include "jc1060-c6-rpc.inc"
static void start(unsigned version) {
    jc_c6_peer=0;
    assert(!jc_v3_c6_permit(350,0));
    assert(jc_c6_announce(version));
    assert(jc_c6_announce(version));
    assert(jc_v3_c6_permit(350,0) && !jc_v3_c6_permit(350,1));
    assert(!jc_v3_c6_permit(278,0) && !jc_v3_c6_permit(313,0));
}
int main(void) {
    const unsigned common[]={257,258,259,260,270,271,275,276,277,278,279,280,281,282,283,284,285,
        286,287,288,289,290,291,292,293,294,297,298,299,300,301,302,303,304,311,312,313,325,326,
        334,335,338,339,341,342,343,344,345,346,347,348,349,350,351,352,354,355,356,357,358,359,360};
    for(unsigned absent=0;absent<2;++absent) {
        start(absent?0:JC_C6_232);
        assert(jc_v3_c6_select(2,3,2)==1);
        for(unsigned id=0;id<=400;++id) {
            int found=0;
            for(unsigned i=0;i<sizeof(common)/sizeof(*common);++i)
                found |= common[i]==id;
            assert(jc_v3_c6_permit(id,0)==found);
        }
        assert(!jc_v3_c6_permit(350,1));
        assert(jc_c6_announce(JC_C6_232) && jc_v3_c6_permit(313,0));
        assert(!jc_c6_announce(JC_C6_2123) && !jc_v3_c6_permit(313,0));
        start(absent?0:JC_C6_2123);
        assert(jc_v3_c6_select(2,12,3)==2);
        assert(jc_v3_c6_permit(350,1) && jc_v3_c6_permit(269,0) && jc_v3_c6_permit(385,0));
        assert(!jc_v3_c6_permit(266,0) && !jc_v3_c6_permit(272,0) && !jc_v3_c6_permit(274,0));
        assert(!jc_v3_c6_permit(397,0) && !jc_v3_c6_permit(UINT32_MAX,0));
    }
    start(JC_C6_232);
    assert(!jc_v3_c6_select(2,12,3) && !jc_v3_c6_permit(350,0));
    assert(!jc_v3_c6_select(2,3,2));
    start(0);
    assert(!jc_v3_c6_select(2,3,1));
    start(0);
    assert(!jc_v3_c6_select(2,3,258));
    start(JC_C6_2123);
    assert(!jc_c6_announce(0x020c04) && !jc_v3_c6_select(2,12,3));
    jc_c6_peer=0;
    assert(!jc_c6_announce(UINT32_MAX) && !jc_v3_c6_permit(350,0));
}
"""
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-version-") as work:
            exe = Path(work) / ("rpc.exe" if os.name == "nt" else "rpc")
            subprocess.run([cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            f"-I{firmware.host.C6_RPC.parent}", "-", "-o", str(exe)],
                           input=program, text=True, check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_c6_enable_once_before_hosted(self):
        framework = (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf8")
        start = framework.index("bool startJcC6()")
        pulse = framework[start:framework.index("\n}", start) + 2]
        link = framework.split("bool startHostedLink()", 1)[1].split("\n}", 1)[0]
        self.assertLess(link.index("if (!startJcC6())"), link.index("Network.begin()"))
        self.assertLess(link.index("JC_V3_C6_EN_RELEASED"), link.index("hostedInitWiFi()"))
        program = r"""
#include <cassert>
#include <cstdlib>
#include <string>
using gpio_num_t = int;
namespace FastBee::Camera::Boards::Jc1060P470C { constexpr int c6Reset = 54; }
constexpr int GPIO_NUM_54=54, BOARD_SDIO_ESP_HOSTED_RESET=54, CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6=1,
    CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=1, CONFIG_ESP_HOSTED_SDIO_RESET_DELAY_MS=1500,
    CONFIG_ESP_HOSTED_SDIO_SLOT=1, ESP32_BUS_TYPE_INIT=0, GPIO_MODE_INPUT_OUTPUT_OD=7,
    GPIO_PULLUP_ENABLE=1, ESP_OK=0;
struct gpio_config_t { unsigned long long pin_bit_mask; int mode,pull_up_en; };
int fault, reads, writes;
std::string events;
bool perimanPinIsValid(int pin) { assert(pin==54);return fault!=1; }
int perimanGetPinBusType(int pin) { assert(pin==54);return fault==2; }
int gpio_config(gpio_config_t* cfg) {
    assert(cfg->pin_bit_mask==(1ULL<<54) && cfg->mode==7 && cfg->pull_up_en==1);
    events+='C';return fault==4;
}
int gpio_reset_pin(int pin) { assert(pin==54);events+='Z';return fault==10; }
int gpio_get_level(int pin) {
    assert(pin==54);events+='R';++reads;
    return (reads!=2) != (fault==3+reads*2);
}
int gpio_set_level(int pin,int level) {
    assert(pin==54);events+=level?'H':'L';++writes;
    return fault==(writes==1?3:writes==2?6:8);
}
void delay(int ms) { assert(ms==10 || ms==1500);events+=ms==10?'d':'w'; }
""" + pulse + r"""
int main(int argc,char** argv) {
    assert(argc==2);fault=std::atoi(argv[1]);
    assert(startJcC6()==(fault==0));
    const auto first=events;
    assert(!startJcC6() && events==first);
    if(fault==1 || fault==2) assert(events.empty());
    else if(fault==3) assert(events=="HZ");
    else if(fault==4) assert(events=="HCZ");
    else if(fault==5) assert(events=="HCdRHdRZ");
    else if(fault==6) assert(events=="HCdRLHdRZ");
    else assert(events==(fault?"HCdRLdRHdRZ":"HCdRLdRHdRZw"));
}
"""
        cc = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(cc, "C++17 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-c6-") as work:
            exe = Path(work) / ("enable.exe" if os.name == "nt" else "enable")
            subprocess.run([cc, "-x", "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-", "-o", str(exe)], input=program, text=True, check=True, timeout=30)
            for fault in range(11):
                subprocess.run([str(exe), str(fault)], check=True, timeout=5)

    def test_bounded_sdio_rx(self):
        with self.assertRaisesRegex(ValueError, "streaming SDIO"):
            firmware.host.adapt_sdio("unreviewed driver")
        cc = shutil.which("gcc") or shutil.which("clang") or shutil.which("g++")
        self.assertIsNotNone(cc, "C11 compiler required")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-sdio-") as work:
            exe = Path(work) / ("rx.exe" if os.name == "nt" else "rx")
            subprocess.run([cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            f"-I{firmware.host.SDIO_RX.parent}", str(ROOT / "test/unit/cpp/jc_sdio_rx.c"),
                            "-o", str(exe)], check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_local_display_precedes_hosted_and_suppresses_boot_touches(self):
        framework = (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf8")
        init = framework.split("bool FastBeeFramework::initialize()", 1)[1]
        startup = init.index("const bool jcPanelStarted = startJcBootPanel()")
        self.assertLess(init.index("PeripheralManager::getInstance().initialize()"), startup)
        self.assertLess(startup, init.index("if (!startHostedLink())"))
        offline = init.split("if (!startHostedLink())", 1)[1].split("return false;", 1)[0]
        self.assertIn("_jcLocalPanelOnly = screen.running()", offline)
        self.assertIn("holdJcBootPage(false)", offline)
        self.assertNotIn(".start(", offline)
        self.assertEqual(init.count("holdJcBootPage(false)"), 2)
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
        task = runtime.split("void runScreenTask()", 1)[1].split("void screenTask(", 1)[0]
        self.assertLess(task.index("renderer.renderJcBootPage()"), task.index("signalStarted(true"))
        self.assertLess(task.index("holdBootBacklight(true)"), task.index("renderer.renderJcBootPage()"))
        self.assertLess(task.index("JC_V3_BOOT_DARK"), task.index("signalStarted(true"))
        self.assertLess(task.index("waitForJcPanel("), task.index("holdBootBacklight(false)"))
        self.assertIn("!handedOff || (bootDark && !device.display()->holdBootBacklight(false))", task)
        self.assertLess(task.index("waitForJcPanel("), task.index("LocalAudioButton micButton"))
        begin = runtime.index("bool waitForJcPanel(")
        wait = runtime[begin:runtime.index("\n}", begin) + 2]
        program = r"""
#include <atomic>
#include <cassert>
#include <cstdint>
struct RuntimeState {
    std::atomic<bool> holdBootPage{true}, stopRequested{false};
} state;
struct TouchGesture { bool suppressUntilRelease=false; };
struct TouchPoint { bool pressed=false, cancelled=false; };
uint32_t tick=UINT32_MAX-10, polls=0, releaseAt=0;
struct ITouchBackend {
    bool ready() { return true; }
    bool poll(TouchPoint& p) { p.pressed = ++polls != releaseAt; return true; }
};
struct ScreenDevice {
    unsigned calls=0;
    ITouchBackend controller;
    ITouchBackend* touch() { return &controller; }
    ScreenDevice* display() { return this; }
    void service(uint32_t) { ++calls; }
};
uint32_t millis() { return tick; }
struct Console { unsigned warnings=0; void println(const char*) { ++warnings; } } Serial;
constexpr uint32_t TOUCH_POLL_MS=20;
#define pdMS_TO_TICKS(x) (x)
unsigned handoffAfter=2;
void vTaskDelay(unsigned ms) {
    tick += ms;
    if (polls == handoffAfter) state.holdBootPage = false;
}
""" + wait + r"""
int main() {
    ScreenDevice device;
    TouchGesture gesture;
    assert(waitForJcPanel(state, device, gesture));
    assert(gesture.suppressUntilRelease && device.calls == 2 && polls == 2);
    state.holdBootPage=true;
    releaseAt=handoffAfter=3;
    assert(waitForJcPanel(state, device, gesture) && !gesture.suppressUntilRelease);
    state.holdBootPage=state.stopRequested=true;
    assert(!waitForJcPanel(state, device, gesture) && polls==3);
    state.stopRequested=false;
    tick=UINT32_MAX-35;
    assert(!waitForJcPanel(state, device, gesture));
    assert(Serial.warnings==1 && polls==3003);
}
"""
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-boot-") as work:
            exe = Path(work) / "gate.exe"
            subprocess.run(["g++", "-std=c++17", "-x", "c++", "-", "-o", str(exe)],
                           input=program.encode(), check=True, timeout=40)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_v3_usb_uses_guarded_component(self):
        cdc = firmware.p4_hwcdc
        core = Path(os.environ.get("PLATFORMIO_CORE_DIR") or Path.home() / ".platformio")
        sdk = core / "packages/framework-arduinoespressif32/cores/esp32/HWCDC.cpp"
        if not sdk.is_file():
            self.skipTest("Requires the reviewed Arduino P4 component")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-usb-") as td:
            work = Path(td).resolve()
            target = work / cdc.CDC
            target.parent.mkdir(parents=True)
            shutil.copyfile(sdk, target)
            row = dict(file=str(target), command="cc -DARDUINO_USB_MODE=1 -DARDUINO_USB_CDC_ON_BOOT=1")
            with self.assertRaises(ValueError):
                firmware.verify_cdc(work, [row])
            cdc.stage_cdc(work)
            firmware.verify_cdc(work, [row])
            for bad in ([], [row, row], [dict(row, file=str(sdk))], [dict(row, command="cc")]):
                with self.assertRaises(ValueError):
                    firmware.verify_cdc(work, bad)
            with self.assertRaises(ValueError):
                cdc.stage_cdc(work)
            self.assertEqual(firmware.entry.sha(sdk), cdc.CDC_SOURCE)

    def test_v3_usb_boot_and_panel_signals(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf8")
        setup = main.split("Serial.begin(115200);", 1)[1].split("JC_V3_SLOT_READY", 1)[0]
        self.assertIn("#if FASTBEE_HIWONDER_CAMERA_TRIAL || FASTBEE_JC_V3_APP", setup)
        self.assertLess(setup.index("Serial.setDebugOutput(true)"), setup.index("esp_log_set_vprintf"))
        self.assertLess(setup.index("esp_log_set_vprintf"), setup.index("jcSlotReady()"))
        logger = (ROOT / "src/systems/LoggerSystem.cpp").read_text(encoding="utf8")
        guards = logger.split("#if !FASTBEE_HIWONDER_CAMERA_TRIAL && !FASTBEE_JC_V3_APP")
        self.assertEqual(sum("Serial.begin(" in block.split("#endif", 1)[0] for block in guards[1:]), 2)
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
        drawn = runtime.index('Serial.println("JC_V3_PANEL_DRAWN")')
        normal = runtime.index("if (firstRender && !faultFlags && snapshot->cardCount)")
        self.assertLess(drawn, normal)
        self.assertLess(normal, runtime.index('Serial.println("JC_V3_RENDERED")'))
        self.assertIn("now - lastPanelReportMs >= 30000U", runtime)

    def test_v3_physical_table_unchanged(self):
        oem, logical = slot.maps()
        self.assertNotEqual(logical, oem)
        self.assertEqual(layout.decode(logical[:0xc00]), layout.PLAN)
        first = bytearray(b"\x77" * layout.CAPACITY)
        first[layout.TABLE:layout.TABLE + layout.SECTOR] = oem
        current = bytes(first)
        image = b"\x11" * (layout.END - layout.APP)
        self.assertEqual(slot.rehearse(first, current, image),
                         dict(cases=6, physicalTableChanged=False, outsideSlotChanged=False))
        for bad in (image[:-1], image + b"1"):
            with self.assertRaises(ValueError):
                slot.rehearse(first, current, bad)
        first[layout.TABLE + layout.SECTOR - 1] = 0
        with self.assertRaises(ValueError):
            slot.rehearse(first, bytes(first), image)
        with self.assertRaises(ValueError):
            slot.pack(b"\xe9" * 1024, b"\xff" * layout.PLAN["spiffs"][3], "00" * 32)

    def test_oem_loader_memory_map(self):
        def image(iram=0x4ff40000, text=0x48000020, entry=None):
            raw = bytearray(24)
            raw[:2] = bytes((0xe9, 3))
            struct.pack_into("<I", raw, 4, iram + 4 if entry is None else entry)
            for addr, length in ((0x481e0020, 0x20), (iram, 0xffd0), (text, 16)):
                raw.extend(struct.pack("<II", addr, length))
                raw.extend(b"\x11" * length)
            return raw

        self.assertEqual(firmware.SETTINGS["CACHE_L2_CACHE_256KB"], "y")
        self.assertEqual(firmware.SETTINGS["SPIRAM_XIP_FROM_PSRAM"], "y")
        self.assertEqual(firmware.SETTINGS["SPIRAM_MEMTEST"], "y")
        self.assertEqual(slot.boot_layout(image())["entry"], 0x4ff40004)
        for bad in (image(iram=0x4ff20000, entry=0x4ff20504), image(text=0x40000020),
                    image(entry=0x4ff20504), image(entry=0x4ff40003), image(entry=0x4ffab2c0),
                    image(text=0x48000024), image()[:-1]):
            with self.assertRaises(ValueError):
                slot.boot_layout(bad)

    def test_jc_size_flags_are_private_and_unambiguous(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        for flags in (firmware.options(ini), firmware.jc.options(ini, True, True)):
            self.assertFalse(set(flags).intersection(firmware.APP_CODEGEN))
        args = ["-Os", *firmware.APP_CODEGEN]
        firmware.verify_codegen(args)
        for flag in args:
            with self.subTest(missing=flag), self.assertRaises(ValueError):
                firmware.verify_codegen([x for x in args if x != flag])
        for flag in ("-O2", "-mno-save-restore", "-mno-strict-align", "-malign-data=xlen"):
            with self.subTest(conflict=flag), self.assertRaises(ValueError):
                firmware.verify_codegen([*args, flag])

    def test_jc_lto_scope(self):
        for name in ("core/PeripheralManager.cpp", "network/handlers/ProtocolRouteHandler.cpp",
                     "protocols/ModbusManager.cpp"):
            self.assertTrue(firmware.use_lto(ROOT / "src" / name))
        for name in ("src/core/JcGbService.cpp", "src/protocols/VoiceDeviceClient.cpp", "src/main.cpp",
                     "src/screen/ScreenRuntime.cpp", "src/core/test.c", "vendor/src/core/test.cpp"):
            self.assertFalse(firmware.use_lto(ROOT / name))
        self.assertIn("-Werror=lto-type-mismatch", firmware.APP_LTO)

    def test_jc_shared_spills_must_remain_in_iram(self):
        bounds = "4ff40500 A _iram_text_start\n4ff56000 A _iram_text_end\n"
        save = "4ff40500 T __riscv_save_2\n"
        restore = "4ff40520 T __riscv_restore_2\n"
        firmware.verify_spill_helpers(bounds + restore + save)
        for invalid in (save + restore, bounds + save, bounds + restore,
                        bounds + save + restore + "48000020 T __riscv_save_0\n",
                        bounds + save + restore.replace("4ff40520", "4ff56000")):
            with self.subTest(symbols=invalid), self.assertRaises(ValueError):
                firmware.verify_spill_helpers(invalid)

    def test_voice_is_confined_to_the_authenticated_v3_image(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        probe = firmware.jc.options(ini, True, True)
        self.assertIn("-DFASTBEE_ENABLE_VOICE_CHAT=0", probe)
        flags = firmware.options(ini)
        self.assertEqual([flag for flag in flags if "FASTBEE_ENABLE_VOICE_CHAT" in flag],
                         ["-DFASTBEE_ENABLE_VOICE_CHAT=1"])
        self.assertIn("-DFASTBEE_JC_V3_APP=1", flags)
        self.assertIn("-DFASTBEE_JC_V3_GB=1", flags)
        self.assertNotIn("-DFASTBEE_JC_V3_GB=1", probe)
        self.assertNotIn("FASTBEE_VOICE_SERVER_HOST", " ".join(flags))
        with self.assertRaises(ValueError):
            firmware.options(ini.replace("-DFASTBEE_ENABLE_VOICE_CHAT=0", "-DFASTBEE_ENABLE_VOICE_CHAT=1"))

        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-voice-") as td:
            (Path(td) / "ArduinoJson.h").write_text("class JsonDocument;\n", encoding="utf8")
            command = [compiler, "-std=c++17", "-Iinclude", "-I" + td, "-DCONFIG_IDF_TARGET_ESP32P4=1",
                       "-x", "c++", "-fsyntax-only", "-"]
            def check(options, allowed):
                output = subprocess.run([*command, *options], input='#include "core/FeatureFlags.h"\n',
                                        cwd=ROOT, capture_output=True, text=True, timeout=20)
                self.assertEqual(output.returncode == 0, allowed, output.stderr)
            check(flags, True)
            check(probe, True)
            for macro in ("FASTBEE_JC_V3_APP", "FASTBEE_BOARD_JC1060P470C", "FASTBEE_JC_P4_DISPLAY",
                          "FASTBEE_ENABLE_AUDIO", "FASTBEE_ENABLE_SCREEN_UI", "FASTBEE_USE_PSRAM",
                          "FASTBEE_ENABLE_MCP_CONFIG", "FASTBEE_ENABLE_WEB_API", "FASTBEE_ENABLE_AUTH",
                          "FASTBEE_ENABLE_SESSION"):
                with self.subTest(missing=macro):
                    self.assertIn(f"-D{macro}=1", flags)
                    check([f if f != f"-D{macro}=1" else f"-D{macro}=0" for f in flags], False)
            check([f for f in flags if f != "-DBOARD_HAS_PSRAM=1"], False)

    def test_private_profile(self):
        import json
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-profile-") as td:
            config = Path(td)
            for name in ("features.json", "peripherals.json"):
                shutil.copyfile(ROOT / "data/config" / name, config / name)
            firmware.profile(config)
            features = json.loads((config / "features.json").read_bytes())["features"]
            self.assertTrue(all(features[key]["enabled"] for key in ("screenPanel", "audio")))
            self.assertIs(features["voiceChat"]["enabled"], False)
            screen, = json.loads((config / "peripherals.json").read_bytes())["peripherals"]
            self.assertEqual(screen["type"], 56)
            self.assertEqual(screen["params"]["pins"], dict(backlight=23, rst=-1, touchInt=-1,
                                                           touchRst=-1, touchSda=7, touchScl=8))
            with self.assertRaises(ValueError):
                firmware.profile(config)
            shutil.copyfile(ROOT / "data/config/peripherals.json", config / "peripherals.json")
            features = json.loads((ROOT / "data/config/features.json").read_bytes())
            features["features"]["voiceChat"]["enabled"] = True
            (config / "features.json").write_text(json.dumps(features), encoding="utf8")
            with self.assertRaisesRegex(ValueError, "runtime opt-in"):
                firmware.profile(config)
            self.assertEqual(json.loads((config / "features.json").read_bytes()), features)

    def test_v3_managed_touch_bus(self):
        from test.unit.test_io_expander_manager import function

        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-bus-") as td:
            directory = Path(td)
            config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf8")
            fixture = (ROOT / "test/unit/cpp/jc_display_harness.cpp").read_text(encoding="utf8")
            runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf8")
            (directory / "jc_memory.inc").write_text(
                function("size_t screenFramebufferBytes(", runtime) + "\n" +
                function("bool screenMemoryAvailable(", runtime), encoding="utf8")
            setup = function("bool PeripheralManager::setupHardware(")
            pins = setup.index("uint8_t p = config.configuredPinAt(i);")
            start = setup.rindex("for (", 0, pins)
            (directory / "jc_pin_guard.inc").write_text(
                function("for (", setup[start:]), encoding="utf8")
            (directory / "jc_pin_access.inc").write_text(
                function("uint8_t configuredPinCount()", config) + "\n" +
                function("uint8_t configuredPinAt(", config), encoding="utf8")
            (directory / "jc_display.inc").write_text(
                function("struct DisplayConfigParams", config) + ";\n" +
                function("static DisplayConfigParams jc()", fixture), encoding="utf8")
            (directory / "jc_resolve.inc").write_text(
                function("bool jcHardwareBlocked(") + "\n" +
                function("bool PeripheralManager::resolveI2cConfig("), encoding="utf8")
            for enabled in (0, 1):
                with self.subTest(v3=enabled):
                    binary = directory / ("bus.exe" if os.name == "nt" else "bus")
                    subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                    "-DFASTBEE_BOARD_JC1060P470C=1", "-DFASTBEE_JC_P4_DISPLAY=1",
                                    "-DFASTBEE_USE_PSRAM=1", f"-DFASTBEE_JC_V3_APP={enabled}",
                                    "-I" + str(directory),
                                    str(ROOT / "test/unit/cpp/jc_touch_bus.cpp"), "-o", str(binary)],
                                   timeout=90, check=True)
                    subprocess.run([str(binary)], timeout=15, check=True)

    def test_still_lifecycle(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-frame-") as td:
            directory = Path(td)
            names = ("core/FeatureFlags", "core/AudioService", "core/I2CBusManager", "camera/boards/JcOv02c10",
                     "driver/isp", "esp_cache", "esp_cam_ctlr", "esp_cam_ctlr_csi", "esp_heap_caps",
                     "esp_ldo_regulator", "esp_attr")
            for name in names:
                file = directory / (name + ".h")
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_text("#pragma once\n", "ascii")
            binary = directory / ("still.exe" if os.name == "nt" else "still")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            *["-I" + str(p) for p in (directory, ROOT / "include", ROOT / "src",
                                                      ROOT / "vendor/jc1060-ov02c10")],
                            str(ROOT / "test/unit/cpp/jc_still.cpp"), "-o", str(binary)],
                           timeout=90, check=True)
            subprocess.run([str(binary)], timeout=15, check=True)

    def test_sccb(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-sccb-") as td:
            target = Path(td)
            (target / "core").mkdir()
            (target / "core/I2CBusManager.h").write_text("#pragma once\n", "ascii")
            binary = target / ("sccb.exe" if os.name == "nt" else "sccb")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DCONFIG_IDF_TARGET_ESP32P4=1", "-DFASTBEE_BOARD_JC1060P470C=1",
                            "-I" + str(target), "-I" + str(ROOT / "include"),
                            str(ROOT / "test/unit/cpp/jc_ov02c10.cpp"), "-o", str(binary)],
                           timeout=60, check=True)
            subprocess.run([str(binary)], timeout=10, check=True)

    def test_sector_and_fs_budget(self):
        app, fs = 0x580000, 0x170000
        self.assertEqual(layout.fit(app - 1, fs - 256, 256), {"appSectorSlack": 0, "fsSlack": 0})
        for values in ((app + 1, fs), (app, fs, 1), (app, 0), (True, 1), (1, 1, -1), (0, 1)):
            with self.assertRaises(ValueError):
                layout.fit(*values)

    def test_recovery_boundaries(self):
        original = bytearray(b"\x77" * layout.CAPACITY)
        original[0x10000:0x10C00] = layout.table(layout.FACTORY)
        other = bytes(original)
        result = layout.rehearse(original, other)
        self.assertEqual(result["recoveryCases"], 6)
        self.assertEqual(result["protectedBytes"], 0x8FF000)
        for field in ("writeAllowed", "powerLossSafe", "physicalRestore", "ota"):
            self.assertFalse(result[field])
        for bad in (original, other[:-1], other[:-1] + b"x"):
            with self.assertRaises(ValueError):
                layout.rehearse(original, bad)
        dual = bytearray(original)
        dual[0x8000:0x8C00] = layout.table(layout.PLAN)
        with self.assertRaisesRegex(ValueError, "Ambiguous second partition table"):
            layout.rehearse(dual, bytes(dual))
        original[0x10010] ^= 1
        with self.assertRaises(ValueError):
            layout.rehearse(original, bytes(original))
        original[0x10000:0x10C00] = layout.table(layout.PLAN)
        with self.assertRaises(ValueError):
            layout.rehearse(original, bytes(original))
        for start, size in ((0x8000, 0x1000), (0x21000, 0x700000), (0x20000, 0x700001)):
            with self.assertRaises(ValueError):
                layout.table(dict(layout.FACTORY, factory=(0, 0, start, size)))
