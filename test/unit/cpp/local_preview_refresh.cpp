#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "check failed at line %d\n", __LINE__); std::exit(1); } } while (0)

constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
constexpr size_t MiB = 1024 * 1024;
static int64_t nowMs = 10000;
static size_t freeBytes = 16 * MiB, largest = 8 * MiB;
static unsigned calls, live;
static bool failAllocation;
static void (*duringAllocation)();

int64_t esp_timer_get_time() { return nowMs * 1000; }
size_t heap_caps_get_free_size(int) { return freeBytes; }
size_t heap_caps_get_largest_free_block(int) { return largest; }
void* heap_caps_malloc(size_t n, int caps) {
    CHECK(n == 153600 && caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    CHECK(live == 0);
    ++calls;
    if (duringAllocation) duringAllocation();
    if (failAllocation) return nullptr;
    void* p = std::malloc(n);
    CHECK(p);
    ++live;
    return p;
}
void heap_caps_free(void* p) {
    CHECK(p && live == 1);
    --live;
    std::free(p);
}

#include "camera/LocalPreview.h"

using FastBee::Camera::localPreview;
static uint8_t pixels[640 * 480 * 2];

static void offer(uint8_t tag) {
    pixels[2564] = tag;
    pixels[2565] = uint8_t(~tag);
    localPreview().offer(pixels, sizeof(pixels));
}

static void slowPoll() {
    auto& p = localPreview();
    CHECK(!p.request());
    unsigned received = 0;
    for (unsigned round = 0; round < 6; ++round) {
        // 10 Hz capture and one HTTP poll per 1.6 s. The first pending
        // sample is 1.5 s old at the poll, but the lease is still live.
        for (unsigned i = 1; i <= 15; ++i) {
            nowMs += 100;
            offer(uint8_t(16 * round + i));
        }
        nowMs += 100;
        CHECK(p.wanted() && live == 1);
        auto f = p.request();
        if (f) {
            CHECK(f.get()[642] == 16 * round + 11);
            ++received;
        }
    }
    // The optional frozen r8 reference discards a stale frame every round.
    CHECK(calls == (received ? 1u : 6u));
    std::printf("%u/6\n", received);
}

static void cadence() {
    auto& p = localPreview();
    offer(1);
    CHECK(!calls && !p.request());
    p.offer(pixels, sizeof(pixels) - 1);
    p.offer(nullptr, sizeof(pixels));
    CHECK(!calls);
    offer(2);
    nowMs += 499;
    offer(3);
    auto f = p.request();
    CHECK(f && f.get()[642] == 2);
    f.reset();
    nowMs += 1;
    offer(4);
    nowMs += 500;
    offer(5);
    CHECK(calls == 1 && live == 1);
    f = p.request();
    CHECK(f && f.get()[642] == 5 && f.get()[643] == uint8_t(~5));
}

static void loan() {
    auto& p = localPreview();
    CHECK(!p.request());
    offer(6);
    auto f = p.request();
    auto sender = f;
    CHECK(sender && sender.get()[642] == 6);
    f.reset();
    nowMs += 1200;
    offer(7);
    CHECK(!p.request() && calls == 1 && sender.get()[642] == 6);
    p.clear();
    CHECK(!p.wanted() && !p.request());
    offer(8);
    CHECK(!p.request() && calls == 1 && sender.get()[642] == 6);
    sender.reset();
    CHECK(!live);
    offer(9);
    f = p.request();
    CHECK(f && f.get()[642] == 9 && calls == 2);
}

static void expiry() {
    auto& p = localPreview();
    CHECK(!p.request());
    offer(10);
    nowMs += 1100;
    CHECK(p.request());
    offer(11);
    nowMs += 1101;
    CHECK(!p.request() && !live);
    offer(12);
    nowMs += 2000;
    offer(13);
    nowMs += 500;
    CHECK(!p.wanted() && !live && !p.request());
    offer(14);
    CHECK(p.request());
}

static void pressure() {
    auto& p = localPreview();
    CHECK(!p.request());
    freeBytes = 9 * MiB - 1;
    offer(15);
    CHECK(p.limited() && !calls);
    freeBytes = 9 * MiB;
    largest = 5 * MiB - 1;
    nowMs += 1000;
    offer(16);
    CHECK(p.limited() && !calls && !p.request());
    largest = 5 * MiB;
    failAllocation = true;
    nowMs += 1000;
    offer(17);
    CHECK(p.limited() && calls == 1 && !live);
    failAllocation = false;
    nowMs += 999;
    offer(18);
    CHECK(p.limited() && calls == 1 && !live);
    nowMs += 1;
    offer(19);
    CHECK(!p.limited() && calls == 2 && p.request());
}

static void epoch() {
    auto& p = localPreview();
    CHECK(!p.request());
    duringAllocation = [] {
        localPreview().clear();
        CHECK(!localPreview().request());
    };
    offer(20);
    CHECK(!live && !p.request());
    failAllocation = true;
    offer(20);
    CHECK(!live && !p.request() && !p.limited());
    failAllocation = false;
    duringAllocation = nullptr;
    offer(21);
    auto f = p.request();
    CHECK(f && f.get()[642] == 21);
}

static void recycle() {
    auto& p = localPreview();
    CHECK(!p.request());
    offer(30);
    auto first = p.request();
    CHECK(first && first.get()[642] == 30);
    auto reader = first;
    first.reset();
    nowMs += 500;
    offer(31);
    CHECK(!p.request() && reader.get()[642] == 30);
    reader.reset();
    CHECK(live == 1 && !p.request());
    offer(32);
    auto next = p.request();
    CHECK(calls == 1 && next && next.get()[642] == 32);
    next.reset();
    nowMs += 500;
    largest = 5 * MiB - 1;
    offer(33);
    CHECK(p.limited() && !live && calls == 1 && !p.request());
    largest = 5 * MiB;
    nowMs += 1000;
    offer(34);
    auto late = p.request();
    CHECK(late && !p.limited() && calls == 2);
    nowMs += 2500;
    CHECK(!p.request());
    late.reset();
    CHECK(!live);
    offer(35);
    CHECK(p.request() && calls == 3);
    nowMs += 2500;
    CHECK(!p.wanted() && !live);
}

static void slowReader() {
    auto& p = localPreview();
    CHECK(!p.request());
    offer(40);
    auto reader = p.request();
    CHECK(reader && reader.get()[642] == 40);
    nowMs += 1200;
    reader.reset();
    // A new poll beats the next capture. No stale pixels or second allocation.
    CHECK(live == 1 && !p.request() && live == 1);
    failAllocation = true;
    offer(41);
    auto fresh = p.request();
    CHECK(fresh && fresh.get()[642] == 41 && calls == 1 && !p.limited());
    fresh.reset();
    nowMs += 2500;
    CHECK(!p.request() && !live);
    offer(42);
    CHECK(calls == 2 && p.limited() && !p.request());
}

static void leaseBackoff() {
    auto& p = localPreview();
    CHECK(!p.request());
    failAllocation = true;
    offer(50);
    CHECK(p.limited() && calls == 1);
    nowMs += 2500;
    CHECK(!p.wanted() && !p.request() && !p.limited());
    // A failure late in this lease must still block the next lease.
    nowMs += 2400;
    offer(51);
    CHECK(calls == 2 && p.limited());
    nowMs += 100;
    CHECK(!p.request() && p.limited());
    failAllocation = false;
    nowMs += 899;
    p.clear();
    CHECK(!p.wanted() && !p.request() && p.limited());
    offer(52);
    CHECK(!p.request() && p.limited() && calls == 2);
    nowMs += 1;
    offer(53);
    auto frame = p.request();
    CHECK(frame && frame.get()[642] == 53 && calls == 3 && !p.limited());
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    if (!std::strcmp(argv[1], "slow")) slowPoll();
    else if (!std::strcmp(argv[1], "cadence")) cadence();
    else if (!std::strcmp(argv[1], "loan")) loan();
    else if (!std::strcmp(argv[1], "expiry")) expiry();
    else if (!std::strcmp(argv[1], "pressure")) pressure();
    else if (!std::strcmp(argv[1], "epoch")) epoch();
    else if (!std::strcmp(argv[1], "recycle")) recycle();
    else if (!std::strcmp(argv[1], "slow-reader")) slowReader();
    else if (!std::strcmp(argv[1], "lease-backoff")) leaseBackoff();
    else return 2;
    localPreview().clear();
    CHECK(!live);
}
