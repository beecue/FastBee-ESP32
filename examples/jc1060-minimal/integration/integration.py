"""Isolated JC screen integration. Source snapshot + production ELF, never an installation image."""
from pathlib import Path
from types import SimpleNamespace
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT/"scripts/idf"))
import entry
import probe_jc1060 as jc

LIB = ROOT/".pio/libdeps/esp32s3-F16R8"
PATCH = HERE/"jc-panel.patch"
SAMPLE = ROOT/"docs/examples/pending/jc1060p470c/screen-layout.json"
CHANGED = {"include/core/ScreenPanelManager.h","src/core/ScreenPanelManager.cpp","src/screen/ScreenRuntime.cpp"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def layout(run):
    require(re.fullmatch(r"jc1060-\d{8}-\d{4}",run), "Fresh JC evidence name required")
    return entry.local(ROOT/"tmp"/("fastbee-jc-"+run[7:])), entry.local(ROOT/"artifacts"/run)


def sources(base):
    return {name + "/" + rel: sha for name in ("src","include") for rel,sha in entry.tree(base/name).items()}


def prepare(run):
    source, dest = layout(run)
    dest.mkdir()
    source.mkdir()
    before = sources(ROOT)
    for name in ("src","include"):
        shutil.copytree(ROOT/name,source/name)
    entry.validate_inputs(before,sources(source))
    entry.validate_inputs(before,sources(ROOT))
    entry.save(dest/"base.json",before)
    subprocess.run(["git","apply","--ignore-space-change","--directory="+source.relative_to(ROOT).as_posix(),
                    PATCH],cwd=ROOT,check=True)
    after = sources(source)
    require(set(after)==set(before) and {k for k in before if before[k]!=after[k]}==CHANGED,"Patch scope")
    entry.save(dest/"source.json",after)
    entry.save(dest/"snapshot.json",dict(base=entry.digest(before),source=entry.digest(after),
               patch=entry.sha(PATCH),changed=sorted(CHANGED),sample=entry.sha(SAMPLE)))
    print("Frozen FastBee sources",len(after),entry.digest(after))


def verify(source, dest):
    stamp = entry.read(dest/"snapshot.json")
    entry.validate_inputs(entry.read(dest/"source.json"),sources(source))
    require(stamp["source"]==entry.digest(sources(source)) and stamp["patch"]==entry.sha(PATCH)
            and stamp["sample"]==entry.sha(SAMPLE),"Snapshot changed")
    return stamp


def link(run):
    # Same production probe as --revision 302 --display --single --snapshot, plus
    # symbol checks while the temporary ELF still exists. No flash or BIN target.
    from elftools.elf.elffile import ELFFile
    entry.require_lock()
    entry.check_python()
    source,dest = layout(run)
    out = dest/("link-"+entry.stamp())
    out.mkdir()
    baseline = verify(source,dest)
    tools = entry.find_tools("esp32p4")
    flags = jc.options((ROOT/"platformio.ini").read_text(encoding="utf-8-sig"), True, False)
    args = SimpleNamespace(revision=302, display=True, audio=False, compare=False, objects_only=False)
    before = jc.inputs(source,LIB)
    before["integration"] = entry.sha(HERE/"integration.py")
    entry.save(out/"inputs.json",before)
    print("Link JC full FastBee",out.relative_to(ROOT),entry.digest(before),flush=True)
    with tempfile.TemporaryDirectory(dir=ROOT/"tmp",prefix="fastbee-jc-") as tmp:
        work = Path(tmp)
        report = jc.link(work,tools,source,LIB,args,flags)
        with (work/"build"/jc.ELF).open("rb") as f:
            elf = ELFFile(f)
            names = {s.name for s in elf.get_section_by_name(".symtab").iter_symbols()
                     if s.name and isinstance(s["st_shndx"],int)}
        expected = ("ScreenPanelRouteHandler", "handleSaveConfig", "handleGetConfig", "jcDisplayBound",
                    "writeEnvelope", "copyConfig", "saveConfig", "getActiveSnapshot", "reportRenderedRevision",
                    "ScreenRuntime", "StripeRenderer", "createJcDisplayBackend", "Gt911TouchBackend",
                    "requireDeveloperMode", "RuntimeFeatureManager", "esp_lcd_new_dsi_bus")
        proof = {k:sorted(n for n in names if k in n)[:3] for k in expected}
        entry.save(out/"symbols.json",proof)
        missing = [k for k,v in proof.items() if not v]
        require(not missing,"Missing linked functions "+str(missing))
        for f in ("sdkconfig","sdkconfig.defaults","build/compile_commands.json","dependencies.lock"):
            shutil.copyfile(work/f, out/Path(f).name)
    current=jc.inputs(source,LIB)
    current["integration"]=entry.sha(HERE/"integration.py")
    entry.validate_inputs(before,current)
    verify(source,dest)
    entry.require_lock()
    entry.save(out/"receipt.json",dict(**report,inputs=entry.digest(before),snapshot=baseline,buildFlags=flags,
               environment=jc.ENVIRONMENT,profile=jc.PROFILE,revision=302,temporaryElfOnly=True,
               display=True, audio=False, camera=False, release=False,written=False,c6Modified=False,
               hardware="NOT_RUN",factoryStorageAllowed=False,partitionLayout="SDK_LINK_ONLY",
               physicalPersistence="NOT_RUN"))
    print("JC full FastBee linked",report["elfSha256"])


if __name__ == "__main__":
    {"freeze":prepare, "link":link}[sys.argv[1]](sys.argv[2])
