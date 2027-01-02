#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace Jc::Design {
constexpr size_t maxJson = 12 * 1024, maxPost = maxJson + 64;
constexpr int widthPx = 1024, heightPx = 600, content = 528, pageCount = 5, cardCount = 20;
constexpr int top(int y) { return y * content / heightPx; }
struct Box {
    int x, y, w, h;
    bool contains(int a, int b) const {
        return a >= x && a < x+w && b >= top(y) && b < top(y+h);
    }
    bool overlaps(const Box& r) const {
        return x < r.x+r.w && x+w > r.x && y < r.y+r.h && y+h > r.y;
    }
};
struct Colors { uint16_t background, card, text, accent; };
enum class Kind { Clock, Weather, Network, Link, Signal, Trend, Memory, Uptime, Brightness, Sleep, Confirm };
struct Card {
    char title[65];
    Box rect;
    Colors colors;
    Kind kind;
    int destination;
};
struct Page {
    char title[65];
    Colors colors;
    unsigned pattern;
    uint16_t art[16];
    int first, count;
};
struct Scene {
    unsigned revision, brightness, sleep, confirm;
    int home;
    Page pages[pageCount];
    Card cards[cardCount];
    int target(int page, int x, int y) const {
        if (page < 0 || page >= pageCount || x < 0 || x >= widthPx || y < 0 || y >= heightPx) return -1;
        if (y >= content) return x * pageCount / widthPx;
        auto& p = pages[page];
        for (int i = p.first; i < p.first+p.count; ++i)
            if (cards[i].kind == Kind::Link && cards[i].rect.contains(x, y)) return cards[i].destination;
        return -1;
    }
};

struct Record { Scene scene; size_t length; char json[maxPost + 1]; };
enum class Result { Ok, Conflict, Invalid, Full };
struct Store {
    Record records[2];
    unsigned active = 0;
    const Record& read() const { return records[active]; }
    // Single HTTP owner. Readers copy the scene under the same lock as commit().
    Result prepare(const char* schema, const char* input, size_t n, bool boot);
    void commit() { active ^= 1U; }
};

struct Tap {
    unsigned last = 0, activity = 0;
    int finger = -1, target = -1;
    bool blocked = false, asleep = false;
    void cancel() { blocked = true; finger = target = -1; }
    bool idle(unsigned now, unsigned seconds) {
        if (finger >= 0 && now - last >= 250) cancel();
        if (!asleep && seconds && now - activity >= seconds * 1000U) {
            cancel();
            asleep = true;
            return true;
        }
        return false;
    }
    int sample(unsigned now, unsigned count, int id, int hit) {
        if (finger >= 0 && now - last >= 250) cancel();
        last = now;
        if (!count) {
            const int dest = blocked || asleep ? -1 : target;
            blocked = false;
            finger = target = -1;
            return dest;
        }
        if (asleep) {
            asleep = false;
            activity = now;
            cancel();
            return -1;
        }
        if (blocked || count != 1 || id < 0 || id > 4 || hit < 0 ||
            (finger >= 0 && (finger != id || target != hit))) {
            cancel();
            return -1;
        }
        activity = now;
        finger = id;
        target = hit;
        return -1;
    }
};
struct Values {
    unsigned uptime = 0, dram = 0;
    bool online = false;
    int samples[10]{};
    unsigned count = 0;
    void signal(int dbm) {
        if (dbm < -127 || dbm >= 0) { count = 0; return; }
        if (count == 10) { std::memmove(samples, samples+1, 9*sizeof(int)); --count; }
        samples[count++] = dbm;
    }
};
void render(uint16_t* pixels, const Scene& scene, int page, const Values& values);
}  // namespace Jc::Design
