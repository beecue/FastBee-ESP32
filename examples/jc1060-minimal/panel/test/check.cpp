// Exercise the exact chart and gesture headers compiled into the two IDF apps.
#include "gesture.h"
#include <cassert>
#include <cstdio>
#include <fstream>

using namespace Jc;

static Point native(Point p, unsigned r) {
    switch (r) {
        case 1: return {width-1-p.y, p.x};
        case 2: return {width-1-p.x, height-1-p.y};
        case 3: return {p.y, height-1-p.x};
        default: return p;
    }
}

static void controller() {
    uint8_t id[10] = {'9','1','1',0,0,0,0,4,88,2};
    uint8_t config[configBytes] = {1,0,4,88,2,5};
    config[184] = uint8_t(0-100);
    assert(validController(id, config));
    for (int i = 0; i <= 184; ++i) {
        config[i] ^= 1;
        assert(!validController(id, config));
        config[i] ^= 1;
    }
    for (int i : {0,1,2,3,6,7,8,9}) {
        id[i] ^= 1;
        assert(!validController(id, config));
        id[i] ^= 1;
    }
    for (int i = 1; i <= 5; ++i) {
        const int delta = i == 5 ? -5 : 1;
        config[i] += delta;
        config[184] -= delta;
        assert(!validController(id, config));
        config[i] -= delta;
        config[184] += delta;
    }
    std::puts("GT911 product, geometry, max points and all 185 checksum bytes OK");
}

static void chart() {
    uint16_t bars[] = {0xffff,0xffe0,0x07ff,0x07e0,0xf81f,0xf800,0x001f,0};
    Chart view;
    for (int i = 0; i < 8; ++i) assert(view.pixel({64+i*128,150}) == bars[i]);
    std::ofstream frame("chart.rgb565", std::ios::binary);
    for (unsigned r = 0; r < 4; ++r) {
        view.rotation = r;
        Point size = extent(r);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto p = logical({x,y}, r);
                assert(p.x >= 0 && p.x < size.x && p.y >= 0 && p.y < size.y);
                const Point inverse = native(p, r);
                assert(inverse.x == x && inverse.y == y);
                const uint16_t pixel = view.pixel({x,y});
                if (x == 0 || y == 0 || x == width-1 || y == height-1) assert(pixel == 0xffff);
                if (!r) frame.write(reinterpret_cast<const char*>(&pixel), sizeof(pixel));
            }
        }
    }
    assert(frame && frame.tellp() == frameBytes);
    for (int b = 0; b <= 100; ++b) {
        assert(duty(b,0) == 0);
        for (int i = 1; i <= steps; ++i) assert(duty(b,i) > duty(b,i-1) && duty(b,i) <= 1023);
    }
    assert(duty(30,8) == 379 && duty(100,8) == 1023 && duty(255,8) == 1023);
    std::puts("4 x 614400 pixel transforms, borders, color bars and 101 x 8 PWM steps OK");
}

static void gestures() {
    Gesture g;
    uint32_t t = UINT32_MAX-50;
    for (unsigned r = 0; r < 4; ++r) {
        for (int n = 0; n < 9; ++n) {
            const Point p = native(centre(n, r), r);
            assert(g.chart.rotation == r);
            assert(g.sample(1, 2, p, t+=16) == Action::None);
            assert(g.sample(1, 2, p, t+=16) == Action::None);
            const Action a = g.sample(0, 0, {}, t+=16);
            assert(a == ((r == 3 && n == 8) ? Action::Finished : Action::Redraw));
            assert(g.sample(0, 0, {}, t+=16) == Action::None);
        }
    }
    assert(g.chart.hits == 511);
    g = {};
    const auto p = centre(0,0);
    assert(g.idle(30000) == Action::Sleep);
    assert(g.sample(1, 1, p, 30100) == Action::Wake);
    assert(g.sample(1, 1, p, 30120) == Action::None);
    assert(g.sample(0, 0, {}, 30140) == Action::None);
    for (int i = 0; i < 8; ++i) {
        assert(g.sample(1, 1, p, t+=16) == Action::None);
        switch (i) {
            case 0: g.sample(2, 1, p, t+=16); break;
            case 1: g.sample(1, 2, p, t+=16); break;
            case 2: g.sample(1, 1, centre(1,0), t+=16); break;
            case 3: g.sample(1, 1, {1024,0}, t+=16); break;
            case 4: g.sample(1, 1, {0,600}, t+=16); break;
            case 5: g.cancel(); break;
            case 6: g.idle(t+=251); break;
            case 7: t += 300; break;
        }
        assert(g.sample(0, 0, {}, t+=16) == Action::None && g.chart.hits == 0);
    }
    assert(g.sample(1, 0, p, t+=16) == Action::None);
    assert(g.sample(0, 0, {}, t+=16) == Action::Redraw);
    std::puts("36 targets, tick wrap, release, wake suppression, 8 cancellations and recovery OK");
}

int main() {
    controller();
    chart();
    gestures();
}
