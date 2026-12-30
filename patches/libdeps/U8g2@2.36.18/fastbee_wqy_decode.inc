/*
 * Compact Unicode records for the three pinned WenQuanYi fonts.
 * Included from u8g2_font.c. The generator is scripts/compact_wqy.py.
 * The original header and ASCII records still drive U8g2 metrics and RLE.
 * No mutable global state, heap, framebuffer or per-glyph scratch bitmap.
 */
#ifndef U8G2_WITH_UNICODE
#error "FastBee compact WQY requires Unicode support"
#endif
#define FB_WQY_MARKER 0xfb
#define FB_WQY_INDEX (3 + 7 * 3 + 2048)

static uint32_t fb_wqy_u24(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static const uint8_t *fb_wqy_unicode(const u8g2_t *u8g2)
{
  return u8g2->font + U8G2_FONT_DATA_STRUCT_SIZE + u8g2->font_info.start_pos_unicode;
}

#ifdef FB_WQY_SHARED
/* Both GB2312A faces have the same 3926 keys. Their 92 nonempty pages
 * share one read-only directory, followed by 93 offsets and key data. */
extern const uint8_t fb_wqy_keys[2872];

static unsigned fb_wqy_u16(const uint8_t *p)
{
  return p[0] | ((unsigned)p[1] << 8);
}

static const uint8_t *fb_wqy_find_shared(const uint8_t *base, unsigned header, uint16_t encoding)
{
  const unsigned page = fb_wqy_keys[encoding >> 8];
  if (!page || page > 92)
    return NULL;
  const uint8_t *entry = fb_wqy_keys + 256 + 2 * (page - 1);
  unsigned begin = fb_wqy_u16(entry);
  unsigned end = fb_wqy_u16(entry + 2);
  if (begin < 256 + 93 * 2 || begin >= end || end > sizeof(fb_wqy_keys) || end - begin > 32)
    return NULL;
  const uint8_t *keys = fb_wqy_keys + begin;
  const uint8_t key = (uint8_t)encoding;
  unsigned rank = 0;
  if (end - begin == 32) {
    unsigned bit = 1u << (key & 7);
    if (!(keys[key >> 3] & bit))
      return NULL;
    for (unsigned i = 0; i <= (key >> 3); ++i) {
      unsigned v = keys[i];
      if (i == (key >> 3))
        v &= bit - 1;
      v -= (v >> 1) & 0x55u;
      v = (v & 0x33u) + ((v >> 2) & 0x33u);
      rank += (v + (v >> 4)) & 15u;
    }
  } else {
    while (rank < end - begin && keys[rank] < key)
      ++rank;
    if (rank == end - begin || keys[rank] != key)
      return NULL;
  }

  entry = base + FB_WQY_INDEX + 1 + 2 * (page - 1);
  begin = fb_wqy_u16(entry);
  end = fb_wqy_u16(entry + 2);
  if (begin < FB_WQY_INDEX + 1 + 93 * 2 || begin >= end || end + header > fb_wqy_u24(base))
    return NULL;
  const uint8_t *p = base + begin;
  const uint8_t *limit = base + end;
  while (p < limit) {
    unsigned length = *p & 31u;
    if (length < ((*p >> 5) == 7 ? 5u : 2u) || length - 1 > (unsigned)(limit - p))
      return NULL;
    /* Existing consumers use glyph[1] for the header and glyph + 2 for
     * the payload. The virtual key slot lies inside the font, never read. */
    if (!rank)
      return p - 1;
    --rank;
    p += length - 1;
  }
  return NULL;
}

#endif
/* Each page has a bounded span. A record is [code low, metric:3|length:5,
 * optional inline metrics, payload]. Missing pages have equal offsets. */
static const uint8_t *fb_wqy_find(const u8g2_t *u8g2, uint16_t encoding)
{
  const uint8_t *base = fb_wqy_unicode(u8g2);
#ifdef FB_WQY_SHARED
  if (base[FB_WQY_INDEX] == 0)
    return fb_wqy_find_shared(base, U8G2_FONT_DATA_STRUCT_SIZE + u8g2->font_info.start_pos_unicode, encoding);
#endif
  const uint8_t *page = base + FB_WQY_INDEX + 3 * (encoding >> 8);
  const uint32_t begin = fb_wqy_u24(page - 3);
  const uint32_t limit = fb_wqy_u24(page);
  if (begin < FB_WQY_INDEX + 256 * 3 || begin >= limit ||
      limit + U8G2_FONT_DATA_STRUCT_SIZE + u8g2->font_info.start_pos_unicode > fb_wqy_u24(base))
    return NULL;
  const uint8_t *p = base + begin;
  const uint8_t *end = base + limit;
  const uint8_t key = (uint8_t)encoding;
  while (end - p >= 2 && *p <= key) {
    unsigned length = p[1] & 31;
    if (length < ((p[1] >> 5) == 7 ? 5u : 2u) || length > (unsigned)(end - p))
      return NULL;
    if (*p == key)
      return p;
    p += length;
  }
  return NULL;
}

static int fb_wqy_packed(const u8g2_t *u8g2, const uint8_t *glyph)
{
  return u8g2->font[1] == FB_WQY_MARKER && glyph >= fb_wqy_unicode(u8g2);
}

static const uint8_t *fb_wqy_metrics(const u8g2_t *u8g2, const uint8_t *glyph)
{
  if (!fb_wqy_packed(u8g2, glyph))
    return glyph;
  const unsigned slot = glyph[1] >> 5;
  return slot == 7 ? glyph + 2 : fb_wqy_unicode(u8g2) + 3 + 3 * slot;
}

static unsigned fb_wqy_next(const uint8_t *p, unsigned bits, unsigned index)
{
  return index < bits ? ((p[index >> 3] >> (7 - (index & 7))) & 1u) : 0u;
}

/* Decode one glyph only, after the usual U8g2 clipping and origin checks.
 * Intervals are half-open. A normalized range is in [32768,65536], so both
 * children are nonempty and at most eight shifts are needed per pixel.
 * U8g2 handles clipping, rotation, transparency, XOR and double-size lines.
 */
static void fb_wqy_draw(u8g2_t *u8g2, const uint8_t *glyph,
                        void (*line)(u8g2_t *, uint8_t, uint8_t))
{
  const uint8_t *model = fb_wqy_unicode(u8g2) + 3 + 7 * 3;
  const unsigned prefix = (glyph[1] >> 5) == 7 ? 5u : 2u;
  const uint8_t *p = glyph + prefix;
  const unsigned bits = ((glyph[1] & 31u) - prefix) * 8u;
  const unsigned width = u8g2->font_decode.glyph_width;
  const unsigned height = u8g2->font_decode.glyph_height;
  uint32_t prev = 0, prev2 = 0, prev3 = 0;
  uint32_t range = 65536, code = 0;
  unsigned pos = 0;
  for (; pos < 16; ++pos)
    code = (code << 1) | fb_wqy_next(p, bits, pos);
  for (unsigned y = 0; y < height; ++y) {
    uint32_t row = 0;
    unsigned run = 0, color = 0;
    for (unsigned x = 0; x < width; ++x) {
      unsigned context = (((row << 2) >> x) & 3) | (((prev << 4) >> x) & 60) |
                         (((prev2 << 7) >> x) & 960) | (((prev3 << 10) >> x) & 1024);
      uint32_t cut = (range * model[context]) >> 8;
      unsigned pixel = code < cut;
      if (pixel) {
        range = cut;
        row |= 1u << x;
      } else {
        range -= cut;
        code -= cut;
      }
      while (range < 32768) {
        range <<= 1;
        code = (code << 1) | fb_wqy_next(p, bits, pos++);
      }
      if (pixel != color) {
        if (run)
          line(u8g2, run, color);
        color = pixel;
        run = 0;
      }
      ++run;
    }
    line(u8g2, run, color);
    prev3 = prev2;
    prev2 = prev;
    prev = row;
  }
}
