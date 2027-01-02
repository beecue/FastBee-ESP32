"""Re-read T07, compare the T08 ELF, exercise cold boot, and rehearse R6 recovery offline."""
from pathlib import Path
from hashlib import sha256
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from stage import AJ, HERE, ROOT, T07, SAMPLE, PROJECT, compact, directory, entry, inputs, net, panel
from audit import baseline, settings, symbols
from compare_sdk import header
from preservation import image_info, rehearse, require
from test_preservation import cases
from verify import save_preview
import verify_network as network
from elftools.elf.elffile import ELFFile

SOURCE = "jc1060-20261227-1501"
OLD_REPORT = T07.parent / "audit-20261227T121301690334Z/report.json"


def check_inputs():
    files = [HERE / "audit_t08.py", HERE / "test/web.cjs", net.HERE / "verify_network.py",
             HERE / "test/http.cpp", net.HERE / "test/http.cpp",
             panel.PANEL / "verify.py", ROOT / "test/browser/package-lock.json",
             *(panel.base.HERE / name for name in ("audit.py", "preservation.py", "test_preservation.py")),
             *(entry.HERE / name for name in ("jc1060_layout.py","p4_firmware.py","compare_images.py","compare_sdk.py"))]
    return {**inputs(), **{p.relative_to(ROOT).as_posix(): entry.sha(p) for p in files}}


def wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def check_pixels(data, cfg, index):
    # Flat pages can use very few RGB565 colors. Inspect the actual painted regions.
    require(len(data) == 1024*600*2, "Invalid frame length")
    pixels = memoryview(data).cast("H")
    def rgb(color):
        n = int(color[1:], 16)
        return ((n >> 8) & 0xf800) | ((n >> 5) & 0x7e0) | ((n >> 3) & 31)
    def ink(x, y, w, h, target, background):
        require(target != background and sum(
            pixels[row*1024+col] == target for row in range(y,y+h) for col in range(x,x+w)) >= 8,
            f"Missing glyph or low contrast on page {index} at {x},{y}")
    page = cfg["pages"][index]
    theme = {**cfg["settings"]["palette"], **page.get("palette", {})}
    accent = rgb(theme["accent"])
    for card in page["cards"]:
        colors = {**theme, **card.get("palette", {})}
        rect = card["rect"]
        x, y, w = rect["x"], rect["y"]*528//600, rect["w"]
        base = rgb(colors["card"])
        require(pixels[(y+18)*1024+x+17] == rgb(colors["accent"]), "Card position")
        ink(x+30, y+15, w-44, 24, rgb(colors["text"]), base)
        ink(x+18, y+52, w-36, 24, rgb(colors["accent"]), base)
    for i in range(5):
        start = (i*1024+4)//5
        ink(start+16,552,176,24,accent if i == index else rgb(theme["text"]),rgb(theme["card"]))
    require(all(pixels[528*1024+x] == (accent if x*5//1024 == index else rgb(theme["card"]))
                for x in range(1024)), "Footer indicator mismatch")
    if page.get("pixelArt") and cfg == entry.read(SAMPLE):
        art = int(page["pixelArt"],16)
        for bit in range(256):
            pos = (92+bit//16*18)*1024 + 134+bit%16*18
            require((pixels[pos] == accent) == bool(art & (1 << (255-bit))), "Placeholder icon mismatch")


def http(out, work, env, log):
    # Reuse T07's one-byte request stream. Only FreeRTOS, IDF and display IO are substituted.
    for name in ("esp_http_server.h", "lwip/sockets.h", "core/MemoryBudget.h", "esp_wifi.h",
                 "freertos/FreeRTOS.h", "freertos/semphr.h", "esp_timer.h", "esp_heap_caps.h"):
        (work / name).parent.mkdir(parents=True, exist_ok=True)
        (work / name).touch()
    fixture = (net.HERE / "test/http.cpp").read_text(encoding="utf-8").split("int main()")[0]
    fixture = fixture.replace('assert(!std::strcmp(uri->uri, "/control"))',
                              'assert(!std::strcmp(uri->uri, "/control") || '
                              '!std::strcmp(uri->uri, "/api/screen-panel/config"))')
    (work / "http.inc").write_text(fixture, encoding="utf-8")
    base = (out / "schema.json").read_text(encoding="utf-8")
    (work / "preset.inc").write_text("".join(
        'const char ' + key + '[] = R"JC(' + base + ')JC";\n' for key in ("schemaJson","bootJson")),encoding="utf-8")
    target = work / "jc-http.exe"
    for command in ([shutil.which("g++"), "-std=c++17", "-DJC_NETWORK_STAGE=8", "-O2", "-Wall", "-Wextra",
                     "-Werror", "-I", work, "-I", out, "-I", HERE/"main", "-I", net.HERE/"main", "-I", AJ,
                     HERE/"test/http.cpp", HERE/"main/layout.cpp", "-o", target], [target]):
        subprocess.run(command, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=90, check=True)


def exercise(out, dest):
    binary = out / "jc-layout.exe"
    template = out / "schema.json"
    boot = out / "boot.json"
    require(template.read_bytes() == compact(SAMPLE), "Different JC sample")
    original = entry.read(template)

    def message(rev, cfg):
        return wire(dict(expectedRevision=rev, config=cfg))

    def change(op):
        cfg = json.loads(wire(original))
        op(cfg)
        return message(1, cfg)

    invalid = {
        "revision":message(0, original),
        "unknown":change(lambda v: v.update(extra=1)),
        "shape":change(lambda v: v["pages"].pop()),
        "cardLimit":change(lambda v: v["pages"][0]["cards"].append({})),
        "rotation":change(lambda v: v["pages"][1].update(rotation=90)),
        "geometry":change(lambda v: v["pages"][1].update(logicalHeight=480)),
        "overlap":change(lambda v: v["pages"][0]["cards"][1]["rect"].update(x=8)),
        "outOfBounds":change(lambda v: v["pages"][0]["cards"][1]["rect"].update(w=1024)),
        "negative":change(lambda v: v["pages"][0]["cards"][1]["rect"].update(y=-1)),
        "badId":change(lambda v: v["pages"][0]["cards"][1].update(id="home-time")),
        "badTarget":change(lambda v: v["pages"][0]["cards"][3].update(pageId="jc-home")),
        "wrongBinding":change(lambda v: v["pages"][1]["cards"][1].update(sourceRef="unknown")),
        "unsafeAction":change(lambda v: v["pages"][4]["cards"][1].update(systemActionId="restart")),
        "control":change(lambda v: v["pages"][3]["cards"][1].update(controlRef="unknown")),
        "display":change(lambda v: v.update(displayRef="other")),
        "badPalette":change(lambda v: v["pages"][2].update(palette={"accent":"#gggggg"})),
        "restart":change(lambda v: v["settings"].update(allowSystemRestart=True)),
        "home":change(lambda v: v["settings"].update(homePageId="other")),
        "idle":change(lambda v: v["settings"].update(idleSleepSeconds=-1)),
        "brightness":change(lambda v: v["settings"].update(brightnessPercent=0)),
        "confirmation":change(lambda v: v["settings"].update(controlConfirmIdleSeconds=601)),
        "longTitle":change(lambda v: v["pages"][0].update(title="好"*22)),
        "nul":change(lambda v: v["pages"][1].update(title="x\0y")),
        "truncated":message(1, original)[:-2],
        "trailing":message(1, original)+b'{}',
        "duplicate":b'{"expectedRevision":1,'+message(1,original)[1:],
        "oversized":b"x"*12400,
        "nested":b"["*25+b"]"*25
    }
    next_layout = json.loads(wire(original))
    next_layout["settings"].update(brightnessPercent=52, homePageId="jc-monitor", idleSleepSeconds=90)
    next_layout["pages"][4]["cards"][0]["actionValue"] = 52
    next_layout["pages"][0]["palette"] = {"accent":"#2874FF"}
    next_layout["pages"][1]["cards"][0]["title"] = "信号强度"
    next_layout["pages"][0]["cards"][0]["rect"]["x"] += 8

    with tempfile.TemporaryDirectory(dir=ROOT/"tmp", prefix="fastbee-jd-check-") as temp:
        work = Path(temp)
        env = {**os.environ, "TMP":temp, "TEMP":temp, "TMPDIR":temp}
        with (dest / "host.log").open("xb") as log:
            def run(preset, lines=(), draw=False, fail=False):
                cmd = [binary,template,preset] + (["render"] if draw else [])
                proc = subprocess.run(cmd, cwd=work, input=b"".join(s+b"\n" for s in lines),
                                      stdout=subprocess.PIPE, stderr=log, timeout=40)
                require(proc.returncode == (2 if fail else 0), "Unexpected cold admission result")
                return [json.loads(row) for row in proc.stdout.splitlines()]
            actual = run(boot, draw=True)
            require(actual[0]["config"] == entry.read(boot) and actual[0]["revision"] == 1, "Cold boot failed")
            previews = {}
            for i,p in enumerate(original["pages"]):
                data = (work / f"page{i}.rgb565").read_bytes()
                check_pixels(data, actual[0]["config"], i)
                log.write(("PASS pixels " + p["id"] + " byteset=" + str(len(set(data))) + "\n").encode())
                previews[p["id"]] = sha256(data).hexdigest()
                save_preview(data, dest / (p["id"] + ".png"))
            require(len(set(previews.values())) == 5, "Duplicate screen rasters")
            replies = run(template, [*invalid.values(),message(1,next_layout),message(2,next_layout),
                                     message(1,original),message(2,original)])
            require(len(replies) == len(invalid)+5, "Missing response")
            for i,name in enumerate(invalid,1):
                got = replies[i]
                require(got["status"] == (409 if name == "revision" else 422) and
                        got["config"] == original and got["revision"] == 1, "Admission: " + name)
                log.write(("PASS unchanged " + name + "\n").encode())
            for result,code,revision,cfg in zip(replies[-4:],(200,200,409,200),(2,2,2,3),
                                                 (next_layout,next_layout,next_layout,original)):
                require(result["status"] == code and result["revision"] == revision and
                        not result["persisted"] and result["config"] == cfg, "Atomic update mismatch")
            restored = work / "export.json"
            restored.write_bytes(wire(replies[-4]["config"]))
            cold = run(restored, draw=True)[0]
            require(cold["config"] == next_layout and cold["revision"] == 1 and
                    run(template)[0]["config"] == original, "Session leaked or exported layout did not load")
            restored.write_bytes(restored.read_bytes()[:-2])
            run(restored, fail=True)
            log.write(b"PASS update, readback, no-op, conflict, restore, five pages, navigation, tap, cold export, corrupt boot\n")
            log.flush()
            http(out,work,env,log)
            subprocess.run([shutil.which("node"), HERE/"test/web.cjs", out], cwd=dest, env=env, stdout=log,
                           stderr=subprocess.STDOUT, timeout=100, check=True)
    return dict(rejected=list(invalid), coldReload="PASS", volatile="PASS", navigation="PASS",
                http="PASS", chromium=[1024,320], simulated=True, rasterSha256=previews)


def storage_sizes(elf):
    sizes = {}
    with elf.open("rb") as stream:
        binary = ELFFile(stream)
        if binary.has_dwarf_info():
            for unit in binary.get_dwarf_info().iter_CUs():
                name = unit.get_top_DIE().attributes.get("DW_AT_name")
                if not name or not name.value.endswith(b"service.cpp"):
                    continue
                for die in unit.iter_DIEs():
                    if die.tag != "DW_TAG_structure_type":
                        continue
                    key = die.attributes.get("DW_AT_name")
                    n = die.attributes.get("DW_AT_byte_size")
                    if key and n and key.value in (b"Scene",b"Record",b"Store",b"Workspace"):
                        sizes[key.value.decode()] = n.value
    return sizes


def inspect(out, blob, elf, staged):
    linked = symbols(elf)
    obj = {"BoardProfile","entry","display","touch","network","management","telemetry","layout","render","service"}
    app = set().union(*(symbols(out / (x+".cpp.obj"), True) for x in obj))
    mandatory = network.REQUIRED | network.MQTT | {"esp_wifi_sta_get_rssi"}
    require(not (mandatory - (app & linked.keys())), "Missing T07 functions " + str(mandatory-(app & linked.keys())))
    require(linked["esp_app_desc"] == struct.unpack_from("<I",blob,24)[0] and "app_main" in linked and
            {"u8g2_font_wqy12_t_gb2312","u8g2_DrawGlyphX2","rpc_wifi_set_storage","ensure_slave_bus_ready",
             "rpc_wifi_sta_get_rssi"}
            <= linked.keys(), "Application, glyph or C6 symbols missing")
    for key in ("Design5Store7prepare", "Design6render", "Design8readback", "Design4save"):
        require(any(key in s for s in linked), "Missing " + key)
    forbidden = ("nvs_flash_", "nvs_commit", "nvs_set_", "nvs_erase_", "esp_partition_write", "esp_partition_erase",
                 "esp_vfs_spiffs_register","esp_vfs_littlefs_register","esp_vfs_fat_", "esp_hosted_host_init",
                 "esp_ota_", "esp_hosted_slave_ota", "transport_gpio_reset", "hold_slave_reset_gpio",
                 "release_slave_reset_gpio","initArduino")
    bad = {s for s in app | linked.keys() if s.startswith(forbidden)} - {"esp_ota_get_running_partition"}
    require(not bad, "Unexpected storage path " + str(bad))
    require(not any(s.startswith(("esp_flash_write","spi_flash_write","esp_flash_erase","spi_flash_erase",
                                  "esp_rom_spiflash_", "esp_efuse_", "esp_restart","esp_wifi_restore",
                                  "esp_hosted_cp_gpio")) for s in app), "Unsafe app dependency")
    commands = entry.read(out/"compile_commands.json")
    compiled = set()
    for row in commands:
        command = row["command"].replace("\\","/")
        if "CMakeFiles/__idf_main.dir/" in command and row["file"].endswith(".cpp"):
            require({"-DJC_STAGE=5","-DJC_NETWORK_STAGE=8","-DFASTBEE_BOARD_JC1060P470C=1",
                     "-DFASTBEE_ENABLE_CAMERA=0","-DFASTBEE_ENABLE_AUDIO=0"} <= set(command.split()), "Stage flags")
            compiled.add(Path(row["file"]).stem)
    require(compiled == obj, "Compilation inventory changed")
    for name in ("schema.json","boot.json","index.html","app.js"):
        asset = out/name
        require(staged["main/"+name] == entry.sha(asset) and asset.read_bytes()+b"\0" in blob, "Missing " + name)
    return dict(imports=sorted(app), objects=sorted(obj), sdkOta=sorted(s for s in linked if s.startswith("esp_ota_")),
                layoutBytes=storage_sizes(elf))


def audit(run):
    entry.require_lock()
    entry.check_python()
    out = directory(run)/"T08"
    dest = directory(run)/("audit-"+entry.stamp())
    dest.mkdir()
    print("Evidence",dest.relative_to(ROOT),flush=True)
    before = check_inputs()
    entry.save(dest/"inputs.json",before)
    receipt = entry.read(out/"build.json")
    require(receipt["stage"]=="T08" and receipt["project"]==PROJECT and not receipt["c6Modified"] and
            not receipt["release"] and not receipt["written"], "Wrong target")
    entry.validate_inputs(inputs(), entry.read(out/"inputs.json"))
    staged = entry.read(out/"staged.json")
    require(entry.digest(staged)==receipt["staged"] and entry.digest(inputs())==receipt["inputs"], "Build drift")
    entry.verify_files(out,receipt["files"])
    old = entry.read(T07/"build.json")
    prior = entry.read(T07/"staged.json")
    require(entry.sha(OLD_REPORT)=="af3aee6516ac5d32a2cb13b82156fd9892893bb406dea5a58e275345da135a7c" and
            receipt["t07"]==old["inputs"] and receipt["dsi"]==old["dsi"], "Wrong T07 receipt")
    for k,value in prior.items():
        if k.startswith("components/") or k in ("main/t03_check.inc","partitions.csv","main/telemetry.cpp",
                "main/gesture.h","main/geometry.h","main/policy.h","src/core/BoardProfile.cpp"):
            require(staged[k] == value, "T07 drift: " + k)
    sdk, original = [header(p/"sdkconfig.h") for p in (out,T07)]
    changes = {k:sdk.get(k) for k in set(original)|set(sdk) if sdk.get(k)!=original.get(k)}
    require(set(changes)=={"CONFIG_ESP_MAIN_TASK_STACK_SIZE"} and
            sdk["CONFIG_ESP_MAIN_TASK_STACK_SIZE"]=="12288", "SDK drift: "+str(changes))
    app = (out/(PROJECT+".bin")).read_bytes()
    elf = out/(PROJECT+".elf")
    digest = entry.sha(elf)
    table = (out/"partition-table.bin").read_bytes()
    require((T07/"partition-table.bin").read_bytes()==table, "Table changed")
    settings(out/"sdkconfig.h",image_info(app,digest,"T08"))
    details = inspect(out,app,elf,staged)
    hardware = baseline(SOURCE)
    identity = entry.read(directory(SOURCE)/"ram/result.json")
    result = rehearse(*hardware,table,app,digest,"T08")
    old_data = entry.read(OLD_REPORT)["stages"]["T07"]
    require(result["rollbackSha256"]==old_data["rollbackSha256"] and result["factoryEfuseHeader"]==[0,199] and
            result["appEfuseHeader"]==dict(minFull=0,maxFull=199), "Different R6 recovery")
    with (dest/"T08.log").open("x",encoding="utf8") as log:
        test=unittest.TextTestRunner(stream=log,verbosity=2).run(cases(*hardware,table,app,digest,identity,"T08"))
    require(test.wasSuccessful() and test.testsRun>=15 and not test.skipped,"Image tests failed")
    print("ELF, T07 comparison and R6 rehearsal passed",flush=True)
    checks = exercise(out,dest)
    entry.validate_inputs(before,check_inputs())
    entry.verify_files(out,receipt["files"])
    entry.require_lock()
    entry.save(dest/"report.json",dict(**result, **details, tests=test.testsRun, checks=checks, t07=old_data["resources"],
        resources=network.sections(elf,len(app)), tableSha256=entry.sha(out/"partition-table.bin"),
        inputs=receipt["inputs"],staged=receipt["staged"], auditInputs=entry.digest(before), baseline=SOURCE,
        sdkChanges=changes, stage="T08", c6Modified=False, persisted=False, storage="PSRAM", host="PASS"))
    print("T08 offline audit passed",len(app),result["eraseEndExclusive"])


if __name__ == "__main__":
    audit(sys.argv[1])
