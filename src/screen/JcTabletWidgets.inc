    static void tabletLeft(StripeCanvas& canvas, int x, int top, const char* label,
                           int limit, uint16_t ink) {
        if (!canvas.tabletLabel(x, top, label, limit, ink))
            canvas.text(x, top, label, ink, limit, 2);
    }

    // Only the JC landscape template opts into this treatment. Never infer
    // what a shortcut does from its display label or its current position.
    bool tabletLayout(const ScreenPanelSnapshot& snapshot, const ScreenPanelPageSnapshot& page) const {
        if (_width != 1024 || _height != 600 || !page.canvas || page.rotation ||
            page.logicalWidth != 1024 || page.logicalHeight != 600 ||
            snapshot.pageCount != 5 || strcmp(snapshot.homePageId, "apps")) return false;
        unsigned found = 0;
        for (int i = 0; i < snapshot.pageCount; ++i) {
            const char* id = snapshot.pages[i].id;
            if (strcmp(id, "apps") && tabletIcon(id) == TabletIcon::Home) return false;
            found |= 1U << unsigned(tabletIcon(id));
        }
        return found == 31;
    }

    // Keep failures, unavailable controls and unrecognised/custom cards on the
    // shared renderer. Its pending, error and confirmation messages take priority.
    bool drawTabletWidget(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                          const PixelRect& r, const Palette& p) const {
        if (card.error[0] || card.pending || !card.title[0] || card.quality != ScreenValueQuality::GOOD)
            return false;
        const bool data = card.kind == ScreenCardKind::DATA;
        const bool system = card.kind == ScreenCardKind::SYSTEM && card.interactive;
        const bool network = data && !strcmp(card.sourceRef, "system.network");
        const bool signal = data && !strcmp(card.sourceRef, "system.wifiRssi");
        const bool memory = data && !strcmp(card.sourceRef, "system.freeHeap") && !strcmp(card.unit, "B");
        const bool uptime = data && !strcmp(card.sourceRef, "system.uptime") && !strcmp(card.unit, "s");
        const bool bar = signal && card.visualType == ScreenVisualType::BAR && !card.seriesCount;
        const bool trend = card.kind == ScreenCardKind::CHART && card.visualType == ScreenVisualType::LINE &&
                           !strcmp(card.sourceRef, "system.wifiRssi") && r.w >= 440 && r.h >= 210;
        const bool value = (network || memory || uptime) && card.visualType == ScreenVisualType::VALUE;
        const char* cmd = card.systemActionId;
        const bool volume = system && !strcmp(cmd, "volume");
        const bool slider = system && (volume || !strcmp(cmd, "brightness")) &&
                            card.visualType == ScreenVisualType::SLIDER;
        const bool timeout = system && !strcmp(cmd, "sleep-time") && card.visualType == ScreenVisualType::SELECT;
        const bool toggle = system && !strcmp(cmd, "sleep-time") && card.visualType == ScreenVisualType::SWITCH;
        const bool sleep = system && !strcmp(cmd, "sleep") && card.visualType == ScreenVisualType::ACTION;
        const bool local = system && !strcmp(cmd, "local-audio") && card.visualType == ScreenVisualType::ACTION;
        if (!(bar || trend || value || slider || timeout || toggle || sleep || local)) return false;
        if ((value || bar || local || toggle) && !card.value[0]) return false;
        if ((memory || uptime) && strspn(card.value, "0123456789") != strlen(card.value)) return false;
        if (slider && (!(card.numericValue >= 0 && card.numericValue <= 100) ||
                       (!volume && card.numericValue == 0))) return false;
        if ((toggle || sleep) && r.h < 154) return false;
        const int left = r.x + 22, right = r.x + r.w - 22;
        const int bottom = r.y + r.h, cx = r.x + r.w/2;
        const int cy = r.y + (local ? 28 : 36);
        const int titleLimit = r.w - 88 - (slider ? 86 : 0);
        const char* end = card.title;
        canvas.lineWidth(end, titleLimit, 2);
        if (*end) return false;
        const auto hue = network || toggle ? rgb565(94, 239, 189) :
                         volume || sleep ? rgb565(200, 170, 255) :
                         memory || (slider && !volume) ? rgb565(255, 198, 98) :
                         uptime || timeout ? rgb565(124, 185, 255) : p.accent;
        const auto tone = blend565(hue, p.accent, 220);
        const uint16_t tint = blend565(tone, p.card, 42);
        const uint16_t rim = blend565(tone, p.card, 34);
        canvas.roundedRect(r.x, r.y, r.w, r.h, 26, p.card, rim);
        if (canvas.intersectsRows(cy - 24, cy + 24)) {
            const int x = left + 17;
            canvas.circle(x, cy, 19, tint, true);
            if (memory) {
                for (int i = -1; i <= 1; ++i) {
                    canvas.fillRect(x - 9, cy + i * 6 - 1, 18, 3, tone);
                    canvas.pixel(x + 5, cy + i * 6, tint);
                }
            } else if (local || trend) {
                drawSymbol(canvas, local ? Symbol::Audio : Symbol::Trend, x, cy, tone);
            } else {
                const char* glyph = signal || network ? "wifi" : uptime || timeout ? "clock" :
                                     sleep ? "sleep" : toggle ? "switch" : volume ? "sound" : "light";
                auto glyphColors = p;
                glyphColors.accent = tone;
                glyphColors.card = tint;
                drawCardIcon(canvas, glyph, x, cy, glyphColors);
            }
            tabletLeft(canvas, left + 46, cy - 12, card.title, titleLimit, p.text);
        }
        if (trend) {
            auto chart = r;
            chart.y += 42;
            chart.h -= 42;
            drawLineChart(canvas, card, chart, p);
        } else if (bar || value) {
            char formatted[48];
            const char* label = card.value;
            if (network) {
                label = panelNetworkStatusText(card.value);
            } else if (memory || uptime) {
                const auto n = strtoul(card.value, nullptr, 10);
                if (memory) snprintf(formatted, sizeof(formatted), "%lu KiB", n / 1024UL);
                else snprintf(formatted, sizeof(formatted), "%02lu:%02lu:%02lu",
                              n / 3600UL, n / 60UL % 60UL, n % 60UL);
                label = formatted;
            } else {
                snprintf(formatted, sizeof(formatted), "%.14s %.12s", card.value, card.unit);
                label = formatted;
            }
            const int y = r.y + r.h * 2 / 3 - (bar ? 18 : 10);
            if (canvas.intersectsRows(y - 6, y + 32)) {
                if (network) {
                    const auto ink = !strcmp(card.value, "connected") ? p.success : p.warning;
                    canvas.circle(left + 8, y + 11, 7, ink, true);
                }
                const int offset = network ? 27 : 0;
                tabletLeft(canvas, left + offset, y, label, right - left - offset, bar ? p.accent : p.text);
            }
            if (bar) {
                const int w = right - left, n = static_cast<int>(w * normalizedValue(card));
                for (int i = 0; i < 5; ++i) {
                    const int h = 8 + 6 * i;
                    const auto color = n * 5 > i * w ? tone : rim;
                    canvas.roundedRect(right - 56 + i*12, cy + 16 - h, 8, h, 4, color, color);
                }
                canvas.roundedRect(left, bottom - 26, w, 10, 5, rim, rim);
                if (n > 0) canvas.roundedRect(left, bottom - 26, n, 10, std::min(5, n/2), p.accent, p.accent);
            }
        } else if (slider) {
            const unsigned level = static_cast<unsigned>(card.numericValue);
            char label[12];
            snprintf(label, sizeof(label), "%u%%", level);
            canvas.roundedRect(right - 74, cy - 20, 84, 40, 20, tint, tint);
            tabletText(canvas, right - 32, cy - 12, label, 78, tone);
            const int x = r.x + 20, y = bottom - 26, width = r.w - 40;
            const int fill = std::min<int>(width, width * level / 100);
            canvas.roundedRect(x, y - 7, width, 14, 7, rim, rim);
            if (fill) canvas.roundedRect(x, y - 7, fill, 14, std::min(fill/2, 7), tone, tone);
            // At 0 and 100 the thumb must stay inside the touch zone, which
            // starts 6 pixels before the track and ends 6 pixels beyond it.
            canvas.roundedRect(x + fill - 6, y - 18, 12, 36, 6, p.card, p.card);
            canvas.roundedRect(x + fill - 4, y - 16, 8, 32, 4, tone, tone);
        } else if (timeout) {
            const unsigned seconds = static_cast<unsigned>(card.numericValue);
            char text[32];
            if (!seconds) snprintf(text, sizeof(text), "永不");
            else if (seconds % 60) snprintf(text, sizeof(text), "%u 秒", seconds);
            else snprintf(text, sizeof(text), "%u 分钟", seconds / 60);
            for (bool next : {false, true}) {
                const auto b = screenSelectButton(r, next);
                const int x = b.x + b.w/2, y = b.y + b.h/2;
                const auto bg = controlPressed(card, b) ? p.accent : tint;
                const auto ink = textOn565(bg);
                canvas.circle(x, y, 21, bg, true);
                canvas.fillRect(x - 9, y - 1, 19, 3, ink);
                if (next) canvas.fillRect(x - 1, y - 9, 3, 19, ink);
                else tabletText(canvas, cx, y - 12, text, r.w - 132, p.text);
            }
        } else if (toggle) {
            const bool on = booleanValue(card.value);
            const int y = r.y + r.h/2 + 20;
            const auto fill = on ? p.accent : p.muted;
            tabletLeft(canvas, left, y - 12, on ? "已开启" : "已关闭", r.w - 150, p.text);
            canvas.roundedRect(right - 84, y - 23, 84, 46, 23, fill, fill);
            canvas.circle(right - (on ? 23 : 61), y, 17, textOn565(fill), true);
        } else {
            // Match actionHitTest exactly, including the 44 px press area.
            const PixelRect b{int16_t(r.x+10), int16_t(r.y+r.h/2-1), int16_t(r.w-20), 44};
            const auto fill = controlPressed(card, b) ? p.accent : tint;
            canvas.roundedRect(b.x, b.y, b.w, b.h, 22, fill, fill);
            tabletText(canvas, cx, b.y + 10, sleep ? "轻触息屏 / 触摸唤醒" : card.value,
                       b.w - 16, textOn565(fill));
        }
        return true;
    }
