/* Render through the installed U8g2 layout, clip and monochrome tile code. */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <u8g2.h>

/* The host renderer must never send a command or a tile to a device. */
void u8x8_cad_vsendf(u8x8_t *u, const char *fmt, va_list args) { abort(); }
void u8x8_Setup(u8x8_t *u, u8x8_msg_cb a, u8x8_msg_cb b, u8x8_msg_cb c, u8x8_msg_cb d) { abort(); }
uint8_t u8x8_d_null_cb(u8x8_t *u, uint8_t msg, uint8_t arg, void *p) { abort(); }
uint8_t u8x8_cad_empty(u8x8_t *u, uint8_t msg, uint8_t arg, void *p) { abort(); }
uint8_t u8x8_DrawTile(u8x8_t *u, uint8_t x, uint8_t y, uint8_t n, uint8_t *p) { abort(); }

enum { SIDE = 48, BYTES = SIDE * SIDE / 8 };
static const u8x8_display_info_t display = {
    .tile_width = SIDE / 8, .tile_height = SIDE / 8, .pixel_width = SIDE, .pixel_height = SIDE
};
static uint8_t frame[BYTES + 2];
static u8g2_t canvas;

static const struct {
    uint8_t scale, direction, transparent, color, initial, clipped;
} modes[] = {
    {1, 0, 1, 1, 0, 0}, {2, 0, 1, 1, 0, 0},
    {1, 0, 0, 0, 0x55, 0}, {2, 0, 0, 1, 0xaa, 0},
    {1, 1, 1, 2, 0x55, 0}, {1, 2, 0, 1, 0xff, 0}, {1, 3, 1, 0, 0xff, 0},
    {1, 0, 0, 1, 0xaa, 1}, {2, 0, 1, 2, 0x55, 1}
};

static void raster(uint16_t code, const char *text)
{
    for (size_t i = 0; i < sizeof modes / sizeof *modes; ++i) {
        memset(frame + 1, modes[i].initial, BYTES);
        u8g2_SetDrawColor(&canvas, modes[i].color);
        u8g2_SetFontMode(&canvas, modes[i].transparent);
        u8g2_SetFontDirection(&canvas, modes[i].direction);
        if (modes[i].clipped) {
            u8g2_SetClipWindow(&canvas, 11, 15, 25, 22);
            u8g2_SetFontPosTop(&canvas);
        } else {
            u8g2_SetMaxClipWindow(&canvas);
            u8g2_SetFontPosBaseline(&canvas);
        }
        const int x = modes[i].direction ? 24 : 7;
        const int y = modes[i].clipped ? 11 : (modes[i].scale == 2 ? 34 : 24);
        u8g2_uint_t advance;
        if (text) {
            advance = modes[i].scale == 2 ? u8g2_DrawUTF8X2(&canvas, x, y, text)
                                          : u8g2_DrawUTF8(&canvas, x, y, text);
        } else {
            advance = modes[i].scale == 2 ? u8g2_DrawGlyphX2(&canvas, x, y, code)
                                          : u8g2_DrawGlyph(&canvas, x, y, code);
        }
        assert(frame[0] == 0x5a && frame[BYTES + 1] == 0xa5);
        assert(canvas.draw_color == modes[i].color);
        uint64_t hash = UINT64_C(14695981039346656037);
        int changed = 0;
        for (size_t j = 1; j <= BYTES; ++j) {
            changed |= frame[j] != modes[i].initial;
            hash = (hash ^ frame[j]) * UINT64_C(1099511628211);
        }
        if (!text && (code == 'A' || code == 0x4e2d) && i < 2) assert(changed && advance);
        printf(" %u/%016" PRIx64, (unsigned)advance, hash);
    }
    putchar('\n');
}

static void inspect(const char *name, const uint8_t *font, unsigned expected)
{
    u8g2_SetFont(&canvas, font);
    const u8g2_font_info_t *f = &canvas.font_info;
    printf("%s metrics %d %d %d %d %d %d %d %d %d %d\n", name, f->max_char_width, f->max_char_height,
           f->x_offset, f->y_offset, f->ascent_A, f->descent_g, f->ascent_para, f->descent_para,
           u8g2_GetAscent(&canvas), u8g2_GetDescent(&canvas));
    unsigned found = 0;
    for (unsigned cp = 0; cp <= UINT16_MAX; ++cp) {
        const int present = u8g2_IsGlyph(&canvas, cp);
        found += present;
        if (!present && cp != 0 && cp != 0xff && cp != 0x100 && cp != 0x0378 &&
            cp != 0xd800 && cp != 0xfffd && cp != UINT16_MAX) continue;
        const int width = u8g2_GetGlyphWidth(&canvas, cp);
        assert(present || !width);
        printf("%s U+%04X %d %d", name, cp, present, width);
        if (present) printf(" %d %d %d", canvas.font_decode.glyph_width, canvas.font_decode.glyph_height,
                            canvas.glyph_x_offset);
        raster(cp, NULL);
    }
    assert(found == expected);
    const char *labels[] = {"Aa9", "A\xe4\xb8\xad", "\xe6\xb8\xa9\xe5\xba\xa6", "\xe2\x80\xa6", "A\xef\xbf\xbdZ"};
    for (size_t i = 0; i < sizeof labels / sizeof *labels; ++i) {
        u8g2_SetFontDirection(&canvas, 0);
        const int valid = u8g2_IsAllValidUTF8(&canvas, labels[i]);
        const int width = u8g2_GetUTF8Width(&canvas, labels[i]);
        printf("%s utf8 %u %d %d", name, (unsigned)i, valid, width);
        raster(0, labels[i]);
    }
}

int font_sizes_match(void);

int main(void)
{
    assert(font_sizes_match());
    frame[0] = 0x5a;
    frame[BYTES + 1] = 0xa5;
    canvas.u8x8.display_info = &display;
    u8g2_SetupBuffer(&canvas, frame + 1, SIDE / 8, u8g2_ll_hvline_vertical_top_lsb, U8G2_R0);
    inspect("12a", u8g2_font_wqy12_t_gb2312a, 4041);
    inspect("15a", u8g2_font_wqy15_t_gb2312a, 4041);
    inspect("12", u8g2_font_wqy12_t_gb2312, 7539);
    inspect("5x7", u8g2_font_5x7_tf, 191);
    return ferror(stdout) ? 1 : 0;
}
