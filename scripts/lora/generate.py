"""Create one bounded, synthetic T1 transmit file. Never open a port."""
import argparse
import binascii
import ntpath
from pathlib import Path, PureWindowsPath


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new .bin file, never overwritten")
    parser.add_argument("--node", type=int, required=True)
    parser.add_argument("--batch", type=int, required=True)
    parser.add_argument("--first", type=int, default=0, help="first sequence number")
    parser.add_argument("--count", type=int, default=100, help="1..4096 frames")
    parser.add_argument("--temperature", type=int, default=2350, help="initial hundredths of a degree C")
    parser.add_argument("--step", type=int, default=1, help="change per frame in hundredths")
    args = parser.parse_args()
    if not (1 <= args.node <= 65535 and 1 <= args.batch <= 65535 and 0 <= args.first <= 65535):
        parser.error("node or batch outside 1..65535, or first outside 0..65535")
    if not 1 <= args.count <= 4096:
        parser.error("count outside 1..4096")
    last = args.temperature + (args.count - 1) * args.step
    if not all(-4500 <= t <= 12500 for t in (args.temperature, last)):
        parser.error("temperature ramp outside -4500..12500")
    reserved = (ntpath.isreserved(args.output) if hasattr(ntpath, "isreserved")
                else PureWindowsPath(args.output.name).is_reserved())
    if args.output.suffix.lower() != ".bin" or reserved:
        parser.error("choose an unused .bin file")

    try:
        stream = args.output.open("xb")
    except OSError:
        parser.error("cannot create output file (check name and permissions)")
    try:
        with stream:
            for i in range(args.count):
                seq = (args.first + i) % 65536
                value = args.temperature + args.step * i
                payload = f"T1,{args.node},{args.batch},{seq},{value}".encode("ascii")
                stream.write(payload + b"*%04X\n" % binascii.crc_hqx(payload, 0xffff))
    except OSError:
        args.output.unlink(missing_ok=True)
        parser.error("write failed")
    print(f"generated={args.count}")


if __name__ == "__main__":
    main()
