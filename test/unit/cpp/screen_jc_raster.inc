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
using std::isfinite;
#define ARDUINO_ARCH_ESP32 1
#define localtime_r unavailableLocaltime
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

std::vector<uint16_t> renderStripes(const ScreenPanelSnapshot& snapshot, uint8_t lines,
                                    bool preview = false, bool cached = true) {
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
        assert(!renderer.editor.input(true, 1, false) && !renderer.editor.input(false, -1, false));
        assert(renderer.editor.canSave());
    }
    assert(renderer.render(snapshot, "", error) && memory.rows == 600);
    const auto& page = snapshot.pages[snapshot.activePageIndex];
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
        assert(layout.wide && !target(layout.image) && !target(layout.other));
        const int capture = target(layout.shutter);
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
        mainButton = Button::Capture;
        altButton = Button::None;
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
