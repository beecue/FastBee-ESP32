"""Pin the EP1 TX guard to private copies of Arduino 3.3.8 for selected P4 builds."""
import hashlib
from pathlib import Path
import subprocess

import entry


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


CDC = Path("components/framework-arduinoespressif32/cores/esp32/HWCDC.cpp")
CDC_SOURCE = "b1f7e7a8718a8f31ab61d0a0f9226abfc879d90dff3d46c8c7cce1013b0eaee4"
CDC_PATCH = Path(__file__).resolve().parents[2] / "patches/hiwonder-p4c5-hwcdc.patch"
CDC_PATCHED = "07c8e99af66f3b817b91673aeb4ff87bd163d485e92291a639c769d3e6b7126b"


def stage_cdc(work):
    # Operate on a private staged component only. No installed SDK edits.
    root = entry.ROOT.resolve()
    directory = (work / "components/framework-arduinoespressif32").resolve()
    target = (work / CDC).resolve(strict=True)
    require(directory.is_relative_to(root / "tmp") and target == directory / "cores/esp32/HWCDC.cpp"
            and target.stat().st_nlink == 1 and entry.sha(target) == CDC_SOURCE, "Unexpected HWCDC source")
    patch = CDC_PATCH.read_bytes().replace(b"\r\n", b"\n")
    require(hashlib.sha256(patch).hexdigest() ==
            "cbfc0180de6aa374699cb6d6cde97acba27b6a4e86ce82cd90de0a170f027c5c", "Unreviewed HWCDC patch")
    checkout = Path(subprocess.check_output(["git", "rev-parse", "--show-toplevel"],
                                            cwd=root, text=True).strip()).resolve()
    prefix = directory.relative_to(checkout).as_posix()
    subprocess.run(["git", "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn",
                    "--directory=" + prefix, "-"], cwd=checkout, input=patch, check=True)
    require(entry.sha(target) == CDC_PATCHED, "HWCDC patch mismatch: " + entry.sha(target))
