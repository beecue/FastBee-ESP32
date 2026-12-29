"""Consume the actual shared editor export. Never synthesize browser evidence."""
from integration import HERE, ROOT, SAMPLE, LIB, layout, verify, entry, require
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0,str(ROOT))
from test.unit.test_screen_renderer_raster import U8G2_FILES, renderer_toolchain, save_rgb_png

CPP = ROOT/"test/unit/cpp"
DEPS = ROOT/"test/helpers/ScreenPanelNativeDependencies.h"
U8 = LIB/"U8g2/src/clib"
AJ = LIB/"ArduinoJson/src"
BROWSER = ("jc-drag-config.json","jc-drag-readback.json","screen-panel-layout.json")


def read(path):
    return path.read_text(encoding="utf-8")


def replace(text, a, b):
    require(text.count(a)==1, "Check test adapter: "+a[:48])
    return text.replace(a,b)


def fixtures(source,work):
    def write(name,data):
        (work/name).write_bytes(data.encode())
    fixture = read(CPP/"screen_jc_layout_harness.cpp").split("static void checkPage(")[0]
    fixture = replace(fixture, '#include "core/ScreenPanelManager.cpp"',
                      '#define heap_caps_get_largest_free_block(caps) ESP.getFreeHeap()\n'
                      '#include "core/ScreenPanelManager.cpp"\n#undef heap_caps_get_largest_free_block')
    write("manager.inc",fixture)
    # Fail only the mock transport. All drawing, stripe caching and error handling stay production code.
    raster = read(CPP/"screen_jc_raster.inc")
    raster = replace(raster, "unsigned rows = 0;", "unsigned rows = 0, failAt = 600;")
    raster = replace(raster, "std::copy_n(rgb, count,", "if (y == failAt) return false;\n        std::copy_n(rgb, count,")
    write("screen_jc_raster.inc",raster)
    write("U8g2lib.h","#pragma once\n#include <u8g2.h>\n")
    deps = read(DEPS)
    for key, result in [("stop(String*)","++stops; runtimeRunning=false; return true;"),
                        ("requestRefresh()","++refreshes;"),
                        ("sleeping() const","return false;"),
                        ("allocatedBytes() const","return 0;"), ("getLastError(String&) const","return;")]:
        prefix = "ScreenRuntime::"+key+" {\n    "
        deps = replace(deps,prefix+"unexpectedPanelRuntimeDependency();",prefix+result)
    deps = replace(deps, "ScreenRuntime::running() const {\n#ifdef FASTBEE_TEST_OFFLINE_PANEL\n    return false;",
                   "ScreenRuntime::running() const {\n#ifdef FASTBEE_TEST_OFFLINE_PANEL\n    return runtimeRunning;")
    deps = replace(deps,"PeripheralManager::getInstance() {\n    unexpectedPanelRuntimeDependency();",
                   "PeripheralManager::getInstance() {\n    static PeripheralManager manager; return manager;")
    a=deps.index("inline bool PeripheralManager::getPeripheralSnapshot(")
    b=deps.index("inline bool SystemRebooter::isScheduled()",a)
    deps=deps[:a]+"""
#include "core/SensorConfigEpoch.h"
inline PeripheralConfig makeDisplay() {
    PeripheralConfig c;
    c.id="left"; c.enabled=true; c.type=PeripheralType::SCREEN_DISPLAY;
    initializeDisplayDefaults(c);
    auto& d=c.params.display;
    strcpy(d.backend,"dsi"); strcpy(d.driver,"jd9165"); strcpy(d.touchBackend,"gt911");
    d.width=1024; d.height=600; d.rst=5; d.backlight=23; d.bufferLines=16;
    d.touchSda=7; d.touchScl=8; d.i2cFrequency=100000;
    return c;
}
inline bool PeripheralManager::getPeripheralSnapshot(const String& id,PeripheralConfig& c,uint32_t*) const {
    c=makeDisplay();
    c.id=id;
    if (advanceDuringLookup) {
        advanceDuringLookup=false;
        FastBee::SensorConfigEpoch::advance();
    }
    if(id=="disabled" || (id=="left" && !leftEnabled)) c.enabled=false;
    else if(id=="wrongid") c.id="left";
    else if(id=="wrongpins") c.params.display.rst=0;
    else if(id=="wrongtouch") c.params.display.touchScl=9;
    else if(id=="wrongmodel") strcpy(c.params.display.driver,"st7789");
    else if(id=="wrongtype") c.type=PeripheralType::GPIO_DIGITAL_INPUT;
    else if(id=="extra") c.pinCount=1;
    else if(id!="left" && id!="right") return false;
    return true;
}
"""+deps[b:]
    write(DEPS.name,deps)
    route=read(source/"src/network/handlers/ScreenPanelRouteHandler.cpp")
    write("routes.inc",route[route.index("void ScreenPanelRouteHandler::handleGetConfig("):
                            route.index("void ScreenPanelRouteHandler::handleChoices(")])
    runtime=read(source/"src/screen/ScreenRuntime.cpp")
    write("tap.inc",runtime[runtime.index("void handleTap("):runtime.index("void changePage(")])
    guard=read(source/"src/core/ScreenPanelManager.cpp")
    a=guard.index("bool jcPanelStorageAvailable()")
    write("storage.inc",guard[a:guard.index("}  // namespace",a)])
    return entry.tree(work)


def check(browser):
    current, log, download = [entry.read(entry.local(browser/name)) for name in BROWSER]
    original = entry.read(SAMPLE)
    require(log["environment"]=="Chromium loopback mock" and log["assets"] in ("source","gzip")
            and log["physicalConfirmed"] is False and log["media"]==[] and type(log["revision"]) is int
            and log["revision"]>=2 and download["storageVersion"]==1 and log["revision"]==download["revision"]
            and log["writes"]==["POST /api/screen-panel/config"]*2
            and log["config"]==download["config"]==current,"Use an actual completed WEB-PANEL-JC download")
    require(current["displayRef"] is None and current["schemaVersion"]==1 and len(current["pages"])==5
            and sum(len(p["cards"]) for p in current["pages"])==20,"Unexpected WEB-PANEL-JC sample")
    # Compare the rest of both parsed documents, without constructing any handoff file.
    for config, rect in ((original, (16,352,320,232)), (current, (48,376,256,184))):
        home = config["pages"][0]
        card = home["cards"][2]
        require(home["id"]=="jc-home" and card["id"]=="home-network" and card["sourceRef"]=="system.network"
                and card.pop("rect")==dict(zip("xywh",rect)), "Unexpected browser drag")
    require(entry.digest(original)==entry.digest(current), "Unexpected non-geometry edit in WEB-PANEL-JC")
    return {k:entry.sha(browser/k) for k in BROWSER}


def inputs(browser):
    compiler, _ = renderer_toolchain()
    require(compiler, "Native replay requires g++")
    return dict(browser=check(browser) if browser else {}, script=entry.sha(HERE/"replay.py"),
                integration=entry.sha(HERE/"integration.py"), compiler=entry.sha(Path(compiler)),
                sample=entry.sha(SAMPLE),
                harness=entry.tree(HERE/"test"), dependencies=entry.sha(DEPS), mocks=entry.digest(entry.tree(ROOT/"test/mocks")),
                rendererTest=entry.sha(ROOT/"test/unit/test_screen_renderer_raster.py"),
                fixture=entry.sha(CPP/"screen_jc_layout_harness.cpp"),raster=entry.sha(CPP/"screen_jc_raster.inc"),
                u8g2=entry.digest(entry.tree(U8)),json=entry.digest(entry.tree(AJ)))


def replay(run, path=None):
    entry.require_lock()
    source, dest=layout(run)
    baseline=verify(source,dest)
    browser=entry.local(Path(path).resolve()) if path else None
    out=dest/("replay-"+entry.stamp())
    out.mkdir()
    before=inputs(browser)
    entry.save(out/"inputs.json",before)
    print("JC integration",out.relative_to(ROOT),"browser present",bool(browser))
    compiler, _ = renderer_toolchain()
    env = dict(os.environ)
    env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH","")
    frames = {}
    with tempfile.TemporaryDirectory(dir=ROOT/"tmp",prefix="fastbee-jc-host-") as temp:
        work=Path(temp)
        generated=fixtures(source,work)
        entry.save(out/"fixtures.json",generated)
        with (out/"native.log").open("xb") as log:
            def run_cmd(cmd):
                print("Running",cmd[0],*cmd[1:2],flush=True)
                subprocess.run(cmd,cwd=work,env=env,check=True,stdout=log,stderr=subprocess.STDOUT,timeout=180)
            key=entry.digest(dict(source=baseline,fixtures=generated,inputs={**before,"browser":{}}))
            cache=dest/("host-"+key+".exe")
            if cache.exists():
                require(entry.sha(cache)==entry.read(cache.with_suffix(".json"))["sha256"],"Changed test binary")
            else:
                binary=work/"panel.exe"
                run_cmd([compiler,"-std=c++17","-DUNIT_TEST","-DCONFIG_IDF_TARGET_ESP32P4=1",
                         "-DARDUINOJSON_ENABLE_STD_STRING=1","-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                         "-ffunction-sections","-fdata-sections","-Wl,--gc-sections","-O2","-DFASTBEE_TEST_JC_RASTER",
                         "-DU8G2_USE_LARGE_FONTS",*[f"-I{p}" for p in (work,ROOT/"test/mocks",ROOT/"test/helpers",
                             source/"include",source/"src",AJ,U8,CPP)],HERE/"test/replay.cpp",
                         *[U8/name for name in U8G2_FILES],"-o",binary])
                shutil.copyfile(binary,cache)
                entry.save(cache.with_suffix(".json"),dict(sha256=entry.sha(cache)))
            shutil.copyfile(SAMPLE,work/"layout.json")
            require(entry.sha(work/"layout.json")==before["sample"],"Sample changed while staging")
            if browser:
                shutil.copyfile(browser/BROWSER[0],work/BROWSER[0])
                require(entry.sha(work/BROWSER[0])==before["browser"][BROWSER[0]],"Export changed while staging")
            # Separate processes, so no active layout or manager state survives a cold restart.
            modes = ("corrupt","save","boot","interrupted","backup","newer")
            for mode in modes:
                run_cmd([cache,mode,"download" if browser else "sample"])
            for name in ("get.json","envelope.json","cold-get.json","previous.json","geometry.json"):
                shutil.copyfile(work/name,out/name)
            stored, saved, cold = (entry.read(out/name) for name in ("envelope.json","get.json","cold-get.json"))
            require(stored["storageVersion"]==1 and stored["revision"]==saved["revision"]==cold["revision"]==3
                    and stored["config"]==saved["config"]==cold["config"],"Save / boot mismatch")
            for page in entry.read(SAMPLE)["pages"]:
                rgb=work/(page["id"]+".rgb")
                require(rgb.stat().st_size==1024*600*3,"Incomplete raster")
                frames[page["id"]]=entry.sha(rgb)
                save_rgb_png(out/(page["id"]+".png"),1024,600,rgb.read_bytes())
            require(len(set(frames.values()))==5,"Expected five distinct pages")
            if browser:
                old = (work/"before.rgb").read_bytes()
                new = (work/"jc-home.rgb").read_bytes()
                require(len(old)==len(new),"Incomplete original raster")
                # The old left margin is no longer covered by the moved card.
                require(any(old[i:i+48]!=new[i:i+48] for i in ((y*1024+24)*3 for y in range(350,460))),
                        "The previous card footprint did not change")
                save_rgb_png(out/"before.png",1024,600,old)
    entry.validate_inputs(before,inputs(browser))
    verify(source,dest)
    entry.require_lock()
    entry.save(out/"receipt.json",dict(inputs=entry.digest(before),snapshot=baseline,checks="PASS",
            browser=before["browser"],host=entry.sha(cache),corruptRejected=True,storage="simulated LittleFS",
            source="WEB-PANEL-JC" if browser else "unmodified sample", modes=modes, rgbSha256=frames,
            browserRevision=entry.read(browser/BROWSER[1])["revision"] if browser else None,
            artifacts=entry.tree(out), nativeRevision=3, nativeRoutes="mock transport, auth and developer flags",
            replay="PASS" if browser else "NOT_RUN",physicalPersistence="NOT_RUN",hardware="NOT_RUN",
            written=False,c6Modified=False))
    print("Passed",out.relative_to(ROOT))


if __name__=="__main__":
    replay(*sys.argv[1:])
