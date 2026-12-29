"""Read-only full flash backup with a bounded serial receive window.

Some USB UART drivers lose bytes with esptool's 64-frame read window. This
uses the same stub read command with a single 1 KiB frame in flight and checks
both the streamed MD5 and a fresh flash MD5 before creating the backup file.
It never erases or writes device flash and refuses to replace local backups.
"""
import argparse
import contextlib
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--esptool-dir", required=True)
    parser.add_argument("--port", required=True)
    parser.add_argument("--expected-mac-sha256", required=True,
                        help="SHA-256 of the six independently verified MAC bytes")
    parser.add_argument("--chip", choices=["ESP32", "ESP32-S3", "ESP32-C3", "ESP32-C6"], required=True)
    parser.add_argument("--size", type=int, required=True)
    parser.add_argument("--baud", type=int, default=460800)
    parser.add_argument("--stay-in-bootloader", action="store_true",
                        help="After a verified backup, do not boot the app before a same-board deployment")
    parser.add_argument("--length", type=int, default=0, help="Optional short read for transport diagnostics")
    parser.add_argument("--offset", type=lambda value: int(value, 0), default=0,
                        help="Start address for a bounded partition snapshot")
    parser.add_argument("output")
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-fA-F]{64}", args.expected_mac_sha256):
        raise ValueError("Invalid expected MAC digest")
    destination = Path(args.output).resolve()
    if destination.exists():
        raise ValueError("Backup destination already exists")
    if args.size not in (4194304, 8388608, 16777216):
        raise ValueError("Unsupported expected flash size")
    length = args.length or args.size
    if not 0 < length <= args.size or not 0 <= args.offset <= args.size - length:
        raise ValueError("Invalid read length")
    sys.path.insert(0, str(Path(__file__).resolve().parent / "idf"))
    from entry import require_lock
    require_lock()
    sys.path.insert(0, str(Path(args.esptool_dir).resolve()))
    from esptool import cmds

    with open(os.devnull, "w") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
        esp = cmds.detect_chip(port=args.port, connect_attempts=2)
    reset = False
    try:
        if esp.CHIP_NAME != args.chip:
            raise ValueError("Connected chip does not match deployment target")
        mac = bytes(esp.read_mac())
        if len(mac) != 6 or hashlib.sha256(mac).hexdigest() != args.expected_mac_sha256.lower():
            raise ValueError("Connected device identity mismatch")
        reset = True
        if esp.secure_download_mode or esp.get_secure_boot_enabled() or esp.get_flash_encryption_enabled():
            raise ValueError("Protected Flash")
        esp = esp.run_stub()
        # The 4.x stub attaches flash itself. esptool 5.x exposes attach_flash.
        if hasattr(cmds, "attach_flash"):
            cmds.attach_flash(esp)
        if cmds.detect_flash_size(esp) != f"{args.size >> 20}MB":
            raise ValueError("Detected flash capacity differs from expected size")
        esp.flash_set_parameters(args.size)
        esp.change_baud(args.baud)
        block = 1024
        command = esp.ESP_CMDS["READ_FLASH"] if hasattr(esp, "ESP_CMDS") else esp.ESP_READ_FLASH
        esp.check_command("read flash", command,
                          struct.pack("<IIII", args.offset, length, block, 1))
        content = bytearray()
        started = time.monotonic()
        while len(content) < length:
            esp._port.timeout = 5
            packet = esp.read()
            expected = min(block, length - len(content))
            if len(packet) != expected:
                raise ValueError("Short or oversized flash frame; backup discarded")
            content.extend(packet)
            esp.write(struct.pack("<I", len(content)))
            if len(content) % (1024 * 1024) == 0 or len(content) == length:
                print(f"{args.port}: {len(content)}/{length} verified-frame bytes received", flush=True)
        digest = esp.read()
        if len(digest) != 16 or hashlib.md5(content).digest() != digest:
            raise ValueError("Streamed flash MD5 mismatch; backup discarded")
        expected_md5 = esp.flash_md5sum(args.offset, length)
        if expected_md5.lower() != hashlib.md5(content).hexdigest():
            raise ValueError("Independent flash MD5 mismatch; backup discarded")
        destination.parent.mkdir(parents=True, exist_ok=True)
        with destination.open("xb") as output:
            output.write(content)
        if destination.read_bytes() != content:
            raise ValueError("Backup file readback mismatch")
        reset = not args.stay_in_bootloader
        print(f"Verified backup: {destination}")
        print(f"Bytes: {len(content)}; SHA256: {hashlib.sha256(content).hexdigest()}")
        print(f"Elapsed seconds: {time.monotonic() - started:.1f}")
    finally:
        try:
            if reset:
                esp.hard_reset()
        finally:
            esp._port.close()


if __name__ == "__main__":
    main()
