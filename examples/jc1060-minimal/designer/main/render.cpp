#include "layout.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <u8g2.h>
#include "jc_canvas.inc"

namespace Jc::Design {
using namespace FastBee::Screen;
namespace {
int level(int dbm, int span) {
    return (std::max(-100, std::min(-30, dbm)) + 100) * span / 70;
}

void paint(StripeCanvas& canvas, const Scene& s, const Card& c, const Values& v) {
    const auto& b = c.rect;
    const auto& ink = c.colors;
    int x = b.x, y = top(b.y), w = b.w, h = top(b.y+b.h)-y;
    canvas.roundedRect(x, y, w, h, 14, ink.card, blend565(ink.accent, ink.card, 48));
    canvas.fillRect(x+16, y+16, 4, 22, ink.accent);
    canvas.text(x+30, y+15, c.title, ink.text, w-44, 2);
    char text[96]{};
    auto put = [&](const char* msg) { std::snprintf(text, sizeof(text), "%s", msg); };
    int bar = -1;
    uint16_t color = ink.accent;
    switch (c.kind) {
        case Kind::Clock: put("未校时"); break;
        case Kind::Weather: put("未绑定"); break;
        case Kind::Network: put(v.online ? "STA 在线" : "STA 未连接"); break;
        case Kind::Link: std::snprintf(text, sizeof(text), "> %s", s.pages[c.destination].title); break;
        case Kind::Signal:
        case Kind::Trend:
            if (v.count) {
                const int rssi = v.samples[v.count-1];
                std::snprintf(text, sizeof(text), "%d dBm", rssi);
                if (c.kind == Kind::Signal) {
                    bar = level(rssi, w-36);
                    if (rssi >= -60) color = rgb565(100,227,162);
                } else if (h >= 126) {
                    const int span = w-40;
                    for (unsigned i = 0; i < v.count; ++i) {
                        const int ax = x+20+i*span/9, ay = y+h-20-level(v.samples[i], h-110);
                        if (i) canvas.line(x+20+(i-1)*span/9, y+h-20-level(v.samples[i-1], h-110),
                                           ax, ay, ink.accent);
                        canvas.fillRect(ax-2, ay-2, 5, 5, ink.accent);
                    }
                }
            } else put("暂无信号数据");
            break;
        case Kind::Memory: std::snprintf(text, sizeof(text), "%u B", v.dram); break;
        case Kind::Uptime: std::snprintf(text, sizeof(text), "%u s", v.uptime); break;
        case Kind::Brightness:
            std::snprintf(text, sizeof(text), "%u%%", s.brightness);
            bar = (w-36)*s.brightness/100;
            break;
        case Kind::Sleep:
            if (s.sleep) std::snprintf(text, sizeof(text), "%u s", s.sleep);
            else put("常亮");
            break;
        case Kind::Confirm: std::snprintf(text, sizeof(text), "%u s", s.confirm); break;
    }
    canvas.text(x+18, y+52, text, color, w-36, 2);
    if (bar >= 0) {
        canvas.fillRect(x+18, y+h-16, w-36, 5, blend565(ink.accent, ink.card, 55));
        canvas.fillRect(x+18, y+h-16, bar, 5, color);
    }
}

void stripe(StripeCanvas& c, const Scene& s, int page, const Values& values) {
    const auto& p = s.pages[page];
    const auto& ink = p.colors;
    if (p.pattern == 1) c.gradient(ink.background, blend565(ink.accent, ink.background, 24));
    else c.clear(ink.background);
    if (p.pattern == 2) {
        uint16_t tint = blend565(ink.text, ink.background, 14);
        for (int x = 0; x < widthPx; x += 32) c.fillRect(x, 0, 1, content, tint);
        for (int y = 0; y < content; y += 32) c.fillRect(0, y, widthPx, 1, tint);
    }
    if (page == 2 || page == 3) {
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                if (p.art[y] & (0x8000 >> x)) c.fillRect(134+x*18, 92+y*18, 17, 17, ink.accent);
        c.text(210, 393, "待接入", ink.text, 200, 2);
    }
    for (int k = p.first; k < p.first+p.count; ++k) paint(c, s, s.cards[k], values);
    c.fillRect(0, content, widthPx, heightPx-content, ink.card);
    for (int i = 0; i < pageCount; ++i) {
        int x = (i*widthPx+pageCount-1)/pageCount, w = ((i+1)*widthPx+pageCount-1)/pageCount-x;
        if (i == page) {
            c.fillRect(x, content, w, 4, ink.accent);
            c.fillRect(x, content+4, w, 68, blend565(ink.accent, ink.card, 28));
        }
        c.text(x+16, content+24, s.pages[i].title, i == page ? ink.accent : ink.text, w-28, 2);
    }
}
}  // namespace

void render(uint16_t* pixels, const Scene& s, int page, const Values& values) {
    if (!pixels || page < 0 || page >= pageCount) return;
    // One framebuffer. The existing canvas draws directly into its rows.
    for (int row = 0; row < heightPx; row += 100) {
        StripeCanvas canvas(pixels+widthPx*row, widthPx, heightPx, row, 100);
        stripe(canvas, s, page, values);
    }
}
}  // namespace Jc::Design
