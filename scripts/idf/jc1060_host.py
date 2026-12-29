"""Use the pinned, RAM-only C6 transport from the board example in a full Arduino project."""
import importlib.util
from pathlib import Path
import shutil

import entry

ADAPTER = entry.ROOT / "examples/jc1060-minimal/network/hosted.py"
REPLACE = ("sdio_drv.c", "esp_hosted_api.c", "rpc_wrap.c", "transport_drv.c")
EXCLUDE = ("port_esp_hosted_host_init.c", "esp_hosted_ota_api.c")
HAL = "bf60aa7206837c97021bf1ed28e984a057add130f23b339cee78acf1f400d18c"
WIFI = "959578ae0c0a554e649c5eea104a42b37214c6ebd73dcffc914ac4e601c02662"


def stage(work):
    spec = importlib.util.spec_from_file_location("jc_host", ADAPTER)
    hosted = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hosted)
    folder = work / "jc_host"
    for source, dest in hosted.files(entry).items():
        if dest.parts[1] == "esp_hosted":
            path = entry.local(folder.joinpath(*dest.parts[2:]))
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, path)
    hosted.adapt(folder)
    # Keep component-manager dependencies, include paths and original registry sources intact.
    # Replace only the four reviewed C files and omit auto-start and slave updater from this target.
    cmake = work / "CMakeLists.txt"
    with cmake.open("a", encoding="utf8") as out:
        out.write("\nset(jc_target __idf_espressif__esp_hosted)\n")
        out.write("get_target_property(jc_sources ${jc_target} SOURCES)\n")
        for name in EXCLUDE + REPLACE:
            out.write('list(FILTER jc_sources EXCLUDE REGEX "(^|/)' + name.replace(".", "[.]") + '$")\n')
        out.write('set_property(TARGET ${jc_target} PROPERTY SOURCES "${jc_sources}")\n')
        for name in REPLACE:
            source, = folder.rglob(name)
            out.write('target_sources(${jc_target} PRIVATE "' + source.as_posix() + '")\n')
    component = work / "components/framework-arduinoespressif32"
    hal = component / "cores/esp32/esp32-hal-hosted.c"
    wifi = component / "libraries/WiFi/src/WiFiGeneric.cpp"
    if entry.sha(hal) != HAL or entry.sha(wifi) != WIFI:
        raise ValueError("Review Arduino host and RAM-only WiFi paths")
    source = hal.read_text(encoding="utf8")
    # A failed version check must not leave the initialized flag latched. Block
    # additional attempts until reboot rather than reinitializing an unknown peer.
    source = hosted.substitute(source, "static bool hostedInit() {", """static bool hostedInit() {
  static bool rejected = false;
  if (rejected) return false;""")
    source = hosted.substitute(source, "    hosted_initialized = true;", "    rejected = true;")
    source = hosted.substitute(source, "    hostedHasUpdate();", """    if (esp_hosted_get_coprocessor_fwversion(&slave_version_struct) != ESP_OK) return false;
    unsigned minor = slave_version_struct.minor1, patch = slave_version_struct.patch1;
    if (slave_version_struct.major1 != 2 || !((minor == 3 && patch == 2) || (minor == 12 && patch == 3)))
      return false;
    hosted_initialized = true;
    rejected = false;""")
    hal.write_text(source, encoding="utf8")
    return {p.relative_to(work).as_posix(): entry.sha(p) for p in [hal, wifi, *entry.files(folder)]}


def verify(work, database):
    paths = [Path(row["file"]).resolve() for row in database]
    for name in EXCLUDE + REPLACE:
        found = [p for p in paths if p.name == name]
        if name in EXCLUDE:
            if found:
                raise ValueError("Unwanted host unit " + name)
        elif len(found) != 1 or work / "jc_host" not in found[0].parents:
            raise ValueError("Incorrect SDIO unit " + name)
