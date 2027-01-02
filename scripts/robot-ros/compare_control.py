"""Recheck archived F4R2 control builds and compare their static costs in CLI order."""
import argparse
import json
from pathlib import Path
import runpy

IMAGE = runpy.run_path(str(Path(__file__).with_name("control_image.py")))
ROS = runpy.run_path(str(Path(__file__).with_name("integration.py")))
TARGET = "esp32s3-F4R2-ros"
FIELDS = ("appBytes", "staticDramBytes", "iramBytes", "noinitBytes", "webGzipBytes")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def inspect(folder, elf, manifest):
    receipt = read(folder / "control.json")
    actual = IMAGE["inspect_image"](folder, TARGET)
    mode = actual["controlMode"]
    actual.update(IMAGE["static_memory"](elf))
    actual["webGzipBytes"] = IMAGE["inspect_web"](folder / "www", TARGET, mode)
    if any(receipt.get(key) != value for key, value in actual.items()):
        raise ValueError("control receipt does not match archived evidence")
    sdk = read(manifest)
    groups = ["scalar", "odometry"]
    if mode != "compact":
        groups.extend(("motion", "sensors"))
    if mode == "vehicle":
        groups.append("scan")
    plan = ROS["profile"]("serial" if mode == "vehicle-serial" else "udp", groups, control=TARGET)
    if (IMAGE["digest"](manifest) != actual["microRosSha256"] or sdk["profile"] != plan
            or not ROS["identity"](plan).items() <= sdk.items() or not sdk["tools"].get("compiler")
            or not sdk["tools"].get("idf")):
        raise ValueError("SDK evidence mismatch")
    return actual, sdk["tools"]


def compare(builds):
    if not 2 <= len(builds) <= 4:
        raise ValueError("supply two to four archived builds")
    results = []
    deltas = []
    for build in builds:
        row, tools = inspect(*build)
        if any(other["controlMode"] == row["controlMode"] for other in results):
            raise ValueError("duplicate control mode")
        if results:
            if tools != first_tools:
                raise ValueError("different SDK toolchains")
            previous = results[-1]
            deltas.append({"from": previous["controlMode"], "to": row["controlMode"],
                           **{key: row[key] - previous[key] for key in FIELDS}})
        else:
            first_tools = tools
        results.append(row)
    return {"environment": TARGET, "sdkTools": first_tools, "builds": results, "deltas": deltas,
            "runtimeHeap": "NOT_RUN", "hardware": "NOT_RUN", "releaseApproved": False}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", nargs=3, type=Path, action="append", required=True,
                        metavar=("DIST_FOLDER", "APP_ELF", "SDK_MANIFEST"))
    print(json.dumps(compare(parser.parse_args().build), indent=2))
