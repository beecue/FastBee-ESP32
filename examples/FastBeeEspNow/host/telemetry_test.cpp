// Standalone C++17 test, outside Arduino's compiled sketch sources.
#include "../Telemetry.h"
#include <cassert>

int main() {
    using namespace Telemetry;
    Receiver r;
    assert(!r.poll.valid(false));
    r.poll.challenge[1] = 5;
    assert(r.poll.valid(false) && !r.poll.valid(true));
    r.waiting = true;
    r.sent = UINT32_MAX - 3;
    Frame f = r.poll;
    f.kind = 1;
    f.seconds = 42;
    assert(!r.accept(f, r.sent + Deadline));
    f.challenge[0] = 6;
    assert(!r.accept(f, 1));
    f.challenge[0] = 0;
    f.magic[2] = 2;
    assert(!r.accept(f, 1));
    f.magic[2] = 1;
    assert(r.accept(f, 1));
    assert(!r.accept(f, 2));
    assert(!r.expired(3 * Period));
    assert(r.expired(1 + 3 * Period));
    assert(!r.expired(2 + 3 * Period));
    r.waiting = true;
    r.sent = 40000;
    ++r.poll.challenge[1];
    assert(!r.accept(f, r.sent));
    f.challenge[1] = r.poll.challenge[1];
    f.seconds = 0; // a genuine first second is valid
    assert(r.accept(f, r.sent));
}
