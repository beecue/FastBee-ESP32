"""Inspect the P4 code generated for FastBee's internal DRAM atomic operations."""
import argparse
import os
from pathlib import Path
import re
import subprocess

import entry

SOURCE = r"""
#include <atomic>
#include <cstdint>
#ifndef __riscv_atomic
#error "P4 probe requires the A extension"
#endif
using Word = std::atomic<uint32_t>;
static_assert(sizeof(Word) == 4 && alignof(Word) >= 4 && Word::is_always_lock_free);
extern "C" {
bool retiring(std::atomic<bool>& b) { return b.load(std::memory_order_acquire); }
void retire(std::atomic<bool>& b) { b.store(true, std::memory_order_release); }
void resetFlag(std::atomic<bool>& b) { b.store(false, std::memory_order_relaxed); }
uint32_t readWord(Word& w) { return w.load(std::memory_order_acquire); }
void clearWord(Word& w) { w.store(0, std::memory_order_release); }
bool claim(Word& w, uint32_t& expected, uint32_t next) {
    return w.compare_exchange_strong(expected, next, std::memory_order_acq_rel);
}
bool advance(Word& w, uint32_t& expected, uint32_t next) {
    return w.compare_exchange_weak(expected, next, std::memory_order_acquire,
                                   std::memory_order_relaxed);
}
void releaseWord(Word& w) { w.fetch_sub(1, std::memory_order_release); }
}
"""


def check(assembly):
    # Reject library helpers, calls and tail calls even if the required
    # instructions also happen to occur in some other routine.
    for name, instructions in {
        "retiring": ("lbu",), "retire": ("sb",), "resetFlag": ("sb",), "readWord": ("lw",),
        "clearWord": ("amoswap.w|sw",), "claim": ("lr.w", "sc.w"),
        "advance": ("lr.w", "sc.w"), "releaseWord": ("amoadd.w",)
    }.items():
        match = re.search(rf"(?ms)^{name}:\s*(.*?)^\s*\.size\s+{name}\s*,", assembly)
        if not match or re.search(r"__atomic|__sync|(?m:^\s*(?:call|tail|jalr?)\s)", match[1]):
            raise ValueError("Unreviewed atomic helper in " + name)
        for choice in instructions:
            if not any(re.search(rf"(?m)^\s*{re.escape(op)}(?:\.\w+)?\s", match[1])
                       for op in choice.split("|")):
                raise ValueError("Missing " + choice + " in " + name)


def verify(tools, flags, env=None, optimization="-Og"):
    compiler = tools["compiler_bin"] / ("riscv32-esp-elf-g++" + (".exe" if os.name == "nt" else ""))
    result = subprocess.run([compiler, "@" + str(flags.resolve()), "-std=gnu++2b", optimization,
                             "-x", "c++", "-S", "-o", "-", "-"], text=True, input=SOURCE,
                            stdout=subprocess.PIPE, env=env, check=True, timeout=90)
    print(result.stdout, flush=True)
    check(result.stdout)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("flags", type=Path)
    args = parser.parse_args()
    entry.require_lock()
    entry.check_python()
    verify(entry.find_tools("esp32p4"), args.flags)
