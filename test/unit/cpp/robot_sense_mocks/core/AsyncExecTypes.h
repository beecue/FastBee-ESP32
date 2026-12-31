#pragma once
struct MutexGuard {
    bool available;
    MutexGuard(bool enabled, int = 0) : available(enabled) {}
    bool isLocked() const { return available; }
};
using RecursiveMutexGuard = MutexGuard;
