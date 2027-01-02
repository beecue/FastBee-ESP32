    // Included in StripeRenderer. All geometry stays relative to the current
    // slot so a draft drag, a saved swap and a normal page use the same art.
    enum class TabletIcon : uint8_t { Home, Status, Settings, Camera, Voice };

    static TabletIcon tabletIcon(const char* pageId) {
        if (!strcmp(pageId, "health")) return TabletIcon::Status;
        if (!strcmp(pageId, "display")) return TabletIcon::Settings;
        if (!strcmp(pageId, "media")) return TabletIcon::Camera;
        if (!strcmp(pageId, "voice")) return TabletIcon::Voice;
        return TabletIcon::Home;
    }

    static void tabletText(StripeCanvas& canvas, int cx, int top, const char* label,
                           int limit, uint16_t ink) {
        if (!canvas.intersectsRows(top - 4, top + 30)) return;
        if (canvas.tabletLabel(cx, top, label, limit, ink, true)) return;
        const char* end = label;
        int width = canvas.lineWidth(end, limit, 2);
        const uint8_t tier = *end ? 4 : 2;
        if (tier == 4) {
            end = label;
            width = canvas.lineWidth(end, limit, tier);
            top += 4;
        }
        canvas.text(cx - width / 2, top, label, ink, limit, tier);
    }

    // Round-ended strokes. Cull whole segments only; restarting interpolation
    // on each stripe would change the slope at stripe boundaries.
    static void tabletStroke(StripeCanvas& canvas, int x, int y, int u, int v,
                             int radius, uint16_t ink) {
        if (!canvas.intersectsRows(std::min(y, v) - radius, std::max(y, v) + radius + 1)) return;
        const int steps = std::max(1, std::max(std::abs(u - x), std::abs(v - y)));
        for (int i = 0; i <= steps; ++i)
            canvas.circle(x + (u - x) * i / steps, y + (v - y) * i / steps, radius, ink, true);
    }

    // Quantize in native channel depths. The threshold follows the artwork,
    // independent of time, its position on the desktop and the stripe size.
    static uint16_t tabletShade(uint16_t a, uint16_t b, int t, int x, int y) {
        const uint32_t hash = (uint32_t(x) * 0x9e3779b1U + uint32_t(y) * 0x7f4a7c15U);
        const int q = ((hash ^ (hash >> 11)) >> 16) & 255;
        const int r = ((a >> 11) * (256 - t) + (b >> 11) * t + q) >> 8;
        const int g = (((a >> 5) & 63) * (256 - t) + ((b >> 5) & 63) * t + (255 - q)) >> 8;
        const int blue = ((a & 31) * (256 - t) + (b & 31) * t + (q ^ 128)) >> 8;
        return uint16_t((r << 11) | (g << 5) | blue);
    }

    static void tabletTile(StripeCanvas& canvas, int x, int y, int side, uint16_t top,
                           uint16_t bottom, uint16_t background) {
        const int radius = side / 3;
        const auto shade = blend565(0, background, 110);
        canvas.roundedRect(x, y + 3, side, side, radius, shade, shade);
        const int step = 65536 / (side * 2 - 2);
        for (int j = std::max(0, canvas.stripeY() - y);
             j < side && canvas.intersectsRows(y + j, y + j + 1); ++j) {
            const int dy = std::max(0, radius - std::min(j, side - 1 - j));
            const int limit = radius * radius - dy * dy;
            for (int i = 0; i < side; ++i) {
                const int dx = std::max(0, radius - std::min(i, side - 1 - i));
                const int edge = limit - dx * dx;
                if (edge <= -radius) continue;
                auto color = tabletShade(top, bottom, (i + j) * step >> 8, i, j);
                if (edge < 3 * radius && i + j < side)
                    color = blend565(0xffff, color, 75);
                if (edge < radius)
                    color = blend565(color, canvas.stripePixel(x + i, y + j, background),
                                     (edge + radius) * 127 / radius);
                canvas.pixel(x + i, y + j, color);
            }
        }
    }

    static void tabletSymbol(StripeCanvas& canvas, TabletIcon icon, int cx, int cy,
                             uint16_t ink, uint16_t paper, bool compact) {
        if (!canvas.intersectsRows(cy - 36, cy + 37)) return;
        const auto scale = [compact](int n) { return compact ? n / 3 : n; };
        const auto stroke = [&](int x, int y, int u, int v, int radius = 3) {
            tabletStroke(canvas, cx + scale(x), cy + scale(y), cx + scale(u), cy + scale(v),
                         std::max(1, scale(radius)), ink);
        };
        const auto disc = [&](int x, int y, int r, uint16_t color) {
            canvas.circle(cx + scale(x), cy + scale(y), scale(r), color, true);
        };
        const auto box = [&](int x, int y, int w, int h, int r, uint16_t color) {
            canvas.roundedRect(cx + scale(x), cy + scale(y), scale(w), scale(h),
                               scale(r), color, color);
        };
        const auto mid = blend565(ink, paper, 148);
        switch (icon) {
            case TabletIcon::Home:
                stroke(-30, -3, 0, -30);
                stroke(0, -30, 30, -3);
                stroke(-24, -6, -24, 27);
                stroke(24, -6, 24, 27);
                stroke(-24, 27, -9, 27);
                stroke(24, 27, 9, 27);
                stroke(-9, 27, -9, 6);
                stroke(9, 27, 9, 6);
                stroke(-9, 6, 9, 6);
                break;
            case TabletIcon::Status:
                if (!compact) {
                    box(-30, 13, 11, 16, 5, mid);
                    box(-14, 0, 11, 29, 5, blend565(ink, paper, 205));
                    box(2, 7, 11, 22, 5, mid);
                    box(18, -6, 11, 35, 5, ink);
                } else {
                    stroke(-30, 24, 30, 24);
                }
                stroke(-29, 2, -10, -15);
                stroke(-10, -15, 5, -7);
                stroke(5, -7, 27, -27);
                disc(27, -27, 6, ink);
                if (!compact) disc(27, -27, 3, paper);
                break;
            case TabletIcon::Settings:
                for (int sign : {-1, 1}) {
                    stroke(0, sign * 19, 0, sign * 28, 6);
                    stroke(sign * 19, 0, sign * 28, 0, 6);
                    stroke(14, sign * 14, 20, sign * 20, 6);
                    stroke(-14, sign * 14, -20, sign * 20, 6);
                }
                disc(0, 0, 25, ink);
                if (compact) disc(0, 0, 13, paper);
                else {
                    disc(0, 0, 18, mid);
                    disc(0, 0, 15, blend565(0, paper, 52));
                    disc(0, 0, 9, ink);
                }
                break;
            case TabletIcon::Camera:
                box(-15, -27, 30, 15, 6, ink);
                box(-33, -19, 66, 45, 9, ink);
                if (compact) {
                    box(-27, -12, 54, 33, 6, paper);
                    disc(0, 3, 15, ink);
                    disc(0, 3, 8, paper);
                } else {
                    const auto lens = rgb565(14, 38, 73);
                    disc(0, 3, 20, mid);
                    disc(0, 3, 17, lens);
                    disc(0, 3, 13, rgb565(65, 125, 221));
                    disc(1, 4, 10, lens);
                    disc(-5, -2, 4, rgb565(163, 246, 246));
                    disc(6, 9, 2, ink);
                    disc(24, -10, 3, paper);
                }
                break;
            case TabletIcon::Voice:
                for (int i = -2; i <= 2; ++i) {
                    const int height = i == 0 ? 27 : (std::abs(i) == 1 ? 16 : 6);
                    if (compact) stroke(i * 14, -height, i * 14, height, 4);
                    else {
                        const int offset = i == 1 ? 4 : i == -1 ? -4 : 0;
                        box(i * 14 - 5, offset - height - 4, 10, height * 2 + 9, 5, ink);
                    }
                }
                if (!compact) {
                    for (int i = -8; i <= 8; ++i) {
                        const int d = 8 - std::abs(i), w = d * d / 8;
                        canvas.fillRect(cx + 24 - w, cy - 25 + i, 2 * w + 1, 1, ink);
                    }
                }
                break;
        }
    }

    void drawTabletApp(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                       const PixelRect& rect, const Palette& p) const {
        const auto icon = tabletIcon(card.targetPageId);
        const int side = std::min({112, rect.w - 8, rect.h - 38}) & ~1;
        const int cx = rect.x + rect.w / 2;
        const int y = rect.y + (rect.h - side - 34) / 2;
        const auto label = card.palette.mask & ScreenPanelPalette::TEXT ? card.palette.text : p.text;
        const bool shield = _tabletPhoto || std::abs(inkLuma(label) - inkLuma(p.background)) < 96;
        const int labelTop = std::min<int>(y + side + 5, rect.y + rect.h - 32);
        if (shield) {
            const auto fill = inkLuma(label) >= 128 ? rgb565(12, 23, 39) : rgb565(240, 246, 255);
            canvas.roundedRect(rect.x + 16, labelTop, rect.w - 32, 32, 16, fill, fill);
        }
        tabletText(canvas, cx, shield ? labelTop + 4 : y + side + 10, card.title[0] ? card.title : "页面",
                   rect.w - (shield ? 48 : 8), label);
        if (!canvas.intersectsRows(y, y + side + 3)) return;

        struct Gradient { uint16_t top, bottom; };
        static constexpr Gradient colors[] = {
            {rgb565(109, 211, 236), rgb565(19, 123, 185)},
            {rgb565(82, 188, 255), rgb565(25, 88, 238)},
            {rgb565(196, 166, 255), rgb565(97, 66, 213)},
            {rgb565(70, 221, 173), rgb565(0, 139, 121)},
            {rgb565(255, 175, 91), rgb565(241, 54, 103)}
        };
        const auto seed = card.palette.mask & ScreenPanelPalette::ACCENT ? card.palette.accent : p.accent;
        const auto& gradient = colors[unsigned(icon)];
        auto top = blend565(seed, gradient.top, 30);
        auto bottom = blend565(seed, gradient.bottom, 58);
        if (controlPressed(card, rect)) {
            top = blend565(0, top, 60);
            bottom = blend565(0, bottom, 60);
        }
        const auto paper = blend565(top, bottom, 118);
        const auto ink = inkLuma(paper) > 168 ? textOn565(paper) : rgb565(250, 253, 255);
        tabletTile(canvas, cx - side / 2, y, side, top, bottom, p.background);
        tabletSymbol(canvas, icon, cx, y + side / 2, ink, paper, false);
    }

    // A compact monoline face for the four time digits. Each path is in a
    // 36 x 62 grid with a 4 px stroke radius. No bitmap atlas or font heap.
    static void tabletDigit(StripeCanvas& canvas, int x, int y, int digit,
                            uint16_t color, uint16_t background) {
        struct Point { int8_t x, y; };
        static constexpr Point paths[][26] = {
            {{18,0},{10,2},{4,7},{1,14},{0,21},{0,41},{1,48},{4,55},{10,60},{18,62},
             {26,60},{32,55},{35,48},{36,41},{36,21},{35,14},{32,7},{26,2},{18,0},{-1,0}},
            {{5,12},{21,0},{21,62},{-1,0}},
            {{0,14},{3,7},{9,2},{17,0},{25,1},{32,5},{36,12},{36,19},{33,26},{26,35},
             {0,62},{36,62},{-1,0}},
            {{1,9},{6,3},{15,0},{24,1},{31,5},{34,12},{34,18},{31,25},{24,29},{14,30},
             {24,31},{31,34},{36,41},{36,49},{32,56},{25,61},{15,62},{7,60},{0,53},{-1,0}},
            {{28,62},{28,0},{0,43},{37,43},{-1,0}},
            {{33,0},{5,0},{2,29},{10,24},{19,23},{27,25},{33,30},{36,38},{36,46},{33,54},
             {27,60},{19,62},{10,61},{4,58},{0,53},{-1,0}},
            {{28,0},{15,13},{6,25},{1,36},{0,44},{2,52},{7,58},{14,62},{22,62},{30,58},
             {35,52},{36,44},{34,36},{29,30},{22,27},{14,27},{7,30},{1,38},{-1,0}},
            {{0,0},{36,0},{9,62},{-1,0}},
            {{18,29},{8,26},{3,20},{2,12},{5,5},{11,1},{18,0},{25,1},{31,5},{34,12},
             {33,20},{28,26},{18,29},{7,33},{1,40},{0,48},{3,55},{9,60},{18,62},{27,60},
             {33,55},{36,48},{35,40},{29,33},{18,29},{-1,0}},
        };
        // Rotate the six for nine. A negative x terminates each path.
        const auto& path = paths[digit == 9 ? 6 : digit];
        const auto point = [digit](Point pt) {
            if (digit == 9) { pt.x = 36 - pt.x; pt.y = 62 - pt.y; }
            return pt;
        };
        // Union the coverage of adjoining strokes before blending. Squared
        // distances in half-pixels give a one-pixel transition at radius 4.
        for (int row = std::max(-4, canvas.stripeY() - y);
             row <= 66 && canvas.intersectsRows(y + row, y + row + 1); ++row) {
            uint8_t coverage[46]{}; // x = -4..41, including the right tip of 4
            Point a = point(path[0]);
            for (size_t i = 1; i < sizeof(path) / sizeof(path[0]) && path[i].x >= 0; ++i) {
                const Point b = point(path[i]);
                if (row >= std::min(a.y, b.y) - 4 && row <= std::max(a.y, b.y) + 4) {
                    const int dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
                    for (int col = std::min(a.x, b.x) - 4; col <= std::max(a.x, b.x) + 4; ++col) {
                        int u = col - a.x, v = row - a.y;
                        const int projection = u * dx + v * dy;
                        int d;
                        if (projection > 0 && projection < length) {
                            const int cross = u * dy - v * dx;
                            d = 4 * cross * cross / length;
                        } else {
                            if (projection >= length) { u -= dx; v -= dy; }
                            d = 4 * (u * u + v * v);
                        }
                        if (d < 81) {
                            auto& alpha = coverage[col + 4];
                            alpha = std::max<int>(alpha, std::min(255, (81 - d) * 8));
                        }
                    }
                }
                a = b;
            }
            for (int i = 0; i < 46; ++i) {
                const auto alpha = coverage[i];
                if (alpha) canvas.pixel(x + i - 4, y + row,
                                        alpha == 255 ? color : blend565(color, background, alpha));
            }
        }
    }

    // A small, static illustration confined to the lower edge of the clock.
    // Interpolate each ridge once per span; only the current stripe is painted.
    static void tabletHills(StripeCanvas& canvas, const PixelRect& r, const Palette& p) {
        const int left = r.x + 1, top = r.y + r.h - 102, width = r.w - 2;
        if (!canvas.intersectsRows(top, top + 101)) return;
        static constexpr int heights[][17] = {
            {38,33,24,37,44,32,40,46,56,51,56,52,48,38,32,42,32},
            {48,42,53,52,59,57,49,56,62,66,68,64,58,59,54,47,51},
            {65,62,68,74,75,76,81,83,86,84,85,78,79,74,73,65,63}
        };
        const uint16_t cool[] = {rgb565(82, 86, 174), rgb565(35, 83, 145), rgb565(15, 44, 85)};
        const uint16_t warm[] = {rgb565(167, 154, 226), blend565(p.accent, rgb565(24, 164, 171), 80),
                                 blend565(p.card, rgb565(24, 98, 124), 95)};
        const int sun = width * 69 / 100, phaseStep = 65536 / width;
        for (int y = std::max(0, canvas.stripeY() - top);
             y <= 100 && canvas.intersectsRows(top + y, top + y + 1); ++y) {
            // Match the inner edge of the 30 px rounded clock panel.
            int inset = 0;
            const int dy = std::max(0, y - 72);
            while ((28 - inset) * (28 - inset) + dy * dy >= 29 * 29) ++inset;
            for (int segment = 0; segment < 16; ++segment) {
                const int start = segment * width / 16, end = (segment + 1) * width / 16;
                const int first = std::max(start, inset), last = std::min(end, width - inset);
                int depth[3], slope[3];
                for (int k = 0; k < 3; ++k) {
                    const int h = heights[k][segment];
                    slope[k] = (h - heights[k][segment + 1]) * 256 / (end - start);
                    depth[k] = (y - h) * 256 + slope[k] * (first - start);
                }
                for (int x = first; x < last; ++x) {
                    const int layer = depth[2] >= 0 ? 2 : depth[1] >= 0 ? 1 : depth[0] >= 0 ? 0 : -1;
                    uint16_t color = p.card;
                    if (layer < 0 || (layer == 0 && depth[0] < 256)) {
                        const int d = (x - sun) * (x - sun) + (y - 39) * (y - 39);
                        const int glow = std::max(0, 32768 - d) * std::min(256, y * 6) >> 15;
                        color = tabletShade(p.card, rgb565(102, 96, 162), glow, x, y);
                        if (d < 39 * 39)
                            color = blend565(rgb565(255, 151, 143), color, (39 * 39 - d) / 9);
                        if (d < 400) {
                            const auto light = tabletShade(rgb565(255, 249, 188), rgb565(255, 162, 114),
                                                           (y - 19) * 6, x, y);
                            color = d <= 361 ? light : blend565(light, color, (400 - d) * 6);
                        }
                    }
                    if (layer >= 0) {
                        const int phase = std::min(256, ((x * phaseStep) >> 8) + 102 - y);
                        const auto fill = tabletShade(cool[layer], warm[layer], phase, x, y);
                        if (depth[layer] < 256) {
                            if (layer) color = tabletShade(cool[layer-1], warm[layer-1], phase, x, y);
                            color = blend565(fill, color, depth[layer]);
                        } else color = fill;
                    }
                    canvas.pixel(left + x, top + y, color);
                    for (int k = 0; k < 3; ++k) depth[k] += slope[k];
                }
            }
        }
        // Tiny stars in the clear sky and a cluster of foreground firs.
        struct Star { uint8_t x, y, radius; };
        static constexpr Star stars[] = {{20, 17, 2}, {36, 8, 1}, {50, 27, 3}, {84, 15, 2}};
        for (const auto& star : stars) {
            const int x = left + width * star.x / 100, y = top + star.y;
            canvas.line(x - star.radius, y, x + star.radius, y, p.accent);
            canvas.line(x, y - star.radius, x, y + star.radius, p.accent);
            canvas.pixel(x, y, p.text);
        }
        const auto forest = blend565(p.card, rgb565(7, 29, 53), 92);
        for (int offset : {32, 45, 60, width - 58, width - 42}) {
            const int height = offset == 45 ? 31 : offset == width - 42 ? 26 : 18;
            const int crown = top + 80 - height;
            if (!canvas.intersectsRows(crown, crown + height + 3)) continue;
            const int x = left + offset;
            canvas.fillRect(x - 1, crown + height - 5, 3, 8, forest);
            for (int row = std::max(0, canvas.stripeY() - crown);
                 row < height && canvas.intersectsRows(crown + row, crown + row + 1); ++row) {
                const int w = (row + row % (height / 3)) / 4;
                canvas.fillRect(x - w, crown + row, w * 2 + 1, 1, forest);
            }
        }
    }

    void drawTabletClock(StripeCanvas& canvas, const PixelRect& r, const Palette& p) const {
        const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        canvas.roundedRect(r.x, r.y, r.w, r.h, 30, p.card, blend565(p.accent, p.card, 30));
        const bool scenic = r.h >= 292 && r.w <= 480;
        if (scenic) tabletHills(canvas, r, p);
        if (!_tabletTimeValid) {
            tabletText(canvas, cx, cy - 12, "时间未同步", r.w - 24, p.warning);
            return;
        }
        const auto& t = _tabletLocal;
        const int gap = std::min(92, r.h / 2 - 24);
        if (scenic) {
            const int y = cy - 122;
            const auto line = blend565(p.accent, p.card, 98);
            canvas.fillRect(cx - 94, y, 31, 2, line);
            canvas.fillRect(cx + 63, y, 31, 2, line);
            tabletText(canvas, cx, y - 12, "本地时间", 112, p.accent);
        } else tabletText(canvas, cx, cy - gap - 12, "本地时间", r.w - 24, p.accent);
        if (canvas.intersectsRows(cy - 35, cy + 36)) {
            const int digits[] = {t.tm_hour / 10, t.tm_hour % 10, t.tm_min / 10, t.tm_min % 10};
            for (int i = 0; i < 4; ++i)
                tabletDigit(canvas, cx - 114 + i * 54 + (i >= 2 ? 30 : 0), cy - 31,
                            digits[i], p.text, p.card);
            canvas.circle(cx, cy - 13, 5, p.accent, true);
            canvas.circle(cx, cy + 13, 5, p.accent, true);
        }
        const int dateY = scenic ? cy - 94 : cy + gap - 12;
        if (!canvas.intersectsRows(dateY - 4, dateY + 30)) return;
        static const char* const weekdays[] = {"日", "一", "二", "三", "四", "五", "六"};
        char date[48];
        snprintf(date, sizeof(date), "%d月%d日  星期%s", t.tm_mon + 1, t.tm_mday, weekdays[t.tm_wday]);
        tabletText(canvas, cx, dateY, date, r.w - 24, p.muted);
    }

    void drawTabletDock(StripeCanvas& canvas, const ScreenPanelSnapshot& snapshot,
                        const Palette& p) const {
        const int top = contentHeight();
        if (!canvas.intersectsRows(top, _height)) return;
        const int cy = (top + _height) / 2;
        const auto surface = blend565(p.card, p.background, 196);
        const auto readable = [](uint16_t ink, uint16_t fill) {
            return std::abs(inkLuma(ink) - inkLuma(fill)) < 80 ? textOn565(fill) : ink;
        };
        const auto tint = readable(p.accent, surface);
        const auto highlight = blend565(tint, surface, 44);
        canvas.fillRect(0, top, _width, _height - top, surface);
        canvas.fillRect(0, top, _width, 1, blend565(p.text, surface, 24));
        if (!canvas.intersectsRows(cy - 24, cy + 24)) return;
        const auto tabs = navigationTabs(snapshot);
        const uint8_t count = tabs.count;
        for (uint8_t tab = 0; tab < count; ++tab) {
            const int index = tabs.page[tab];
            const bool more = index == -2;
            const auto* label = more ? "更多" : snapshot.pages[index].title;
            // Only cap the highlight. Each full slot remains a touch target.
            const int left = (tab * _width + count - 1) / count;
            const int right = ((tab + 1) * _width + count - 1) / count;
            const int cx = (left + right) / 2;
            const int pill = std::min(220, right - left - 24);
            const int limit = pill - 20;
            const bool selected = snapshot.compactNavigation ? tabs.selected == tab : snapshot.activePageIndex == index;
            const auto paper = selected ? highlight : surface;
            const auto ink = readable(selected ? tint : p.muted, paper);
            if (selected) canvas.roundedRect(cx - pill / 2, cy - 24, pill, 48, 24, paper, paper);
            if (!canvas.intersectsRows(cy - 16, cy + 16) || limit < 24) continue;

            // Measure with the same face that draws the whole label. Preserve
            // longer titles by dropping the icon before eliding UTF-8 glyphs.
            const char* end = label;
            bool smooth = true;
            const auto measure = [&](int available) {
                end = label;
                int width = 0;
                while (smooth && *end) {
                    const char* next = end;
                    const auto* g = jcLabelGlyph(decodeUtf8(next));
                    if (!g) { smooth = false; break; }
                    if (width + g->advance > available) break;
                    width += g->advance;
                    end = next;
                }
                if (smooth) return width;
                end = label;
                return canvas.lineWidth(end, available, 2);
            };
            constexpr int icon = 24, gap = 10, dots = 20;
            int width = measure(limit);
            const bool clipped = *end != 0;
            if (clipped) width = measure(limit - dots);
            const bool symbol = !clipped && width + icon + gap <= limit;
            int x = cx - (width + (symbol ? icon + gap : clipped ? dots : 0)) / 2;
            if (!*label) {
                tabletSymbol(canvas, tabletIcon(snapshot.pages[index].id), cx, cy, ink, paper, true);
                continue;
            }
            if (symbol) {
                if (more) {
                    for (int dx : {1, 14}) for (int dy : {-11, 2})
                        canvas.roundedRect(x + dx, cy + dy, 9, 9, 3, ink, ink);
                } else {
                    tabletSymbol(canvas, tabletIcon(snapshot.pages[index].id), x + icon / 2, cy, ink, paper, true);
                }
                x += icon + gap;
            }
            const char* title = label;
            char prefix[sizeof(ScreenPanelPageSnapshot::title)];
            if (clipped) {
                const size_t length = end - label;
                memcpy(prefix, label, length);
                prefix[length] = 0;
                title = prefix;
            }
            if (smooth) canvas.tabletLabel(x, cy - 12, title, width, ink);
            else canvas.text(x, cy - 12, title, ink, width, 2);
            if (clipped)
                for (int i = 0; i < 3; ++i) canvas.circle(x + width + 4 + i * 6, cy + 6, 2, ink, true);
        }
    }
