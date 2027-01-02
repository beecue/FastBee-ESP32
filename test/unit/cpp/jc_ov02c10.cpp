// Only the board profile and identity reader are production code.
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
using String = std::string;
namespace FastBee {
enum class ResourceConsumerRole { Sensor };
enum Fault { Ok, Acquire, Claim, Lock, Lost, Missing, High, Low, End, Request, Short, Negative, Over };
static Fault fault;
static int mismatch, transfers, starts, pending, address, suffix = 0x03;
static bool held, owned, failRelease, deferred;
struct TwoWire {
    void beginTransmission(int addr) {
        assert(addr == address && held && owned && !pending);
        ++starts;
    }
    size_t write(int value) {
        assert(pending < 2 && value == (!pending ? 0x30 : 0x0A + transfers));
        if ((!pending && fault == High) || (pending && fault == Low)) return 0;
        ++pending;
        return 1;
    }
    int endTransmission(bool stop) {
        assert(stop == (pending != 2));
        pending = 0;
        return fault == End;
    }
    int requestFrom(int addr, int n) {
        assert(addr == address && n == 1 && !pending && held && fault != High && fault != Low);
        return fault != Request;
    }
    int available() { return fault != Short; }
    int read() {
        const int identity[] = {0x56, 0x02, suffix};
        assert(transfers < 3);
        const int i = transfers++;
        return fault == Negative ? -1 : fault == Over ? 256 : i == mismatch ? 0 : identity[i];
    }
};
struct I2CBusLock {
    explicit I2CBusLock(int ms) { assert(ms == 50 && !held); held = fault != Lock; }
    bool locked() const { return held; }
    ~I2CBusLock() { held = false; }
};
struct I2CBusManager {
    static I2CBusManager& instance() { static I2CBusManager bus; return bus; }
    bool acquire(void*, int sda, int scl, int hz, String&, ResourceConsumerRole role, const char* id) {
        assert(!held && !owned && sda == 7 && scl == 8 && hz == 100000);
        assert(role == ResourceConsumerRole::Sensor && !strcmp(id, "board:ov02c10"));
        return owned = fault != Acquire;
    }
    bool claimAddress(void*, int a, String&) { assert(owned && a == address); return fault != Claim; }
    bool ownsAddress(void*, int a) { assert(owned && held && a == address); return fault != Lost; }
    TwoWire* wire(void*) { static TwoWire wire; return fault == Missing ? nullptr : &wire; }
    bool release(void*, int ms) {
        assert(owned && !held && ms == 50);
        owned = failRelease;
        return !owned;
    }
    void deferRelease(void*) { assert(owned); deferred = true; owned = false; }
};
}
#include "camera/boards/JcOv02c10.h"
int main() {
    using namespace FastBee;
    using Reader = Camera::Boards::JcOv02c10Identity;
    using R = Reader::Result;
    Reader reader;
    for (int invalid : {0, 0x18, 0x20, 0x21, 0x5D, 0x6C, 0xFF})
        assert(reader.check(invalid) == R::UnsupportedAddress && !owned && !starts);
    for (int sid : {0x36, 0x10}) {
        address = sid;
        for (int f = Ok; f <= Over; ++f) {
            fault = static_cast<Fault>(f);
            mismatch = -1;
            transfers = starts = 0;
            assert(reader.check(sid) == (fault == Ok ? R::Match : fault <= Missing ? R::Busy : R::Transfer));
            assert(starts == (fault == Ok ? 3 : fault <= Missing ? 0 : 1));
            assert(!owned && !held && !pending && !deferred);
        }
        fault = Ok;
        for (mismatch = 0; mismatch < 3; ++mismatch) {
            transfers = starts = 0;
            assert(reader.check(sid) == R::Mismatch && transfers == mismatch + 1 && !owned);
        }
        for (suffix = 0; suffix <= 255; ++suffix) {
            transfers = starts = 0;
            const bool match = suffix == 0x03 || suffix == 0x43;
            assert(reader.check(sid, true) == (match ? R::Match : R::Mismatch));
            assert(reader.chipId() == (0x560200U | unsigned(suffix)));
            assert(owned == match && reader.stop() && !owned);
        }
        suffix = 0x03;
        transfers = starts = 0;
        assert(reader.check(sid, true) == R::Match && owned && !held);
        assert(reader.check(sid) == R::Cleanup && reader.stop() && !owned);
        failRelease = true;
        transfers = starts = 0;
        assert(reader.check(sid) == R::Cleanup && owned);
        assert(reader.check(sid) == R::Cleanup && starts == 3 && !reader.stop());
        failRelease = false;
        assert(reader.stop() && !owned);
    }
    {
        Reader failed;
        failRelease = true;
        transfers = starts = 0;
        assert(failed.check(address) == R::Cleanup);
    }
    assert(deferred && !owned && !held);
}
