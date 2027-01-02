    // Large JC cards only. These are paint operations, never new touch targets.
    void drawTabletCameraIdle(StripeCanvas& canvas, const PixelRect& image,
                              const Palette& p, const char* caption) const {
        const int cx = image.x + image.w / 2, cy = image.y + image.h / 2;
        const int lensY = cy - 36;
        const auto backdrop = blend565(p.background, p.card, 135);
        const auto guide = blend565(p.accent, backdrop, 153);
        canvas.roundedRect(image.x, image.y, image.w, image.h, 24, backdrop, p.cardBorder);

        // Round the four small finder corners without painting a full frame.
        for (int side : {-1, 1}) {
            for (int end : {-1, 1}) {
                const int x = side < 0 ? image.x + 40 : image.x + image.w - 41;
                const int y = end < 0 ? image.y + 40 : image.y + image.h - 41;
                if (!canvas.intersectsRows(y - 23, y + 24)) continue;
                canvas.roundedRect(x - (side > 0 ? 22 : 1), y + end * 14 - 2, 24, 4, 2, guide, guide);
                canvas.roundedRect(x + side * 14 - 2, y - (end > 0 ? 22 : 1), 4, 24, 2, guide, guide);
                for (int j = 0; j <= 16; ++j) {
                    if (!canvas.intersectsRows(y + end * j, y + end * j + 1)) continue;
                    for (int i = 0; i <= 16; ++i) {
                        const int d = i * i + j * j;
                        if (d <= 121 || d >= 256) continue;
                        const int a = std::min(255, std::min((d - 121) * 12, (256 - d) * 9));
                        canvas.pixel(x + side * i, y + end * j, blend565(guide, backdrop, a));
                    }
                }
            }
        }
        if (canvas.intersectsRows(lensY - 74, lensY + 73)) {
            constexpr auto navy = rgb565(10, 27, 53);
            constexpr auto mint = rgb565(126, 241, 224);
            constexpr auto blue = rgb565(74, 154, 239);
            constexpr auto ice = rgb565(215, 255, 249);
            const auto edge = blend565(blue, p.accent, 148);
            const auto light = blend565(mint, p.accent, 183);
            const auto shell = blend565(p.accent, mint, 171);
            // A pair of overlapping tinted shapes behind the camera keeps
            // the empty preview distinct from a photograph or a live feed.
            const auto left = blend565(mint, backdrop, 25);
            const auto right = blend565(blue, backdrop, 43);
            canvas.circle(cx - 71, lensY + 10, 62, left, true);
            canvas.circle(cx + 62, lensY - 10, 64, right, true);
            canvas.circle(cx - 125, lensY - 46, 6, guide, true);
            canvas.circle(cx + 121, lensY + 43, 4, blue, true);
            canvas.roundedRect(cx - 91, lensY - 42, 182, 104, 27, p.background, p.background);
            canvas.roundedRect(cx - 40, lensY - 71, 80, 42, 18, edge, light);
            canvas.roundedRect(cx - 69, lensY - 57, 22, 14, 6, light, ice);
            canvas.roundedRect(cx - 91, lensY - 49, 182, 103, 24, edge, edge);
            canvas.roundedRect(cx - 91, lensY - 49, 182, 96, 24, shell, light);
            canvas.roundedRect(cx - 67, lensY - 46, 43, 3, 1, ice, ice);
            canvas.roundedRect(cx + 53, lensY - 35, 24, 13, 6, navy, navy);
            canvas.roundedRect(cx + 56, lensY - 32, 18, 6, 3, ice, ice);
            canvas.circle(cx - 65, lensY - 27, 5, navy, true);
            canvas.circle(cx - 66, lensY - 28, 2, blue, true);

            // A single pass across the lens. Light strikes the upper left
            // bevel and reflects back from the opposite side of the glass.
            canvas.circle(cx + 2, lensY + 4, 51, blend565(navy, shell, 112), true);
            for (int y = -51; y <= 51; ++y) {
                if (!canvas.intersectsRows(lensY + y, lensY + y + 1)) continue;
                for (int x = -51; x <= 51; ++x) {
                    const int d = x * x + y * y;
                    if (d > 51 * 51) continue;
                    const int shade = 128 - x - 2 * y;
                    uint16_t ink;
                    if (d >= 46 * 46) ink = blend565(ice, edge, shade);
                    else if (d >= 40 * 40) ink = navy;
                    else if (d >= 36 * 36) ink = blend565(blue, navy, 255 - shade);
                    else if (d >= 31 * 31) ink = navy;
                    else if (d >= 26 * 26) ink = blend565(mint, blue, shade);
                    else if (d >= 18 * 18) ink = rgb565(72, 73, 166);
                    else ink = blend565(rgb565(43, 36, 111), navy, d / 2);
                    canvas.pixel(cx + x, lensY + y, ink);
                }
            }
            canvas.circle(cx - 12, lensY - 14, 9, mint, true);
            canvas.circle(cx - 14, lensY - 17, 5, ice, true);
            canvas.circle(cx + 12, lensY + 12, 5, rgb565(187, 211, 255), true);
            canvas.circle(cx + 4, lensY + 18, 2, ice, true);
        }
        tabletText(canvas, cx, cy + 45, caption, image.w - 32, p.text);
        tabletText(canvas, cx, cy + 85, "点右侧的拍照或监控开启镜头", image.w - 32, p.muted);
    }

#if FASTBEE_ENABLE_VOICE_CHAT
    void drawTabletVoiceIdle(StripeCanvas& canvas, const PixelRect& body, const Palette& p) const {
        const int cx = body.x + body.w / 2, cy = body.y + body.h / 2;
        const int orbY = cy - 37;
        const int radius = std::min(104, body.h / 2 - 39);
        constexpr auto aqua = rgb565(67, 244, 222);
        constexpr auto blue = rgb565(73, 117, 247);
        constexpr auto violet = rgb565(174, 102, 255);
        constexpr auto white = rgb565(243, 255, 255);
        // Compute the falloff factor once per stripe, with fixed-point
        // sampling in the same coordinates regardless of the stripe height.
        const int falloff = (1 << 20) / (radius * radius - 64 * 64);
        const auto halo = [&](int distance) {
            const int strength = ((radius * radius - distance) * falloff) >> 12;
            return blend565(blue, p.card, (strength * strength) >> 10);
        };
        const auto innerGlow = halo(64 * 64);
        const auto dark = blend565(blue, violet, 150);
        for (int y = -radius; y <= radius; ++y) {
            if (!canvas.intersectsRows(orbY + y, orbY + y + 1)) continue;
            // Both halo edges use the same squared distance. Skip the
            // center here so no pixel in the solid orb gets shaded twice.
            for (int x = radius; x > 0; --x) {
                const int d = x * x + y * y;
                if (d < 64 * 64) break;
                if (d >= radius * radius) continue;
                const auto color = halo(d);
                canvas.pixel(cx - x, orbY + y, color);
                canvas.pixel(cx + x, orbY + y, color);
            }
            if (std::abs(y) >= 64) {
                canvas.pixel(cx, orbY + y, halo(y * y));
                continue;
            }
            for (int x = -63; x <= 63; ++x) {
                const int d = x * x + y * y;
                if (d >= 64 * 64) continue;
                const int diagonal = x + y;
                auto ink = diagonal < 0 ? blend565(aqua, blue, std::min(255, -3 * diagonal))
                                        : blend565(violet, blue, std::min(255, 3 * diagonal));
                // Off-axis highlights give the glass a soft, convex face.
                const int gloss = (x + 19) * (x + 19) + (y + 46) * (y + 46);
                const int bounce = (x - 28) * (x - 28) + (y - 48) * (y - 48);
                if (gloss < 48 * 48) ink = blend565(white, ink, (48 * 48 - gloss) / 21);
                if (bounce < 38 * 38) ink = blend565(rgb565(246, 162, 255), ink, (38 * 38 - bounce) / 9);
                if (d > 61 * 61) ink = blend565(white, ink, (d - 61 * 61) / 4);
                if (d > 63 * 63) ink = blend565(ink, innerGlow, (64 * 64 - d) * 2);
                canvas.pixel(cx + x, orbY + y, ink);
            }
        }
        // Fixed voice mark, not a microphone level meter.
        constexpr int heights[] = {22, 46, 68, 38, 20};
        for (int i = 0; i < 5; ++i) {
            const int x = cx + (i - 2) * 16 - 5, y = orbY - heights[i] / 2;
            canvas.roundedRect(x, y + 2, 10, heights[i], 5, dark, dark);
            canvas.roundedRect(x, y, 10, heights[i], 5, white, white);
        }
        const auto sparkle = [&](int x, int y, int radius, uint16_t color) {
            for (int i = -radius; i <= radius; ++i) {
                const int k = radius - std::abs(i);
                const int w = k * k * k / (radius * radius);
                canvas.fillRect(x - w, y + i, 2 * w + 1, 1, color);
            }
        };
        sparkle(cx + 83, orbY - 45, 13, aqua);
        sparkle(cx - 88, orbY + 31, 9, rgb565(199, 169, 255));
        canvas.circle(cx + 100, orbY - 26, 3, white, true);
        canvas.circle(cx - 76, orbY - 34, 4, aqua, true);
        const bool learned = *_wakeWord != 0;
        const char* hint = body.w >= 500 ? "看到「录音中」再说话，松开上传，移出取消" : "松开上传，移出取消";
        if (learned) hint = _handsFreeEnabled ? "听到「我在」后提问" : "开启免提后，听到「我在」即可提问";
        tabletText(canvas, cx, cy + 47, learned ? _wakeWord : "想聊点什么？", body.w, p.text);
        tabletText(canvas, cx, cy + 87, hint, body.w, p.muted);
    }

    void drawTabletVoiceButton(StripeCanvas& canvas, const PixelRect& button, const Palette& p,
                               const char* label, bool pressed) const {
        const int cx = button.x + button.w / 2, cy = button.y + button.h / 2;
        const auto fill = pressed ? blend565(p.text, p.accent, 76) : p.accent;
        const auto rim = blend565(0xffff, fill, pressed ? 36 : 106);
        const auto edge = blend565(p.card, fill, pressed ? 22 : 68);
        const auto ink = textOn565(fill);
        const int lift = pressed ? 0 : 3;
        canvas.roundedRect(button.x, button.y, button.w, button.h, button.h / 2, edge, edge);
        canvas.roundedRect(button.x, button.y, button.w, button.h - lift, (button.h - lift) / 2, fill, rim);
        const char* cursor = label;
        const int width = canvas.lineWidth(cursor, button.w - 84, 2);
        const int markX = cx - (width + 14) / 2;
        const int markY = cy - lift / 2;
        const auto disc = blend565(ink, fill, pressed ? 64 : 35);
        canvas.circle(markX, markY, 23, disc, true);
        drawMicrophone(canvas, markX, markY, ink);
        tabletText(canvas, cx + 30, markY - 12, label, button.w - 84, ink);
    }
#endif
