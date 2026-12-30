// Standalone LVGL 9.2 comparison. No BSP, FastBee runtime, network or device writes.
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "lvgl.h"
#if PROBE_PHONE
#include "esp_brookesia.hpp"
#endif
#include "desktop.h"

#ifdef PROBE_HOST
// Ordinary new/delete only. C allocations and the OS stack are outside this counter.
struct alignas(std::max_align_t) Allocation { size_t bytes; };
static size_t liveBytes, peakBytes;
void* operator new(size_t n) {
    if (n > SIZE_MAX - sizeof(Allocation)) std::abort();
    auto* p = static_cast<Allocation*>(std::malloc(n + sizeof(Allocation)));
    if (!p) std::abort();
    p->bytes = n;
    liveBytes += n;
    if (liveBytes > peakBytes) peakBytes = liveBytes;
    return p + 1;
}
void operator delete(void* ptr) noexcept {
    if (!ptr) return;
    auto* p = static_cast<Allocation*>(ptr) - 1;
    liveBytes -= p->bytes;
    std::free(p);
}
void operator delete(void* ptr, size_t) noexcept { ::operator delete(ptr); }
void* operator new[](size_t n) { return ::operator new(n); }
void operator delete[](void* ptr) noexcept { ::operator delete(ptr); }
void operator delete[](void* ptr, size_t) noexcept { ::operator delete(ptr); }
#endif

namespace {
constexpr int width = PROBE_P4 ? 1024 : 480, height = PROBE_P4 ? 600 : 480;
constexpr int lines = 16;
constexpr const char* names[] = {"Home", "Status", "Display", "Audio"};
alignas(8) unsigned char stripe[width * lines * 2];
int opened = -1;
lv_indev_t* pointer;
lv_point_t point{};
lv_indev_state_t pressure = LV_INDEV_STATE_RELEASED;

void readPointer(lv_indev_t*, lv_indev_data_t* data) {
    data->point = point;
    data->state = pressure;
}

lv_image_dsc_t icons[4]{};

void check(bool ok, const char* reason) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s\n", reason);
        std::exit(1);
    }
}

#ifdef PROBE_HOST
// The capture sink is excluded from the two target links.
unsigned char pixels[width * height * 2];
unsigned flushes = 0;
void record(const char* phase) {
    lv_mem_monitor_t m{};
    lv_mem_monitor(&m);
    check(lv_mem_test() == LV_RESULT_OK, "LVGL allocator integrity");
    std::printf("sample %s %zu %zu %zu %u %zu %zu\n", phase, m.total_size - m.free_size, m.max_used,
                m.free_biggest_size, flushes, liveBytes, peakBytes);
}
#endif

void flush(lv_display_t* display, const lv_area_t* a, uint8_t* data) {
#ifdef PROBE_HOST
    int n = a->x2 - a->x1 + 1;
    check(a->y1 >= 0 && a->x1 >= 0 && a->x2 < width && a->y2 < height &&
          n * (a->y2 - a->y1 + 1) <= width * lines, "flush bounds");
    ++flushes;
    for (int row = a->y1; row <= a->y2; ++row, data += 2 * n)
        std::memcpy(pixels + (row * width + a->x1) * 2, data, 2 * n);
#endif
    lv_display_flush_ready(display);
}

void drain() {
    for (int step = 0; step < 32; ++step) {
        lv_tick_inc(20);
        lv_timer_handler();
    }
}

#if !PROBE_PHONE || PROBE_SLIM
// Static landscape using LVGL draw tasks. No extra screen, timer or bitmap wallpaper.
void landscape(lv_event_t* event) {
    auto* layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t disk;
    lv_draw_rect_dsc_init(&disk);
    disk.radius = LV_RADIUS_CIRCLE;
    disk.bg_color = lv_color_hex(0xffdfb8);
    // Keep the bright disk clear of the two lower labels on a square launcher.
    const int x = PROBE_P4 ? width * 83 / 100 : width / 2;
    const int y = height * 69 / 100, r = height / 15;
    lv_area_t area{x-r, y-r, x+r, y+r};
    lv_draw_rect(layer, &disk, &area);
    constexpr int peaks[][4] = {
        {-29, 16,  64, 60}, {22, 66, 118, 61}, {58, 94, 140, 57},
        {-48,  7,  68, 66}, { 2, 47, 102, 74}, {35, 96, 144, 66},
        {-56,  1,  76, 75}, { 8, 36, 116, 84}, {26, 99, 151, 76}
    };
    constexpr unsigned colors[] = {0x363860, 0x202c51, 0x0f1934};
    lv_draw_triangle_dsc_t mountain;
    lv_draw_triangle_dsc_init(&mountain);
    for (int i = 0; i < 9; ++i) {
        auto& p = peaks[i];
        mountain.bg_color = lv_color_hex(colors[i/3]);
        mountain.p[0] = {width * p[0] / 100, height * 13 / 10};
        mountain.p[1] = {width * p[1] / 100, height * p[3] / 100};
        mountain.p[2] = {width * p[2] / 100, height * 13 / 10};
        lv_draw_triangle(layer, &mountain);
    }
}

void wallpaper(lv_obj_t* root) {
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(root, lv_color_hex(0x102345), 0);
    lv_obj_set_style_bg_grad_color(root, lv_color_hex(0xb17399), 0);
    lv_obj_set_style_bg_grad_stop(root, 180, 0);
    lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
    lv_obj_add_event_cb(root, landscape, LV_EVENT_DRAW_MAIN, nullptr);
}
#endif

void detail(int index) {
    opened = index;
    auto* label = lv_label_create(lv_screen_active());
    lv_label_set_text_static(label, names[index]);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_22, 0);
    lv_obj_center(label);
}

#if PROBE_PHONE
class App final : public ESP_Brookesia_PhoneApp {
    int index;
public:
    explicit App(int i) : ESP_Brookesia_PhoneApp(names[i], &icons[i], true, false, false), index(i) {}
    bool run() override {
        detail(index);
        return true;
    }
    bool back() override {
        opened = -1;
        return notifyCoreClosed();
    }
};
#else
void onClick(lv_event_t* event) {
    auto* icon = static_cast<lv_image_dsc_t*>(lv_event_get_user_data(event));
    lv_screen_load(lv_obj_create(nullptr));
    detail(static_cast<int>(icon - icons));
}

void layout(lv_obj_t* root) {
    wallpaper(root);
    for (int i = 0; i < 4; ++i) {
        const auto& rect = positions[i];
        int x = rect[0] + rect[2] / 2, y = (rect[1] + rect[3] / 2) * (height - 72) / height;
        auto* icon = lv_image_create(root);
        lv_image_set_src(icon, &icons[i]);
        lv_obj_set_pos(icon, x - side / 2, y - side / 2 - 15);
        lv_obj_add_flag(icon, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(icon, onClick, LV_EVENT_CLICKED, &icons[i]);
        auto* text = lv_label_create(root);
        lv_label_set_text_static(text, names[i]);
        lv_obj_set_style_text_color(text, lv_color_white(), 0);
        lv_obj_set_style_text_font(text, &lv_font_montserrat_22, 0);
        lv_obj_align_to(text, icon, LV_ALIGN_OUT_BOTTOM_MID, 0, 8);
    }
}
#endif

lv_obj_t* findIcon(lv_obj_t* parent, int index) {
    if (lv_obj_check_type(parent, &lv_image_class) && lv_image_get_src(parent) == &icons[index])
        return parent;
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        auto* item = findIcon(lv_obj_get_child(parent, i), index);
        if (item) return item;
    }
    return nullptr;
}

void exercise(lv_display_t* display) {
    for (int i = 0; i < 4; ++i) {
        auto& img = icons[i];
        img.header.magic = LV_IMAGE_HEADER_MAGIC;
        img.header.cf = LV_COLOR_FORMAT_I2;
        img.header.w = img.header.h = side;
        img.header.stride = side / 4;
        img.data = resources[i];
        img.data_size = sizeof(resources[i]);
    }
#if PROBE_PHONE
    App apps[] = {App(0), App(1), App(2), App(3)};
    ESP_Brookesia_Phone phone(display);
    static constexpr auto style = [] {
#if PROBE_P4
        auto value = ESP_BROOKESIA_PHONE_1024_600_DARK_STYLESHEET();
#else
        auto value = ESP_BROOKESIA_PHONE_480_480_DARK_STYLESHEET();
#endif
#if PROBE_SLIM
        value.core.home.background.wallpaper_image_resource = {};
        value.core.manager.flags.enable_app_save_snapshot = 0;
        // Phone 0.5.0 reads the recents object on close even when snapshots are off.
        value.home.flags.enable_status_bar = 0;
        value.home.app_launcher.data.table.default_num = 1;
#endif
        return value;
    }();
    check(phone.setTouchDevice(pointer) && phone.addStylesheet(style) &&
          phone.activateStylesheet(style) && phone.begin(), "begin Phone");
#if PROBE_SLIM
    wallpaper(phone.getCoreHome().getMainScreenObject());
#endif
    for (auto& app : apps) check(phone.installApp(app) >= 0, "install app");
#else
    layout(lv_screen_active());
#endif
    drain();
    auto* home = lv_screen_active();
#ifdef PROBE_HOST
    record("home");
    check(flushes > 0, "no frame");
    auto* file = std::fopen("home.rgb565", "wb");
    check(file && std::fwrite(pixels, 1, sizeof(pixels), file) == sizeof(pixels), "capture");
    std::fclose(file);
#endif
    const auto tap = [&](int index) {
        auto* icon = findIcon(home, index);
        check(icon && lv_obj_is_visible(icon) && lv_obj_has_flag(icon, LV_OBJ_FLAG_CLICKABLE), "visible icon");
        lv_area_t bounds;
        lv_obj_get_coords(icon, &bounds);
        point = {(bounds.x1 + bounds.x2) / 2, (bounds.y1 + bounds.y2) / 2};
        pressure = LV_INDEV_STATE_PRESSED;
        lv_indev_read(pointer);
        lv_tick_inc(60);
        pressure = LV_INDEV_STATE_RELEASED;
        lv_indev_read(pointer);
        drain();
        check(opened == index && lv_screen_active() != home, "open target");
    };
    for (int cycle = 0; cycle < 104; ++cycle) {
        tap(cycle % 4);
#if PROBE_PHONE
        check(phone.sendNavigateEvent(ESP_BROOKESIA_CORE_NAVIGATE_TYPE_BACK), "navigate back");
#else
        auto* child = lv_screen_active();
        lv_screen_load(home);
        lv_obj_delete(child);
        opened = -1;
#endif
        drain();
        check(opened == -1 && lv_screen_active() == home, "return home");
#ifdef PROBE_HOST
        if (cycle == 3 || cycle == 103) record(cycle == 3 ? "warm" : "final");
#endif
    }
#if PROBE_PHONE
    // BACK closes the app. HOME can keep a full-resolution recent-app image.
    // Measure that separately after the ordinary navigation loop.
    tap(0);
    check(phone.sendNavigateEvent(ESP_BROOKESIA_CORE_NAVIGATE_TYPE_HOME), "pause");
    drain();
    check(lv_screen_active() == home, "pause to desktop");
#ifdef PROBE_HOST
    record("paused");
#endif
    tap(0);
    check(phone.sendNavigateEvent(ESP_BROOKESIA_CORE_NAVIGATE_TYPE_BACK), "close resumed app");
    drain();
    check(opened == -1 && lv_screen_active() == home, "resume and close");
    for (auto& app : apps) check(phone.uninstallApp(app) >= 0, "uninstall app");
#endif
}
} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    lv_init();
    auto* display = lv_display_create(width, height);
    check(display, "display");
    lv_display_set_buffers(display, stripe, nullptr, sizeof(stripe), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    pointer = lv_indev_create();
    check(pointer, "pointer");
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, readPointer);
#ifdef PROBE_HOST
    record("display");
#endif
    exercise(display);
    lv_indev_delete(pointer);
    lv_display_delete(display);
#ifdef PROBE_HOST
    record("released");
#endif
    lv_deinit();
    return 0;
}
