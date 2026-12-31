#include "ui_core.h"
#include <string.h>

LV_FONT_DECLARE(kb_text_12)      // Fusion Pixel, every character
LV_FONT_DECLARE(kb_text_16)      // Spleen, Latin
LV_FONT_DECLARE(kb_wide_16)      // Unifont, everything Spleen does not have
LV_FONT_DECLARE(kb_head_11)      // Departure Mono, ASCII
LV_FONT_DECLARE(kb_icon_14)
LV_FONT_DECLARE(kb_icon_20)

// A pixel font shown larger; bold: every pixel is repeated to the right.
// Chinese gets less of it, its strokes would run together.
typedef struct { const lv_font_t *face; uint8_t scale, bold, gap; } Pixels;
typedef struct { Pixels px; uint8_t line, base; int8_t next; } Face;

enum { WIDE = F_COUNT, HEAD_WIDE, ICON_S, ICON_M, ICON_L, FACES };
static const Face FACE[FACES] = {
    [F_XS]      = { { &kb_text_12, 1, 0, 0 }, 16, 4, -1 },
    [F_S]       = { { &kb_text_16, 1, 0, 0 }, 18, 4, WIDE },
    [F_L]       = { { &kb_text_12, 2, 0, 0 }, 30, 7, -1 },
    [F_LB]      = { { &kb_text_12, 2, 2, 2 }, 30, 7, -1 },
    [F_XL]      = { { &kb_text_12, 3, 3, 3 }, 44, 10, -1 },
    [F_2XL]     = { { &kb_head_11, 4, 4, 0 }, 46, 10, HEAD_WIDE },
    [F_3XL]     = { { &kb_head_11, 6, 6, 0 }, 50, 2, HEAD_WIDE },
    [WIDE]      = { { &kb_wide_16, 1, 0, 1 }, 18, 4, -1 },
    [HEAD_WIDE] = { { &kb_text_12, 3, 3, 3 }, 44, 10, -1 },
    [ICON_S]    = { { &kb_icon_14, 1, 0, 0 }, 14, 0, -1 },
    [ICON_M]    = { { &kb_icon_20, 1, 0, 0 }, 22, 1, -1 },
    [ICON_L]    = { { &kb_icon_20, 2, 0, 0 }, 44, 2, -1 },
};
static lv_font_t s_font[FACES];

static bool glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *g, uint32_t cp, uint32_t next) {
    const Pixels *p = font->dsc;
    (void)next;
    if (!lv_font_get_glyph_dsc_fmt_txt(p->face, g, cp, 0)) return false;
    int less = cp >= 0x2E80u && p->bold > 1 && cp < 0xE000u;
    g->adv_w = (uint16_t)(g->adv_w * p->scale + p->gap - less);
    if (g->box_w) g->box_w = (uint16_t)(g->box_w * p->scale + p->bold - less);
    g->box_h = (uint16_t)(g->box_h * p->scale);
    g->ofs_x = (int16_t)(g->ofs_x * p->scale);
    g->ofs_y = (int16_t)(g->ofs_y * p->scale);
    return true;
}

static const uint8_t *glyph_bits(const lv_font_t *face, uint32_t gid, int *w, int *h) {
    const lv_font_fmt_txt_dsc_t *d = face->dsc;
    *w = d->glyph_dsc[gid].box_w;
    *h = d->glyph_dsc[gid].box_h;
    return d->glyph_bitmap + d->glyph_dsc[gid].bitmap_index;
}

static const void *glyph_bitmap(lv_font_glyph_dsc_t *g, lv_draw_buf_t *buf) {
    const Pixels *p = g->resolved_font->dsc;
    int w, h, bit = 0;
    const uint8_t *in = glyph_bits(p->face, g->gid.index, &w, &h);
    if (!w || !h || !buf) return NULL;
    int bold = g->box_w - w * p->scale;
    size_t stride = lv_draw_buf_width_to_stride(g->box_w, LV_COLOR_FORMAT_A8);
    uint8_t *out = buf->data;
    for (int y = 0; y < h; y++) {
        memset(out, 0, stride);
        for (int x = 0; x < w; x++, bit++)
            if (in[bit >> 3] >> (7 - (bit & 7)) & 1) memset(out + x * p->scale, 0xFF, (size_t)(p->scale + bold));
        for (int k = 1; k < p->scale; k++) memcpy(out + (size_t)k * stride, out, stride);
        out += stride * p->scale;
    }
    lv_draw_buf_flush_cache(buf, NULL);
    return buf;
}

static const lv_font_t *face(int i) {
    if (!s_font[0].dsc) for (int k = FACES - 1; k >= 0; k--) {
        const Face *f = &FACE[k == F_M ? F_S : k];
        s_font[k] = (lv_font_t){ .get_glyph_dsc = glyph_dsc, .get_glyph_bitmap = glyph_bitmap, .line_height = f->line,
                                 .base_line = f->base, .dsc = &f->px, .fallback = f->next < 0 ? NULL : &s_font[f->next] };
    }
    return &s_font[i];
}

const lv_font_t *ui_font(int size) { return face(size < 0 || size >= F_COUNT ? F_S : size); }
const lv_font_t *ui_icon_font(int px) { return face(px >= 30 ? ICON_L : (px >= 20 ? ICON_M : ICON_S)); }

int ui_head_font(const char *txt, int max_w) {
    static const uint8_t order[] = { F_XL, F_LB, F_L };
    for (size_t i = 0; i < sizeof(order); i++) if (ui_text_width(txt, order[i]) <= max_w) return order[i];
    return F_M;
}

int ui_icon_rows(const char *icon, uint32_t rows[24], int *w) {
    lv_font_glyph_dsc_t g;
    const char *p = icon;
    int h = 0, bit = 0;
    memset(rows, 0, 24 * sizeof(rows[0]));
    if (!lv_font_get_glyph_dsc_fmt_txt(&kb_icon_20, &g, ui_utf8_next(&p), 0)) return 0;
    const uint8_t *in = glyph_bits(&kb_icon_20, g.gid.index, w, &h);
    for (int y = 0; y < h && y < 24; y++) for (int x = 0; x < *w; x++, bit++)
        if (in[bit >> 3] >> (7 - (bit & 7)) & 1) rows[y] |= 0x80000000u >> x;
    return h;
}

uint32_t ui_utf8_next(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    if (!s[0]) return 0;
    uint32_t cp;
    int n;
    if (s[0] < 0x80u) { *p += 1; return s[0]; }
    else if (s[0] >= 0xC2u && s[0] < 0xE0u) { cp = s[0] & 0x1Fu; n = 1; }
    else if (s[0] >= 0xE0u && s[0] < 0xF0u) { cp = s[0] & 0x0Fu; n = 2; }
    else if (s[0] >= 0xF0u && s[0] < 0xF5u) { cp = s[0] & 0x07u; n = 3; }
    else { *p += 1; return '?'; }
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0u) != 0x80u) { *p += 1; return '?'; }
        cp = (cp << 6) | (s[i] & 0x3Fu);
    }
    *p += n + 1;
    return cp;
}

size_t ui_utf8_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return 0;
    size_t n = 0;
    const char *p = src ? src : "";
    for (;;) {
        const char *start = p;
        uint32_t cp = ui_utf8_next(&p);
        if (cp == 0) break;
        size_t len = (size_t)(p - start);
        if (n + len >= cap) break;
        if (cp < 0x20u || cp == 0x7Fu) { dst[n++] = ' '; continue; }
        if (len == 1 && (unsigned char)start[0] >= 0x80u) { dst[n++] = '?'; continue; }
        memcpy(dst + n, start, len);
        n += len;
    }
    dst[n] = '\0';
    return n;
}

int ui_text_width(const char *txt, int font) {
    const lv_font_t *f = ui_font(font);
    const char *p = txt ? txt : "";
    uint32_t cp = ui_utf8_next(&p);
    int w = 0;
    while (cp) {
        uint32_t next = ui_utf8_next(&p);
        w += lv_font_get_glyph_width(f, cp, next);
        cp = next;
    }
    return w;
}

static bool is_cjk(uint32_t c) {
    return (c >= 0x2E80u && c <= 0x9FFFu) || (c >= 0xF900u && c <= 0xFAFFu) || (c >= 0xFF00u && c <= 0xFFEFu);
}
static bool no_line_start(uint32_t c) {
    return c == 0x3001u || c == 0x3002u || c == 0xFF0Cu || c == 0xFF1Au || c == 0xFF1Bu || c == 0xFF1Fu ||
           c == 0xFF01u || c == 0xFF09u || c == 0x300Du || c == 0x201Du || c == 0x300Bu ||
           c == ',' || c == '.' || c == ')' || c == '!' || c == '?' || c == ':' || c == ';';
}
static bool no_line_end(uint32_t c) {
    return c == 0xFF08u || c == 0x300Cu || c == 0x201Cu || c == 0x300Au || c == '(';
}

size_t ui_line_break(const char *txt, int font, int max_w) {
    const lv_font_t *f = ui_font(font);
    const char *p = txt;
    const char *best = NULL;
    uint32_t cp = ui_utf8_next(&p);
    const char *after = p;
    int w = 0;
    while (cp && cp != '\n') {
        const char *peek = after;
        uint32_t next = ui_utf8_next(&peek);
        w += lv_font_get_glyph_width(f, cp, next);
        if (w > max_w && cp != ' ') {
            if (best) return (size_t)(best - txt);
            const char *prev = txt;                          // one word longer than the line
            for (const char *q = txt; q < after;) { prev = q; (void)ui_utf8_next(&q); }
            return prev > txt ? (size_t)(prev - txt) : (size_t)(after - txt);
        }
        if (cp == ' ') best = after;
        else if ((is_cjk(cp) || is_cjk(next)) && !no_line_start(next) && !no_line_end(cp)) best = after;
        cp = next;
        after = peek;
    }
    return cp == '\n' ? (size_t)(after - txt - 1) : (size_t)(after - txt);
}
