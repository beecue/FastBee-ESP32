// Included only after the native manager. Use the production stripe renderer
// and U8g2 glyph engine with a host-owned framebuffer and no physical backend.
#undef malloc
#undef free
#include <u8g2.h>
#include "screen/ScreenPixelFormat.h"

extern "C" void u8x8_cad_vsendf(u8x8_t*, const char*, va_list) { std::abort(); }
extern "C" void u8x8_Setup(u8x8_t*, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb) { std::abort(); }
extern "C" uint8_t u8x8_d_null_cb(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_cad_empty(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_DrawTile(u8x8_t*, uint8_t, uint8_t, uint8_t, uint8_t*) { std::abort(); }

static size_t heap_caps_get_total_size(uint32_t) { return ESP.getPsramSize(); }
// Model the remaining external heap after the required pixel stripe is live.
static size_t jcFreePsram(uint32_t caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return ESP.getFreePsram();
}
static void* heap_caps_malloc(size_t bytes, uint32_t) { return fastbeeMockMalloc(bytes); }
static void heap_caps_free(void* ptr) { fastbeeMockFree(ptr); }
static tm* unavailableLocaltime(const time_t*, tm*) { return nullptr; }
// The ordinary fixtures intentionally have no usable wall clock.
static const tm* tabletClockSample = nullptr;
static tm* rasterLocaltime(const time_t* now, tm* out) {
    if (!tabletClockSample) return unavailableLocaltime(now, out);
    *out = *tabletClockSample;
    return out;
}
using std::isfinite;
#define ARDUINO_ARCH_ESP32 1
#define localtime_r rasterLocaltime
#define heap_caps_get_free_size jcFreePsram
#include "screen/StripeRenderer.cpp"
#undef heap_caps_get_free_size
#undef localtime_r
#undef ARDUINO_ARCH_ESP32

namespace {
using namespace FastBee::Screen;

struct JcMemoryDisplay final : IDisplayBackend {
    std::vector<uint16_t> pixels = std::vector<uint16_t>(1024 * 600);
    unsigned rows = 0;
    bool failTransfer = false;
    bool begin(const DisplayConfigParams&, String&) override { std::abort(); }
    void end() override {}
    bool ready() const override { return true; }
    DisplayCapabilities capabilities() const override { return {1024, 600}; }
    bool pushPixels(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                    const uint16_t* rgb, size_t count) override {
        assert(x == 0 && y == rows && w == 1024 && h && y + h <= 600 && count == size_t(w) * h);
        if (failTransfer && y > 0) return false;
        std::copy_n(rgb, count, pixels.begin() + y * w);
        rows += h;
        return true;
    }
    bool fill(uint16_t) override { std::abort(); }
    bool setBrightness(uint8_t) override { std::abort(); }
    bool setSleep(bool) override { std::abort(); }
    bool setBuzzer(bool) override { std::abort(); }
};

DisplayConfigParams jcRasterDisplay(uint8_t lines) {
    PeripheralConfig peripheral;
    initializeDisplayDefaults(peripheral);
    auto& display = peripheral.params.display;
    strcpy(display.backend, "dsi");
    strcpy(display.driver, "jd9165");
    strcpy(display.touchBackend, "gt911");
    display.width = 1024;
    display.height = 600;
    display.rst = 5;
    display.backlight = 23;
    display.touchSda = 7;
    display.touchScl = 8;
    display.i2cFrequency = 100000;
    display.bufferLines = lines;
    assert(display.matchesJcBoard());
    return display;
}

std::vector<uint16_t> renderStripes(const ScreenPanelSnapshot& snapshot, uint8_t lines,
                                    bool preview = false, bool cached = true) {
    const auto display = jcRasterDisplay(lines);
    JcMemoryDisplay memory;
    StripeRenderer renderer;
    String error;
    assert(renderer.begin(&memory, display, error));
    const size_t metadata = ((600U + lines - 1U) / lines) * sizeof(StripeChangeCache::Entry);
    assert(renderer.bufferBytes() == 1024U * lines * sizeof(uint16_t) + (cached ? metadata : 0));
#if FASTBEE_JC_V3_APP
    memory.failTransfer = true;
    assert(!renderer.renderJcBootPage() && memory.rows == lines);
    memory.failTransfer = false;
    memory.rows = 0;
    assert(renderer.renderJcBootPage() && memory.rows == 600);
    assert(std::count(memory.pixels.begin(), memory.pixels.end(), 0xFFFF) > 100);
    assert(std::count(memory.pixels.begin(), memory.pixels.end(), 0x5F3B) > 100);
    static const auto bootFrame = memory.pixels;
    assert(memory.pixels == bootFrame);
    memory.rows = 0;
#endif
    if (preview && snapshot.photoWidth == 180) {
        assert(renderer.editHit(snapshot,208,80)==0);
        auto& edit = renderer.editor;
        edit.begin(snapshot.revision,snapshot.activePageIndex,0,208,80);
        assert(renderer.dragEdit(snapshot,179,280,-1,120) && edit.positioned);
        assert(!edit.input(true,-1,false) && !edit.input(false,-1,false) && edit.canSave());
    } else if (preview) {
        // The persisted photo fixture has already exchanged slots 0 and 1.
        assert(renderer.editHit(snapshot, 208, 250) == 1 && renderer.editHit(snapshot, 408, 250) == 0);
        renderer.editor.begin(snapshot.revision, snapshot.activePageIndex, 0);
        assert(!renderer.editor.input(true, 1, false) && !renderer.editor.input(false, 1, false));
        assert(renderer.editor.canSave());
    }
    assert(renderer.render(snapshot, "", error) && memory.rows == 600);
    const auto& page = snapshot.pages[snapshot.activePageIndex];
#if FASTBEE_JC_V3_APP && FASTBEE_ENABLE_VOICE_CHAT
    if (!strcmp(page.id, "voice")) {
        using Phase = FastBee::AudioService::VoicePhase;
        FastBee::AudioService audio;
        const auto& card = snapshot.cards[page.firstCard];
        const auto bounds = renderer.cardBounds(snapshot, card);
        const auto actionY = bounds.y + bounds.h - 52;
        assert(renderer.needsVoiceAddress() && renderer.hitTest(snapshot, 512, actionY) < 0);
        const auto offline = memory.pixels;
        assert(renderer.updateVoiceAddress("192.0.2.10"));
        static std::vector<std::vector<uint16_t>> reference;
        size_t step = 0;
        for (auto phase : {Phase::Disabled, Phase::Unpaired, Phase::CameraBusy, Phase::Ready,
                           Phase::Recording, Phase::Sending, Phase::Stopped, Phase::Speaking, Phase::Disabled}) {
            audio.phase = phase;
            renderer.updateVoice(audio);
            assert(renderer.needsVoiceAddress() == (phase == Phase::Unpaired || phase == Phase::Disabled));
            assert(renderer.voiceCanStop() == (phase == Phase::Sending || phase == Phase::Speaking));
            const bool clickable = renderer.voiceCanStop() || phase == Phase::Recording || phase == Phase::Ready;
            assert(renderer.hitTest(snapshot, 512, actionY) == (clickable ? int(page.firstCard) : -1));
            assert(renderer.hitTest(snapshot, 512, bounds.y + 20) < 0);
            assert(renderer.hitTest(snapshot, bounds.x + 4, actionY) < 0);
            renderer.invalidate();
            memory.rows = 0;
            assert(renderer.render(snapshot, "", error) && memory.rows == 600 && memory.pixels != offline);
            if (step == reference.size()) reference.push_back(memory.pixels);
            assert(reference[step] == memory.pixels);
            if (step) assert(reference[step - 1] != memory.pixels);
            ++step;
        }
        assert(reference.front() == reference.back());
    }
#endif
#if FASTBEE_JC_V3_APP
    if (!strcmp(page.id, "media")) {
        const int index = page.firstCard;
        const auto& card = snapshot.cards[index];
        assert(!strcmp(card.systemActionId, "jc-snapshot"));
        const auto bounds = renderer.cardBounds(snapshot, card);
        using namespace FastBee::Camera::JcStill;
        const StripeRenderer::StillLayout layout(bounds);
        const auto target = [&](const auto& b) {
            return renderer.tapTarget(snapshot, b.x + b.w / 2, b.y + b.h / 2, "");
        };
        assert(layout.wide && !target(layout.image));
        const int capture = target(layout.shutter);
        const int monitor = target(layout.other);
        assert(monitor && monitor != capture);
        assert(capture > 0 && renderer.hitTest(snapshot, 512, 150) != index);
        assert(renderer.hitTest(snapshot, layout.shutter.x + 8, layout.shutter.y + 8) == index);
        mainButton = Button::None;
        altButton = Button::Cancel;
        const int cancel = target(layout.other);
        assert(cancel && cancel != capture && !target(layout.shutter) && !target(layout.image));
        mainButton = Button::Retake;
        altButton = Button::Clear;
        assert(target(layout.shutter) && target(layout.shutter) != capture);
        assert(target(layout.other) && target(layout.other) != cancel && !target(layout.image));
        const auto original = memory.pixels;
        renderer.invalidate();
        memory.rows = 0;
        assert(renderer.render(snapshot, "", error) && memory.rows && original != memory.pixels);
        const StripeRenderer::StillLayout small({0, 0, 288, 144});
        assert(!small.wide && small.shutter.h >= 44 && small.other.h >= 44);
        assert(small.hit(216, 110) == Button::Retake && small.hit(72, 110) == Button::Clear);
        assert(small.hit(144, 110) == Button::None && small.hit(144, 32) == Button::None);
        mainButton = Button::Share;
        altButton = Button::Stop;
        const int share = target(layout.shutter);
        const int stop = target(layout.other);
        assert(share && stop && share != capture && share != monitor && stop != monitor && share != stop);
        assert(!target(layout.image) && small.hit(216, 110) == Button::Share && small.hit(72, 110) == Button::Stop);
        for (unsigned y = 0; y < previewHeight; ++y)
            std::fill_n(monitorFrame + y * previewWidth, previewWidth, y < previewHeight / 2 ? 0xf800 : 0x07e0);
        renderer.invalidate();
        memory.rows = 0;
        assert(renderer.render(snapshot, "", error) && memory.rows);
        const auto& view = layout.image;
        const auto middle = (view.y + view.h / 2) * 1024 + view.x + view.w / 2;
        assert(memory.pixels[middle - 8 * 1024] == 0xf800 && memory.pixels[middle + 8 * 1024] == 0x07e0);
        static const auto localPixels = memory.pixels;
        assert(memory.pixels == localPixels);
        mainButton = Button::Unshare;
        assert(target(layout.shutter) != share && target(layout.other) == stop && !target(layout.image));
        assert(small.hit(216, 110) == Button::Unshare && small.hit(72, 110) == Button::Stop);
        renderer.invalidate();
        memory.rows = 0;
        assert(renderer.render(snapshot, "", error) && memory.rows && memory.pixels != localPixels);
        static const auto sharedPixels = memory.pixels;
        assert(memory.pixels == sharedPixels);
        mainButton = Button::Capture;
        altButton = Button::Monitor;
        assert(small.hit(216, 110) == Button::Capture && small.hit(72, 110) == Button::Monitor);
        renderer.invalidate();
        memory.rows = 0;
        assert(renderer.render(snapshot, "", error) && memory.pixels == original);
        assert(renderer.hitTest(snapshot, bounds.x - 1, 150) != index);
        assert(renderer.hitTest(snapshot, 512, bounds.y + bounds.h) != index);
        assert(renderer.hitTest(snapshot, 512, 585) != index);
    }
#endif
    if (!strcmp(page.id, "apps") && !strcmp(page.backgroundPresetId, "lake")) {
        // Physical coordinates from the edited 1024x600 fixture, independent
        // of the production rectangle mapper. Exercise the title and icon.
        for (const int y : {75, 125}) {
            const int hit = renderer.hitTest(snapshot, 96, y);
            assert(hit == page.firstCard && !strcmp(snapshot.cards[hit].targetPageId, "media"));
        }
        assert(renderer.hitTest(snapshot, 208, 265) == -1); // old rectangle
        const int hit = renderer.hitTest(snapshot, 408, 265);
        assert(hit == page.firstCard + 1 && !strcmp(snapshot.cards[hit].targetPageId, "display"));
        assert(renderer.hitTest(snapshot, 96, 585) == -1); // navigation bar
    }
    // Each frame starts at y=0. A cached repeat sends no rows, while a
    // renderer without the optional cache must resend all 600 in order.
    memory.rows = 0;
    assert(renderer.render(snapshot, "", error) && memory.rows == (cached ? 0U : 600U));
    return std::move(memory.pixels);
}

#if FASTBEE_JC_V3_APP && FASTBEE_ENABLE_VOICE_CHAT
void checkJcTablet(const ScreenPanelSnapshot& starter) {
    // The smooth label atlas is a small opt-in subset. A custom label must
    // fall back atomically, never leaving half a word in the stripe buffer.
    {
        const auto words = sizeof(kJcLabelCoverage) / sizeof(kJcLabelCoverage[0]);
        unsigned previous = 0;
        for (const auto& g : kJcLabelGlyphs) {
            assert(g.code > previous && g.advance > 0 && jcLabelGlyph(g.code) == &g);
            assert(g.offset + (g.width + 7U) / 8U * g.height <= words);
            previous = g.code;
        }
        std::array<uint16_t, 96 * 32 + 2> buffer{};
        StripeCanvas canvas(buffer.data() + 1, 96, 32, 0, 32);
        assert(!canvas.tabletLabel(0, 0, "网络Ω", 96, 0xffff));
        assert(!canvas.tabletLabel(0, 0, "摄像头监控", 96, 0xffff));
        assert(std::all_of(buffer.begin(), buffer.end(), [](uint16_t p) { return !p; }));
        assert(canvas.tabletLabel(48, 2, "AI 语音", 96, 0xffff, true));
        assert(std::any_of(buffer.begin(), buffer.end(), [](uint16_t p) { return p && p != 0xffff; }));
        assert(canvas.tabletLabel(-10, -8, "时间", 96, 0xffff));
        assert(canvas.tabletLabel(92, 20, "监控", 96, 0xffff));
        assert(buffer.front() == 0 && buffer.back() == 0);
        // Keep the full-sized edit, privacy and recording labels within their controls.
        std::vector<uint16_t> pixels(512 * 32);
        StripeCanvas labels(pixels.data(), 512, 32, 0, 32);
        for (auto title : {"更多", "取消", "保存", "局域网共享 60 秒", "本机监控 60 秒", "HTTP 未加密",
                           "同网登录用户可看", "还剩 5 秒", "移出按钮可取消", "松手上传", "正在等待回答"}) {
            std::fill(pixels.begin(), pixels.end(), 0);
            assert(labels.tabletLabel(256, 2, title, 204, 0xffff, true));
            assert(std::count_if(pixels.begin(), pixels.end(), [](uint16_t px) { return px; }) > 80);
        }
        for (auto hint : {"点保存交换位置", "点保存确认移动", "拖到空白处或另一个图标上",
                          "布局已变更，请点取消", "保存失败，可重新保存", "无法放在这里，请拖到空白处"})
            assert(labels.tabletLabel(256, 2, hint, 488, 0xffff, true));
    }
    // Borrow only immutable history/series slices from the six-page fixture.
    // Keep storage order different from the five physical navigation targets.
    assert(starter.pageCount == 6 && !strcmp(starter.pages[4].id, "apps"));
    const auto heapBefore = __fastbeeMockHeapUsed;
    ScreenPanelSnapshot s;
    ScreenPanelPageSnapshot pages[5]{};
    ScreenPanelCardSnapshot cards[ScreenPanelSnapshot::MAX_CARDS]{};
    s.pages = {pages, 5};
    s.pageCount = s.bottomNavCount = 5;
    strcpy(s.homePageId, "apps");
    strcpy(s.themeId, "dark");
    strcpy(s.backgroundPresetId, "solid");
    const char* ids[] = {"apps", "health", "display", "media", "voice"};
    const int order[] = {3, 0, 1, 2, 4};
    const auto accent = rgb565(81, 220, 210);
    for (int i = 0; i < 5; ++i) {
        strcpy(s.bottomNavPageIds[i].data(), ids[i]);
        auto& page = pages[i] = starter.pages[i + 1];
        strcpy(page.themeId, "dark");
        strcpy(page.backgroundPresetId, "solid");
        page.palette.accent = accent;
        page.palette.mask |= ScreenPanelPalette::ACCENT;
        const auto first = page.firstCard;
        page.firstCard = s.cardCount;
        if (i != 3) {
            for (unsigned j = 0; j < page.cardCount; ++j)
                cards[s.cardCount++] = starter.cards[first + j];
            continue;
        }
        // Drop the old desk shortcut. Its non-interactive widgets now share
        // this canvas with four movable launchers.
        assert(page.cardCount == 5 && !strcmp(starter.cards[first].targetPageId, "desk"));
        for (unsigned j = 0; j < 4; ++j) {
            auto& icon = cards[s.cardCount++] = starter.cards[first + j + 1];
            assert(!strcmp(icon.targetPageId, ids[j + 1]));
            icon.rect = {uint16_t(400 + j % 2 * 328), uint16_t(80 + j / 2 * 272), 216, 168};
            if (j == 2) strcpy(icon.iconId, "app-control");
        }
        for (unsigned j = 0; j < 2; ++j) {
            auto& widget = cards[s.cardCount++] = starter.cards[starter.pages[0].firstCard + j];
            strcpy(widget.pageId, page.id);
            widget.rect = j ? ScreenPanelRect{24, 400, 320, 176} : ScreenPanelRect{24, 24, 320, 360};
        }
        page.cardCount = 6;
    }
    s.cards = {cards, s.cardCount};
    auto& home = pages[3];
    const auto first = home.firstCard;
    assert(cards[first + 4].kind == ScreenCardKind::CLOCK && cards[first + 5].kind == ScreenCardKind::DATA);
    auto& network = cards[first + 5];
    network.visualType = ScreenVisualType::VALUE;
    network.quality = ScreenValueQuality::GOOD;
    network.error[0] = 0;
    strcpy(network.value, "connected");
    cards[pages[2].firstCard].error[0] = 0; // Idle synthetic camera.
    cards[pages[4].firstCard].rect = {24, 24, 640, 552};
    tm sample{};
    sample.tm_hour = 8;
    sample.tm_min = 49;
    sample.tm_mon = 5;
    sample.tm_mday = 12;
    sample.tm_wday = 3;
    tabletClockSample = &sample;

    enum class Drag { None, Swap, Block };
    const auto frame = [&](uint8_t lines, Drag drag = Drag::None) {
        JcMemoryDisplay memory;
        StripeRenderer renderer;
        String error;
        assert(renderer.begin(&memory, jcRasterDisplay(lines), error));
        if (s.activePageIndex == 4) {
            FastBee::AudioService audio;
            audio.phase = FastBee::AudioService::VoicePhase::Bound;
            renderer.updateVoice(audio);
        }
        if (drag != Drag::None) {
            assert(s.activePageIndex == 3 && renderer.editHit(s, 508, 126) == 0);
            assert(renderer.editHit(s, 184, 179) < 0 && renderer.editHit(s, 184, 410) < 0);
            auto& edit = renderer.editor;
            edit.begin(s.revision, 3, 0, 508, 126);
            const int x = drag == Drag::Swap ? 836 : 184;
            const int target = renderer.editHit(s, x, 126);
            assert(renderer.dragEdit(s, x, 126, target, 100));
            assert(!edit.input(true, target, false) && !edit.input(false, target, false));
            assert(edit.blocked == (drag == Drag::Block) && edit.canSave() == (drag == Drag::Swap));
            assert(edit.target == (drag == Drag::Swap ? 1 : DesktopEditor::NO_ICON));
        }
        assert(renderer.render(s, "", error) && memory.rows == 600);
        if (drag == Drag::None && s.pageCount == 5) {
            const int edge[] = {0, 205, 410, 615, 820, 1024};
            for (int tab = 0; tab < 5; ++tab) {
                assert(renderer.pageNavigationHit(s, edge[tab], 532) == tab);
                assert(renderer.pageNavigationHit(s, edge[tab + 1] - 1, 595) == tab);
            }
            assert(renderer.pageNavigationHit(s, 0, 531) == -1 && renderer.pageNavigationHit(s, 0, 596) == -1);
            if (!strcmp(s.homePageId, "apps") && !strcmp(pages[4].id, "voice"))
                for (int tab = 0; tab < 5; ++tab) assert(renderer.navigationPageIndex(s, tab) == order[tab]);
            if (s.activePageIndex == 4) {
                assert(renderer.hitTest(s, 344, 455) == pages[4].firstCard);
                assert(renderer.hitTest(s, 344, 185) == -1);
            }
            if (s.activePageIndex == 2) {
                assert(renderer.hitTest(s, 396, 150) == -1);
                assert(renderer.hitTest(s, 884, 182) == pages[2].firstCard);
            }
        }
        memory.rows = 0;
        assert(renderer.render(s, "", error) && !memory.rows);
        return std::move(memory.pixels);
    };
    const char* titles[] = {"中控首页", "运行状态", "屏幕设置", "摄像头监控", "AI 语音"};
    for (int i = 0; i < 5; ++i) strcpy(pages[order[i]].title, titles[i]);
    // Probe the low-tint pill outside the single row of icons and text.
    const int dock[] = {102, 307, 512, 717, 922};
    const auto navPixel = [&](int tab) { return 545 * 1024 + dock[tab] + 25; };
    const auto surface = [&]() {
        auto p = paletteFor("dark");
        applyPanelPalette(p, pages[s.activePageIndex].palette);
        return blend565(p.card, p.background, 196);
    };
    const auto selected = [&]() { return blend565(accent, surface(), 44); };
    for (int tab = 0; tab < 5; ++tab) {
        s.activePageIndex = order[tab];
        const auto pixels = frame(16);
        assert(pixels == frame(7));
        for (int i = 0; i < 5; ++i) {
            assert(pixels[navPixel(i)] == (tab == i ? selected() : surface()));
            assert(pixels[564 * 1024 + dock[i] - 98] == surface());
        }
        int width = 0;
        for (const char* t = titles[tab]; *t;) {
            const auto* glyph = jcLabelGlyph(decodeUtf8(t));
            assert(glyph);
            width += glyph->advance;
        }
        const int left = dock[tab] - (width + 34) / 2;
        int symbolInk = 0, titleInk = 0;
        for (int y = 552; y < 576; ++y) {
            const auto row = pixels.begin() + y * 1024 + left;
            symbolInk += std::count(row, row + 24, accent);
            assert(std::count(row + 25, row + 32, selected()) == 7);
            titleInk += std::count(row + 34, row + 34 + width, accent);
        }
        assert(symbolInk > 12 && titleInk > 24);
        // Idle lens glass and the wave inside the voice orb must both render.
        if (tab == 3) assert(std::count(pixels.begin(), pixels.end(), rgb565(72, 73, 166)) > 100);
        if (tab == 4) assert(std::count(pixels.begin(), pixels.end(), rgb565(243, 255, 255)) > 1000);
    }
    s.activePageIndex = 3;
    const auto normal = frame(16);
    assert(normal == frame(1));
    {
        // The original five pins remain pixel-identical when explicitly
        // selected. Fewer pins leave the full-width footer interactive.
        assert(!s.compactNavigation);
        s.compactNavigation = true;
        assert(frame(16) == normal);
        const auto compact = [&](uint8_t lines, uint8_t count) {
            JcMemoryDisplay memory;
            StripeRenderer renderer;
            String error;
            assert(renderer.begin(&memory, jcRasterDisplay(lines), error));
            assert(renderer.navigationCount(s) == count);
            for (int x = 0; x < 1024; ++x) {
                const int tab = x * count / 1024;
                assert(renderer.pageNavigationHit(s,x,532) == tab);
                assert(renderer.pageNavigationHit(s,x,595) == tab);
                assert(renderer.tapTarget(s,x,564,"") == 0x1000 + tab);
                assert(renderer.navigationPageIndex(s,tab) == (tab == count - 1 ? -2 : order[tab]));
            }
            assert(renderer.navigationPageIndex(s,count) == -1);
            assert(renderer.pageNavigationHit(s,0,531) == -1 && renderer.pageNavigationHit(s,1023,596) == -1);
            const auto paint = [&]() {
                renderer.invalidate();
                memory.rows = 0;
                assert(renderer.render(s, "", error) && memory.rows == 600);
                memory.rows = 0;
                assert(renderer.render(s, "", error) && !memory.rows);
            };
            paint();
            const auto pinned = memory.pixels;
            const int homeX = (1024 + count - 1) / count / 2;
            const int moreX = (1024 + ((count - 1) * 1024 + count - 1) / count) / 2;
            const int firstProbe = 545 * 1024 + homeX, lastProbe = 545 * 1024 + moreX;
            assert(pinned[firstProbe] == selected() && pinned[lastProbe] == surface());
            assert(std::equal(pinned.begin(),pinned.begin()+528*1024,normal.begin()));
            if (count == 2) {
                assert(pinned[564*1024 + 145] == surface() && pinned[564*1024 + 146] == selected());
                assert(pinned[564*1024 + 365] == selected() && pinned[564*1024 + 366] == surface());
            }
            renderer.toggleNavigation();
            paint();
            assert(memory.pixels[firstProbe] == surface() && memory.pixels[lastProbe] == selected());
            const auto opened = memory.pixels;
            int symbolInk = 0, textInk = 0;
            for (int y = 552; y < 576; ++y) {
                const auto row = memory.pixels.begin() + y * 1024 + moreX;
                symbolInk += std::count(row - 42, row - 16, accent);
                textInk += std::count(row - 4, row + 44, accent);
            }
            assert(symbolInk > 80 && textInk > 24);
            for (int i = 0; i < 5; ++i) {
                const auto r = renderer.pageMenuRect(i);
                assert(renderer.pageMenuHit(s,r.x+r.w/2,r.y+r.h/2) == i);
                assert(renderer.tapTarget(s,r.x+r.w/2,r.y+r.h/2,"") == 0x1100 + i);
                assert(renderer.hitTest(s,r.x+r.w/2,r.y+r.h/2) == -1);
            }
            assert(renderer.homeHitTest(s,homeX,564));
            renderer.closeNavigation();
            s.activePageIndex = 4; // Voice is outside all of these pinned sets.
            paint();
            assert(memory.pixels[lastProbe] == selected() && memory.pixels[firstProbe] == surface());
            s.activePageIndex = 3;
            paint();
            assert(memory.pixels == pinned && !renderer.navigationOpen());
            return std::make_pair(pinned, opened);
        };
        for (uint8_t count = 2; count <= 5; ++count) {
            s.bottomNavCount = count - 1;
            const auto views = compact(16,count);
            assert(compact(7,count) == views);
        }
        s.compactNavigation = false;
        s.bottomNavCount = 5;
        assert(frame(16) == normal);
    }
    {
        // Six 22 px glyphs fit only without a symbol. Verify the centered
        // text pixel for pixel, then require exactly the same prefix and
        // a three-dot suffix when the full title exceeds the slot.
        strcpy(home.title, "中控首页设置");
        const auto compact = frame(16);
        assert(compact == frame(7));
        std::array<uint16_t, 160 * 24> buffer;
        StripeCanvas ref(buffer.data(), 160, 24, 0, 24);
        buffer.fill(selected());
        assert(ref.tabletLabel(80, 0, home.title, 160, accent, true));
        const auto checkTitle = [&](const std::vector<uint16_t>& image) {
            for (int y = 0; y < 24; ++y) {
                const auto row = buffer.begin() + y * 160;
                assert(std::equal(row, row + 160, image.begin() + (552 + y) * 1024 + dock[0] - 80));
            }
        };
        checkTitle(compact);
        strcpy(home.title, "中控首页设置运行状态");
        const auto clipped = frame(16);
        assert(clipped == frame(1));
        buffer.fill(selected());
        assert(ref.tabletLabel(4, 0, "中控首页设置", 132, accent));
        for (int x : {140, 146, 152}) ref.circle(x, 18, 2, accent, true);
        checkTitle(clipped);
        strcpy(home.title, "自定义运行状态屏幕设置");
        const auto custom = frame(16);
        assert(custom == frame(7) && custom != clipped);
        for (int y = 528; y < 600; ++y) {
            const auto row = normal.begin() + y * 1024;
            assert(std::equal(row + 205, row + 1024, custom.begin() + y * 1024 + 205));
        }
        strcpy(home.title, titles[0]);
        home.palette.accent = surface();
        assert(frame(16)[navPixel(0)] == blend565(textOn565(surface()), surface(), 44));
        home.palette.accent = accent;
        assert(frame(16) == normal);
    }
    const auto dot = 166 * 1024 + 184;
    assert(normal[dot] == cards[first + 4].palette.accent && normal[dot + 26 * 1024] == normal[dot]);
    tabletClockSample = nullptr;
    assert(frame(16)[dot] != normal[dot]);
    tabletClockSample = &sample;
    const int a = 126 * 1024 + 548, b = a + 328;
    const auto swapped = frame(16, Drag::Swap);
    assert(swapped == frame(7, Drag::Swap) && normal[a] != normal[b]);
    assert(swapped[a] == normal[b] && swapped[b] == normal[a]);
    const auto blocked = frame(16, Drag::Block);
    assert(blocked == frame(7, Drag::Block) && blocked[a] == normal[a] && blocked[b] == normal[b]);
    assert(blocked != normal && cards[first].rect.x == 400 && cards[first + 1].rect.x == 728);

    {
        // P4's largest encoded photo. White blocks above black blocks exercise
        // the 60% shade, bilinear scaling and a seam between source rows.
        constexpr unsigned w = ScreenPhoto::maxWidth(true, 0);
        constexpr unsigned h = ScreenPhoto::heightForWidth(w);
        static_assert(w == 180 && h == 104);
        std::string encoded(12480, 'A');
        std::fill_n(encoded.begin(), encoded.size() / 2, '/');
        std::array<uint16_t, w * h> photo{};
        assert(ScreenPhoto::decode(encoded.data(), encoded.size(), photo.data()));
        assert(photo.front() == rgb565(144, 148, 144) && photo.back() == 0);

        // The first 216x168 logical icon ends at physical y=218. Probe the
        // left edge and bottom of its title plate away from the glyphs.
        constexpr int title = 202 * 1024 + 432;
        constexpr auto darkPlate = rgb565(12, 23, 39);
        const auto original = home.palette;
        assert(normal[title] == original.background);
        home.palette.background = rgb565(246, 248, 251);
        home.palette.mask |= ScreenPanelPalette::BACKGROUND;
        const auto pale = frame(16);
        assert(pale == frame(1) && pale[title] == darkPlate);
        assert(pale[title - 17] == home.palette.background && pale[title - 16] == darkPlate);
        assert(pale[217 * 1024 + 432] == darkPlate && pale[218 * 1024 + 432] == home.palette.background);
        assert(pale[a] == normal[a] && pale[navPixel(0)] == selected());
        home.palette = original;
        assert(frame(16) == normal);

        s.activePageIndex = 0;
        const auto health = frame(16);
        s.activePageIndex = 3;
        strcpy(home.backgroundPresetId, "dusk");
        const auto dusk = frame(16);
        assert(dusk[navPixel(0)] != accent && dusk[navPixel(0)] != selected());
        s.photo = photo.data();
        s.photoWidth = w;
        s.photoPage = 3;
        const auto picture = frame(16);
        assert(picture == frame(1) && picture == frame(7));
        assert(picture[title] == darkPlate && picture[title - 17] == photo.front());
        assert(picture[500 * 1024] == 0 && picture[0] == photo.front());
        assert(picture[299 * 1024] != 0 && picture[299 * 1024] != photo.front());
        assert(picture[a] == normal[a] && picture[b] == normal[b] && picture[navPixel(0)] == selected());
        const auto photoSwap = frame(7, Drag::Swap);
        assert(photoSwap[a] == picture[b] && photoSwap[b] == picture[a]);
        const auto originalIcon = cards[first].palette;
        cards[first].palette.mask |= ScreenPanelPalette::TEXT;
        cards[first].palette.text = rgb565(9, 13, 17);
        assert(frame(16)[title] == rgb565(240, 246, 255));
        cards[first].palette = originalIcon;
        strcpy(home.themeId, "light");
        const auto lightTheme = frame(16);
        assert(lightTheme[0] == photo.front() && lightTheme[navPixel(0)] != accent);
        strcpy(home.themeId, "dark");

        // Reuse one renderer so resetting the per-page photo flag is observable.
        JcMemoryDisplay memory;
        StripeRenderer renderer;
        String error;
        assert(renderer.begin(&memory, jcRasterDisplay(16), error));
        const auto expect = [&](const std::vector<uint16_t>& pixels) {
            renderer.invalidate();
            memory.rows = 0;
            assert(renderer.render(s, "", error) && memory.rows == 600 && memory.pixels == pixels);
            memory.rows = 0;
            assert(renderer.render(s, "", error) && memory.rows == 0);
        };
        expect(picture);
        s.activePageIndex = 0;
        expect(health);
        s.activePageIndex = 3;
        expect(picture);
        strcpy(home.backgroundPresetId, "solid");
        expect(picture);
        s.photoPage = 0;
        expect(normal);
        s.photoPage = 3;
        expect(picture);
        {
            // Exercise the actual saved JT6 thumbnail through ScreenPhoto's
            // decoder, independently of the offline artwork encoder.
            const std::string file = __FILE__;
            std::ifstream input(file.substr(0, file.find_last_of("/\\")) +
                                "/../../../docs/examples/pending/jc1060p470c/jt6-layout.json");
            assert(input);
            const std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            // The Arduino shim tracks malloc/free but not realloc. Keep the
            // host JSON parser's growing string buffer off the renderer's
            // allocation ledger, including when the long photo moves.
            struct FixtureAllocator final : ArduinoJson::Allocator {
                void* allocate(size_t bytes) override { return std::malloc(bytes); }
                void* reallocate(void* p, size_t bytes) override { return std::realloc(p, bytes); }
                void deallocate(void* p) override { std::free(p); }
            } allocator;
            JsonDocument layout(&allocator);
            assert(!deserializeJson(layout, json));
            const char* data = nullptr;
            for (JsonObject page : layout["pages"].as<JsonArray>())
                if (page["id"] == "apps") data = page["photo"].as<const char*>();
            assert(data && ScreenPhoto::widthForLength(strlen(data)) == 144);
            std::array<uint16_t, 144 * 88> saved{};
            assert(ScreenPhoto::decode(data, strlen(data), saved.data()));
            assert(JcDawn::matches(saved.data(), 144) && !JcDawn::matches(saved.data(), 120));
            s.photo = saved.data();
            s.photoWidth = 144;
            const auto sharp = frame(16);
            assert(sharp == frame(1) && sharp == frame(7));
            assert(sharp[a] == picture[a] && sharp[title] == darkPlate && sharp[navPixel(0)] == selected());
            expect(sharp);

            // Verify that each row is complete and that the final stripe
            // cannot write outside the display.
            assert(JcDawn::kRows[0] == 0);
            for (unsigned y = 0; y < 600; ++y) {
                unsigned x = 0;
                for (unsigned i = JcDawn::kRows[y]; i < JcDawn::kRows[y + 1]; ++i) {
                    const unsigned end = (JcDawn::kSpans[i] >> 22) + 1;
                    assert(end > x && end <= 1024);
                    x = end;
                }
                assert(x == 1024);
            }
            std::array<uint16_t, 1026> last{};
            last.fill(0xcafe);
            JcDawn::paint(last.data() + 1, 599, 2);
            assert(std::count(last.begin(), last.end(), 0xcafe) == 1026);
            JcDawn::paint(last.data() + 1, 599, 1);
            assert(last.front() == 0xcafe && last.back() == 0xcafe && last[1] != 0xcafe);

            // Changing even the final pixel of an equal-size photo must
            // restore ordinary bilinear scaling, without changing the icons.
            saved.back() ^= 1;
            assert(!JcDawn::matches(saved.data(), 144));
            const auto custom = frame(16);
            expect(custom);
            std::vector<uint16_t> scaled(1024 * 600);
            ScreenPhoto::paint(saved.data(), scaled.data(), 1024, 600, 0, 600, 144);
            // The unobstructed ridge and lake horizon between the icon rows
            // should retain a sharper two-row edge than the 144x88 photo.
            int nativeStep = 0, scaledStep = 0;
            for (int y = 240; y < 300; ++y) for (int x = 380; x < 944; ++x) {
                const int i = y * 1024 + x;
                assert(custom[i] == scaled[i]);
                const auto step = [i](const std::vector<uint16_t>& image) {
                    return std::abs((image[i] >> 11) - (image[i + 2048] >> 11));
                };
                nativeStep = std::max(nativeStep, step(sharp));
                scaledStep = std::max(scaledStep, step(custom));
            }
            assert(nativeStep >= 5 && nativeStep > scaledStep);
            saved.back() ^= 1;
            expect(sharp);
        }
        s.photo = nullptr;
        s.photoWidth = ScreenPhoto::WIDTH;
        s.photoPage = UINT8_MAX;
        strcpy(home.backgroundPresetId, "dusk");
        expect(dusk);
        strcpy(home.backgroundPresetId, "solid");
        expect(normal);
    }

    // Remove each opt-in condition independently. A generic solid desktop
    // must still use the original app renderer and the original nav surface.
    home.canvas = false;
    const auto legacy = frame(16);
    assert(legacy[navPixel(0)] != accent && legacy[navPixel(0)] != selected() && legacy[a] != normal[a]);
    home.canvas = true;
    strcpy(home.backgroundPresetId, "dusk");
    assert(frame(16)[navPixel(0)] == legacy[navPixel(0)]);
    strcpy(home.backgroundPresetId, "solid");
    strcpy(home.themeId, "light");
    assert(frame(16)[navPixel(0)] != accent);
    strcpy(home.themeId, "dark");
    home.rotation = 180;
    assert(frame(16)[navPixel(0)] == legacy[navPixel(0)]);
    home.rotation = 0;
    strcpy(pages[4].id, "another");
    assert(frame(16)[navPixel(0)] == legacy[navPixel(0)]);
    strcpy(pages[4].id, "voice");
    const auto expectGenericDock = [&]() {
        // A four-tab dock moves the legacy home glyph under the five-tab
        // probe. Compare all nav pixels against the same generic layout.
        const auto actual = frame(16);
        home.canvas = false;
        const auto reference = frame(7);
        home.canvas = true;
        assert(std::equal(actual.end() - 72 * 1024, actual.end(), reference.end() - 72 * 1024));
        assert(!std::equal(actual.end() - 72 * 1024, actual.end(), normal.end() - 72 * 1024));
    };
    s.pageCount = s.bottomNavCount = 4;
    expectGenericDock();
    s.pageCount = s.bottomNavCount = 5;
    strcpy(s.homePageId, "health");
    expectGenericDock();
    strcpy(s.homePageId, "apps");
    const auto restored = frame(16);
    if (restored != normal) {
        const auto at = std::mismatch(normal.begin(), normal.end(), restored.begin()).first - normal.begin();
        std::fprintf(stderr, "JC restored frame mismatch at %d,%d (%u vs %u)\n", int(at % 1024),
                     int(at / 1024), unsigned(restored[at]), unsigned(normal[at]));
    }
    assert(restored == normal);
    if (heapBefore != __fastbeeMockHeapUsed)
        std::fprintf(stderr, "JC renderer heap before=%zu after=%zu\n", heapBefore, __fastbeeMockHeapUsed);
    assert(heapBefore == __fastbeeMockHeapUsed);
    tabletClockSample = nullptr;
}
#endif

void renderPage(const ScreenPanelSnapshot& snapshot, const char* id, bool preview = false) {
    const auto heapBefore = __fastbeeMockHeapUsed;
    const auto pixels = renderStripes(snapshot, 16, preview);
    static bool checkedReserve = false;
    if (!checkedReserve) {
        const auto free = ESP.getFreePsram();
        ESP.setFreePsram(SCREEN_PSRAM_RESERVE);
        assert(pixels == renderStripes(snapshot, 16, preview, false));
        ESP.setFreePsram(free);
        checkedReserve = true;
    }
    if (preview) {
        assert(pixels == renderStripes(snapshot, 31, true));
        assert(pixels != renderStripes(snapshot, 31));
    } else {
        assert(pixels == renderStripes(snapshot, 31));
    }
    assert(heapBefore == __fastbeeMockHeapUsed);
    assert(std::count(pixels.begin(), pixels.end(), pixels.front()) < int(pixels.size()));
    std::vector<uint8_t> rgb(pixels.size() * 3);
    assert(expandRgb565(pixels.data(), pixels.size(), rgb.data(), rgb.size()));
    std::ofstream output(std::string(id) + ".rgb", std::ios::binary);
    output.write(reinterpret_cast<const char*>(rgb.data()), rgb.size());
    output.close();
    assert(output);
}
} // namespace
