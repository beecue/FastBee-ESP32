#include "core/FeatureFlags.h"
#if FASTBEE_SCREEN_LVGL

#include "screen/LvglDesktop.h"
#include <esp_heap_caps.h>
#include <lvgl.h>

#if LVGL_VERSION_MAJOR != 9 || LVGL_VERSION_MINOR != 2 || LVGL_VERSION_PATCH != 2 || !defined(LV_MEM_POOL_ALLOC)
#error "Use the pinned FastBee LVGL build and its PSRAM pool"
#endif

// LVGL's built-in allocator calls LV_MEM_POOL_ALLOC once during lv_init.
// No static internal-RAM arena or per-object ESP heap fallback.
void* fastbee_lv_pool = nullptr;

namespace FastBee::Screen {

static constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
static constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

static constexpr uint32_t checkMs = 1000;
static constexpr uint32_t retryMs = 5000;

static bool hasReserve(size_t required, bool recovering = false) {
    // Leave extra room on recovery so a small fluctuation cannot repeatedly
    // tear down and recreate the pool. PSRAM never covers an internal deficit.
    return heap_caps_get_free_size(external) >= required + (recovering ? 288U : 256U) * 1024U &&
           heap_caps_get_free_size(internal) >= (recovering ? 24U : 20U) * 1024U &&
           heap_caps_get_largest_free_block(internal) >= (recovering ? 10U : 8U) * 1024U;
}

static bool canAcquire(bool recovering) {
    return !fastbee_lv_pool && !lv_is_initialized() && hasReserve(LV_MEM_SIZE, recovering) &&
           heap_caps_get_largest_free_block(external) >= LV_MEM_SIZE;
}

static void freePool() {
    lv_deinit();
    heap_caps_free(fastbee_lv_pool);
    fastbee_lv_pool = nullptr;
}

void LvglDesktop::detach() {
    if (_canvas) freePool();
    _canvas = nullptr;
    _inset = 0;
}

void LvglDesktop::leave() {
    detach();
    _page = 255;
}

void LvglDesktop::end() {
    leave();
    _admission = Admission::Cold;
}

bool LvglDesktop::release(uint32_t now) {
    if (!_canvas) return false;
    detach();
    _checked = now;
    _admission = Admission::Deferred;
    return true;
}

bool LvglDesktop::poll(uint32_t now, bool sleeping) {
    if (sleeping) {
        if (_page != 255) leave();
        return false;
    }
    // This runs on the screen task even when no data or frame hash changes.
    // Never allocate until render() confirms the current page is eligible.
    if (_page == 255 || now - _checked < (_canvas ? checkMs : retryMs)) return false;
    _checked = now;
    if (_canvas) return !hasReserve(0) && release(now);
    const bool ready = canAcquire(true);
    _admission = ready ? Admission::Retry : Admission::Deferred;
    return ready;
}

size_t LvglDesktop::bytes() const {
    return _canvas ? LV_MEM_SIZE : 0;
}

void LvglDesktop::prepare(uint16_t* stripe, uint16_t width, uint16_t lines,
                          uint8_t page, uint32_t now, bool animate) {
    const bool changed = _page != page;
    _page = page;
    if (_canvas && !hasReserve(0)) {
        release(now);
        return;
    }
    if (!_canvas) {
        if (_admission == Admission::Deferred && now - _checked < retryMs) return;
        const bool recovering = _admission != Admission::Cold;
        _checked = now;
        _admission = Admission::Deferred;
        if (!canAcquire(recovering)) return;
        fastbee_lv_pool = heap_caps_malloc(LV_MEM_SIZE, external);
        if (!fastbee_lv_pool) return;
        if (!hasReserve(0)) {
            heap_caps_free(fastbee_lv_pool);
            fastbee_lv_pool = nullptr;
            return;
        }
        lv_init();
        auto* display = lv_display_create(width, lines);
        auto* canvas = display ? lv_canvas_create(lv_display_get_screen_active(display)) : nullptr;
        if (!canvas || !hasReserve(0)) {
            freePool();
            return;
        }
        lv_canvas_set_buffer(canvas, stripe, width, lines, LV_COLOR_FORMAT_RGB565);
        _canvas = canvas;
        _admission = Admission::Cold;
    }
    // Elapsed time, never a frame queue. A slow frame skips straight to rest.
    if (changed) {
        _started = now;
        _inset = 3;
    }
    const uint32_t elapsed = now - _started;
    if (_inset) _inset = !animate || elapsed >= 135U ? 0 : 3U - elapsed / 45U;
    _last = now;
}

bool LvglDesktop::tile(int x, int y, int side, uint16_t color) const {
    if (!_canvas) return false;
    auto* canvas = static_cast<lv_obj_t*>(_canvas);
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.radius = side / 4;
    rect.border_width = 1;
    rect.border_color = lv_color_white();
    rect.border_opa = LV_OPA_30;
    const auto base = lv_color_make((color >> 8) & 248, (color >> 3) & 252, (color << 3) & 248);
    rect.bg_color = base;
    rect.bg_grad.dir = LV_GRAD_DIR_VER;
    rect.bg_grad.stops[0].color = lv_color_lighten(base, 38);
    rect.bg_grad.stops[1].color = lv_color_darken(base, 27);
    rect.bg_grad.stops[0].opa = rect.bg_grad.stops[1].opa = LV_OPA_COVER;
    const lv_area_t bounds{x, y, x + side - 1, y + side - 1};
    lv_draw_rect(&layer, &rect, &bounds);
    lv_canvas_finish_layer(canvas, &layer);
    return true;
}

}
#endif
