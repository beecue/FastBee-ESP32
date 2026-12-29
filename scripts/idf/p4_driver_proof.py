"""Record selected loadable definitions from temporary P4 ELFs before cleanup."""
import re


SELECTED = re.compile(
    r"^(?:app_main|_Z5setupv|_Z4loopv|esp_hosted_init|esp_lcd_new_dsi_bus|"
    r"esp_lcd_new_panel_io_dbi|esp_lcd_new_panel_dpi|esp_video_init|esp_h264_enc_hw_new|"
    r"fastbee_camera_link_probe|gc2145_detect)$|"
    r"JcDisplayBackend|kJcNewPanelInit|Gt911TouchBackend|csiProbe|endpointProbe|"
    r"CameraDriverI|CsiSourceI|gc2145_detect"
)


def definition(symbol, section, loads):
    kind = symbol["st_info"]["type"]
    flags = section["sh_flags"]
    if kind not in ("STT_FUNC", "STT_OBJECT") or section["sh_type"] != "SHT_PROGBITS":
        return None
    start, size = symbol["st_value"], symbol["st_size"]
    end = start + size
    if not size or not flags & 2 or (kind == "STT_FUNC" and not flags & 4):
        return None
    if not section["sh_addr"] <= start < end <= section["sh_addr"] + section["sh_size"]:
        return None
    for index, (address, length, permissions) in enumerate(loads):
        if address <= start < end <= address + length and (kind != "STT_FUNC" or permissions & 1):
            return dict(name=symbol.name, address=start, size=size, section=section.name,
                        kind=kind, segment=index)
    return None


def witness(elf):
    from elftools.elf.elffile import ELFFile

    with elf.open("rb") as stream:
        image = ELFFile(stream)
        if (image.elfclass != 32 or not image.little_endian or image["e_type"] != "ET_EXEC"
                or image["e_machine"] != "EM_RISCV"):
            raise ValueError("Expected a 32-bit little-endian RISC-V executable")
        loads = [(p["p_vaddr"], p["p_filesz"], p["p_flags"])
                 for p in image.iter_segments() if p["p_type"] == "PT_LOAD"]
        symbols = []
        for sym in image.get_section_by_name(".symtab").iter_symbols():
            index = sym["st_shndx"]
            if isinstance(index, int) and SELECTED.search(sym.name):
                row = definition(sym, image.get_section(index), loads)
                if row:
                    symbols.append(row)
        return dict(machine=image["e_machine"], loads=loads, symbols=symbols)
