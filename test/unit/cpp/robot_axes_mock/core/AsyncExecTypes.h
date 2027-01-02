#pragma once
class RecursiveMutexGuard {
public:
    RecursiveMutexGuard(bool ready, int) : locked_(ready) {}
    bool isLocked() const { return locked_; }
private:
    bool locked_;
};
