// Immediate-mode canvas: one LVGL object paints a display list, so a page costs no widgets and no per-frame heap.
#include "ui_core.h"
#include "bsp_display.h"
#include "bsp_battery.h"
#include "hid_engine.h"
#include "radio_mgr.h"
#include "kb_bt.h"
#include "app_kb.h"
#include "esp_timer.h"
#include "lvgl_private.h"
#include <stdio.h>
#include <string.h>

#define SCREEN_W   240
#define SCREEN_H   320
#define MAX_CMDS   80
#define TEXT_BYTES 1200
#define LOCK_MS    200

enum { CMD_RECT, CMD_RING, CMD_TEXT, CMD_ICON };

typedef struct {
    uint8_t type, font, radius, border;
    int16_t x, y, w, h;
    int16_t shift;       // CMD_TEXT: marquee offset inside the clip box
    uint16_t text;       // offset into the frame's text
    uint32_t color;
} Cmd;

typedef struct {
    Cmd cmd[MAX_CMDS];
    char text[TEXT_BYTES];
    int n;
    uint16_t used;
    int16_t fx_y0, fx_y1;        // rows which show the canvas of fx.h
    FxInvert turn;
} Frame;

static Frame s_frame[2];
static int s_front;                  // the frame LVGL paints; the other one is being built
static lv_obj_t *s_root, *s_canvas, *s_qr;
static int s_legend_top;
static uint16_t s_row_sum[FX_H];     // what each row of the canvas looked like on the screen
static FxBox s_paper;                // the QR code, which nothing may be mixed into
static lv_timer_t *s_curtain, *s_boot;
static volatile int s_veil;
static uint32_t s_typed_sum, s_typed_ms;

static Frame *back(void) { return &s_frame[s_front ^ 1]; }

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

static void paint(lv_event_t *e) {
    lv_layer_t *layer = lv_event_get_layer(e);
    const Frame *f = &s_frame[s_front];
    const lv_area_t full = layer->_clip_area;
    for (int i = 0; i < f->n; i++) {
        const Cmd *c = &f->cmd[i];
        lv_area_t box = { c->x, c->y, c->x + c->w - 1, c->y + c->h - 1 };
        lv_area_t clip;
        if (!lv_area_intersect(&clip, &box, &full)) continue;
        if (c->type == CMD_RECT || c->type == CMD_RING) {
            lv_draw_rect_dsc_t d;
            lv_draw_rect_dsc_init(&d);
            d.radius = c->radius;
            if (c->type == CMD_RECT) {
                d.bg_color = lv_color_hex(c->color);
                d.bg_opa = LV_OPA_COVER;
            } else {
                d.bg_opa = LV_OPA_TRANSP;
                d.border_color = lv_color_hex(c->color);
                d.border_width = c->border;
                d.border_opa = LV_OPA_COVER;
            }
            lv_draw_rect(layer, &d, &box);
            continue;
        }
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d);
        d.text = f->text + c->text;
        d.font = c->type == CMD_ICON ? ui_icon_font(c->font) : ui_font(c->font);
        d.color = lv_color_hex(c->color);
        d.flag = LV_TEXT_FLAG_EXPAND;
        lv_area_t at = { c->x - c->shift, c->y, c->x - c->shift + 2000, c->y + c->h - 1 };
        layer->_clip_area = clip;
        lv_draw_label(layer, &d, &at);
        layer->_clip_area = full;
    }
}

void ui_compose(int x1, int y1, int x2, int y2, uint8_t *px, size_t stride) {
    const Frame *f = &s_frame[s_front];
    fx_compose(x1, y1, x2, y2, px, stride, f->fx_y0, f->fx_y1, &s_paper, &f->turn, s_veil);
}

static void lift_curtain(lv_timer_t *t) {
    s_veil = s_veil > 6 ? s_veil - 6 : 0;
    lv_obj_invalidate(s_canvas);
    if (!s_veil) lv_timer_pause(t);
}

static void shell_locked(void) {
    if (s_canvas) return;
    s_root = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_root);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    s_canvas = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_canvas);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_obj_set_size(s_canvas, SCREEN_W, SCREEN_H);
    lv_obj_add_event_cb(s_canvas, paint, LV_EVENT_DRAW_MAIN, NULL);
    s_curtain = lv_timer_create(lift_curtain, 40, NULL);
    lv_timer_pause(s_curtain);
    lv_screen_load(s_root);
}

void ui_dissolve(void) {
    if (!s_canvas || !bsp_lvgl_lock(LOCK_MS)) return;
    s_veil = 12;
    lv_obj_invalidate(s_canvas);
    lv_timer_reset(s_curtain);
    lv_timer_resume(s_curtain);
    s_typed_sum = 0;
    bsp_lvgl_unlock();
}

void ui_init_shell(void) {
    if (!bsp_lvgl_lock(400)) return;
    shell_locked();
    bsp_lvgl_unlock();
}

void ui_base_screen_root(lv_obj_t **root_out) { if (root_out) *root_out = s_root; }

void ui_qr_plate(int x, int y, int size) { ui_rect(x - 8, y - 8, size + 16, size + 16, 0xFFFFFF, 0); }

void ui_qr_show(const char *data, int x, int y, int size) {
    if (s_qr || !bsp_lvgl_lock(400)) return;
    s_qr = lv_qrcode_create(s_root);
    if (s_qr) {
        lv_qrcode_set_size(s_qr, size);
        lv_qrcode_set_dark_color(s_qr, lv_color_hex(0x000000));
        lv_qrcode_set_light_color(s_qr, lv_color_hex(0xFFFFFF));
        lv_obj_set_pos(s_qr, x, y);
        lv_qrcode_set_data(s_qr, data);
        (void)lv_qrcode_render(s_qr);
        s_paper = (FxBox){ (int16_t)x, (int16_t)y, (int16_t)size, (int16_t)size };
    }
    bsp_lvgl_unlock();
}

void ui_qr_hide(void) {
    if (!s_qr || !bsp_lvgl_lock(1000)) return;
    lv_obj_delete(s_qr);
    s_qr = NULL;
    s_paper.w = 0;
    bsp_lvgl_unlock();
}

// ---------- drawing ----------

static Cmd *push(int type, int x, int y, int w, int h, uint32_t color) {
    Frame *f = back();
    if (f->n >= MAX_CMDS || w <= 0 || h <= 0) return NULL;
    Cmd *c = &f->cmd[f->n++];
    memset(c, 0, sizeof(*c));
    c->type = (uint8_t)type;
    c->x = (int16_t)x; c->y = (int16_t)y; c->w = (int16_t)w; c->h = (int16_t)h;
    c->color = color;
    return c;
}

void ui_rect(int x, int y, int w, int h, uint32_t color, int radius) {
    Cmd *c = push(CMD_RECT, x, y, w, h, color);
    if (c && radius * 2 >= (w < h ? w : h)) c->radius = (uint8_t)radius;   // square corners; only full circles stay round
}

void ui_box(int x, int y, int w, int h, uint32_t fill) {
    ui_rect(x, y, w, h, fill == C_HOT ? C_HOT : C_TEXT, 0);
    if (fill != C_TEXT && fill != C_HOT) ui_rect(x + 2, y + 2, w - 4, h - 4, fill, 0);
}

void ui_panel(int x, int y, int w, int h) { ui_box(x, y, w, h, C_BG); }

void ui_fx(int y0, int y1) {
    Frame *f = back();
    fx_clear();
    f->fx_y0 = (int16_t)(y0 & ~1);
    f->fx_y1 = (int16_t)((y1 + 1) & ~1);
}

void ui_select(int x, int y, int w, int h, uint32_t fill) {
    back()->turn = (FxInvert){ { (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h }, lv_color_to_u16(lv_color_hex(fill)) };
}

int ui_glide(int *pos, int target) {
    int d = target - *pos;
    *pos = d > -3 && d < 3 ? target : *pos + d * 2 / 5 + (d > 0 ? 1 : -1);
    return *pos;
}

void ui_ring(int x, int y, int w, int h, uint32_t color, int radius, int border) {
    Cmd *c = push(CMD_RING, x, y, w, h, color);
    if (c) { c->radius = (uint8_t)radius; c->border = (uint8_t)border; }
}

// Copies `len` bytes plus an optional tail into the frame text and returns the offset, or -1 when full.
static int keep_text(const char *s, size_t len, const char *tail) {
    Frame *f = back();
    size_t tl = strlen(tail);
    if ((size_t)f->used + len + tl + 1 > TEXT_BYTES) return -1;
    int at = f->used;
    memcpy(f->text + at, s, len);
    memcpy(f->text + at + len, tail, tl + 1);
    f->used = (uint16_t)(at + len + tl + 1);
    return at;
}

static void text_run(const char *s, size_t len, const char *tail, int x, int y, int w, int clip_w, int shift,
                     uint32_t color, int font) {
    int at = keep_text(s, len, tail);
    if (at < 0) return;
    (void)w;
    Cmd *c = push(CMD_TEXT, x, y, clip_w, ui_font(font)->line_height, color);
    if (c) { c->text = (uint16_t)at; c->font = (uint8_t)font; c->shift = (int16_t)shift; }
}

void ui_text(const char *txt, int x, int y, int w, int align, uint32_t color, int font) {
    if (!txt || !txt[0]) return;
    int tw = ui_text_width(txt, font);
    size_t len = strlen(txt);
    const char *tail = "";
    if (tw > w) {
        const lv_font_t *f = ui_font(font);
        int room = w - 3 * lv_font_get_glyph_width(f, '.', '.');
        const char *p = txt;
        tw = 0;
        len = 0;
        for (;;) {
            uint32_t cp = ui_utf8_next(&p);
            if (!cp) break;
            int gw = lv_font_get_glyph_width(f, cp, 0);
            if (tw + gw > room) break;
            tw += gw;
            len = (size_t)(p - txt);
        }
        while (len > 0 && txt[len - 1] == ' ') len--;
        tail = "...";
        tw = w;
    }
    if (align == AL_CENTER) x += (w - tw) / 2;
    else if (align == AL_RIGHT) x += w - tw;
    text_run(txt, len, tail, x, y, tw, tw + 1, 0, color, font);
}

void ui_text_mid(const char *txt, int cx, int cy, int max_w, uint32_t color, int font) {
    ui_text(txt, cx - max_w / 2, cy - ui_font(font)->line_height / 2, max_w, AL_CENTER, color, font);
}

static int line_step(const char *txt, int font) {
    int extra = 2;
    for (const char *p = txt; p && *p; p++) if ((unsigned char)*p >= 0xE3u) { extra = 4; break; }   // Chinese needs more air
    return ui_font(font)->line_height + extra;
}

int ui_text_wrap(const char *txt, int x, int y, int w, int max_lines, int align, uint32_t color, int font) {
    int step = line_step(txt, font);
    int used = 0;
    for (int line = 0; txt && *txt && line < max_lines; line++) {
        size_t len = ui_line_break(txt, font, w);
        size_t vis = len;
        while (vis > 0 && txt[vis - 1] == ' ') vis--;
        char buf[160];
        bool last = line == max_lines - 1;
        ui_utf8_copy(buf, last || vis + 1 > sizeof(buf) ? sizeof(buf) : vis + 1, txt);
        ui_text(buf, x, y + used, w, align, color, font);
        used += step;
        txt += len;
        while (*txt == ' ' || *txt == '\n') txt++;
    }
    return used;
}

void ui_text_marquee(const char *txt, int x, int y, int w, uint32_t color, int font, uint32_t since_ms, uint32_t now) {
    int tw = ui_text_width(txt, font);
    if (tw <= w) { ui_text(txt, x, y, w, AL_LEFT, color, font); return; }
    int loop = tw + 36;
    uint32_t age = now - since_ms;
    int shift = age < 900u || (age - 900u) / 28u > (uint32_t)loop ? 0 : (int)((age - 900u) / 28u);   // goes round once
    text_run(txt, strlen(txt), "", x, y, tw, w, shift, color, font);
    if (shift > 0) text_run(txt, strlen(txt), "", x, y, tw, w, shift - loop, color, font);
}

void ui_icon(const char *icon, int cx, int cy, int px, uint32_t color) {
    if (!icon) return;
    const lv_font_t *f = ui_icon_font(px);
    const char *p = icon;
    lv_font_glyph_dsc_t g;
    memset(&g, 0, sizeof(g));
    if (!lv_font_get_glyph_dsc(f, &g, ui_utf8_next(&p), 0)) return;
    int at = keep_text(icon, strlen(icon), "");
    if (at < 0) return;
    int x = cx - g.box_w / 2 - g.ofs_x;
    int top = f->line_height - f->base_line - g.box_h - g.ofs_y;
    int y = cy - g.box_h / 2 - top;
    Cmd *c = push(CMD_ICON, x, y, g.adv_w + 2, f->line_height, color);
    if (c) { c->text = (uint16_t)at; c->font = (uint8_t)px; }
}

void ui_chip(const char *txt, int x, int y, int w, int h, uint32_t bg, uint32_t fg, int font) {
    ui_rect(x, y, w, h, bg, 0);
    ui_text_mid(txt, x + w / 2, y + h / 2, w - 8, fg, font);
}

void ui_bar(int x, int y, int w, int h, int permille, uint32_t color) {
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    ui_rect(x, y, w, h, C_PANEL2, 0);
    ui_rect(x, y, w * permille / 1000, h, color, 0);
}

// ---------- frame ----------

static void status_cluster(void) {
    int soc = bsp_battery_soc();
    int right = 222;
    if (soc >= 0 && soc <= 100) {
        uint32_t col = soc <= 15 ? C_HOT : C_TEXT;
        ui_ring(right - 24, 15, 22, 12, col, 0, 2);
        ui_rect(right - 2, 19, 2, 4, col, 0);
        int fill = 16 * soc / 100;
        ui_rect(right - 21, 18, fill < 2 ? 2 : fill, 6, col, 0);
        right -= 30;
    }
    const char *icon = IC_BT;
    uint32_t col = C_MUTED;
    int link = hid_engine_link_state();
    if (link == 2) { icon = IC_USB; col = C_TEXT; }
    else if (radio_kind() == KB_RADIO_WIFI) {
        icon = IC_WIFI;
        if (radio_wifi_connected()) col = C_TEXT;
    } else if (kb_bt_is_connected()) { icon = IC_BT_ON; col = C_TEXT; }
    else if (!kb_bt_is_on()) icon = IC_BT_OFF;
    ui_icon(icon, right - 8, 21, 14, col);
}

bool ui_begin_bare(void) {
    if (!bsp_lvgl_lock(LOCK_MS)) return false;
    shell_locked();
    memset(back()->text, 0, back()->used);   // passwords and codes pass through here
    back()->n = 0;
    back()->used = 0;
    back()->fx_y0 = back()->fx_y1 = 0;
    back()->turn.at.w = 0;
    s_legend_top = SCREEN_H - 14;
    return true;
}

const char *ui_caps(const char *txt) {
    static char up[64];
    if (ui_lang() == UI_LANG_ZH) return txt;
    size_t n = 0;
    for (; txt[n] && n < sizeof(up) - 1; n++) up[n] = txt[n] >= 'a' && txt[n] <= 'z' ? (char)(txt[n] - 32) : txt[n];
    up[n] = 0;
    return up;
}

enum { TYPING_MS = 170 };

bool ui_moving(void) { return s_typed_sum && now_ms() - s_typed_ms < TYPING_MS + 60u; }

static void head(const char *txt, int x, int cy, int max_w, uint32_t color, int font) {
    int y = cy - ui_font(font)->line_height / 2, n = 0;
    uint32_t sum = 2166136261u;
    for (const char *p = txt; *p; p++) sum = (sum ^ (uint8_t)*p) * 16777619u;
    if (sum != s_typed_sum) { s_typed_sum = sum; s_typed_ms = now_ms(); }
    uint32_t age = now_ms() - s_typed_ms;
    if (age >= TYPING_MS) { ui_text(txt, x, y, max_w, AL_LEFT, color, font); return; }
    for (const char *p = txt; ui_utf8_next(&p);) n++;
    const char *end = txt;
    for (int k = 1 + (int)age * n / TYPING_MS; k > 0 && ui_utf8_next(&end); k--) {}
    char part[64];
    size_t len = (size_t)(end - txt);
    ui_utf8_copy(part, len + 1 < sizeof(part) ? len + 1 : sizeof(part), txt);
    ui_text(part, x, y, max_w, AL_LEFT, color, font);
    int at = x + ui_text_width(part, font) + 2, wide = font >= F_XL ? 15 : 10, high = font >= F_XL ? 30 : 20;
    if (at + wide <= x + max_w) ui_rect(at, cy - high / 2, wide, high, color, 0);
}

void ui_head(const char *txt, int x, int cy, int max_w, uint32_t color) { head(txt, x, cy, max_w, color, ui_head_font(txt, max_w)); }

void ui_head_mid(const char *txt, int cy, int max_w, uint32_t color) {
    int w = ui_text_width(txt, ui_head_font(txt, max_w));
    if (w > max_w) w = max_w;
    ui_head(txt, 120 - w / 2, cy, w, color);
}

void ui_title(const char *title) {
    int font = ui_head_font(title, 154);
    if (font == F_XL) font = F_LB;
    if (ui_text_width(title, font) > 154 && s_typed_sum && !ui_moving())       // a long name goes by once
        ui_text_marquee(title, 18, 22 - ui_font(font)->line_height / 2, 154, C_TEXT, font, s_typed_ms, now_ms());
    else head(title, 18, 22, 162, C_TEXT, font);
    status_cluster();
    ui_rect(0, 41, SCREEN_W, 2, C_TEXT, 0);
}

bool ui_begin(const char *title) {
    if (!ui_begin_bare()) return false;
    ui_title(title);
    return true;
}

static void legend_cell(int x, int y, int w, const char *icon, const char *txt, bool active) {
    if (!txt || !txt[0]) return;
    ui_icon(icon, x + 7, y + 8, 14, active ? C_TEXT : C_MUTED);
    ui_text(txt, x + 16, y, w - 16, AL_LEFT, active ? C_TEXT : C_MUTED, F_XS);
}

void ui_legend_tap(const char *up, const char *ok, const char *down) {
    int y = 271;
    s_legend_top = 264;
    if (up[0] || ok[0] || down[0]) ui_text(T("Tap", "按"), 14, y, 30, AL_LEFT, C_MUTED, F_XS);
    legend_cell(44, y, 62, IC_UP, up, true);
    legend_cell(107, y, 62, IC_DOT, ok, true);
    legend_cell(168, y, 62, IC_DOWN, down, true);
}

void ui_legend_hold(const char *up, const char *down) { ui_legend_held(up, T("Back", "返回"), down, false); }

void ui_legend_held(const char *up, const char *ok, const char *down, bool bright) {
    int y = 293;
    ui_text(T("Hold", "长按"), 14, y, 30, AL_LEFT, C_MUTED, F_XS);
    legend_cell(44, y, 62, IC_UP, up, false);
    legend_cell(107, y, 62, IC_DOT, ok, bright);
    legend_cell(168, y, 62, IC_DOWN, down, false);
}

void ui_legend_list(void) { ui_legend_row(T("Move", "选择"), T("Open", "打开")); }

void ui_legend_row(const char *move, const char *ok) {
    int y = 293;
    s_legend_top = 284;
    ui_icon(IC_UP, 27, y + 5, 14, C_MUTED);
    ui_icon(IC_DOWN, 27, y + 12, 14, C_MUTED);
    ui_text(move, 38, y, 44, AL_LEFT, C_MUTED, F_XS);
    ui_icon(IC_DOT, 92, y + 8, 14, C_MUTED);
    ui_text(ok, 103, y, 40, AL_LEFT, C_MUTED, F_XS);
    ui_text(T("Hold: Back", "长按返回"), 144, y, 76, AL_RIGHT, C_MUTED, F_XS);
}

void ui_floor(int y) { s_legend_top = y; }

static void draw_toast(void) {
    if (!g_ui.toast[0] || (int32_t)(g_ui.toast_until - now_ms()) <= 0) return;
    int font = F_M;
    int step = line_step(g_ui.toast, font);
    int lines = 0;
    for (const char *p = g_ui.toast; *p && lines < 3; lines++) p += ui_line_break(p, font, 196);
    int h = 16 + lines * step;
    int y = s_legend_top - h - 4, cover = y - 2;
    Frame *f = back();
    for (int i = 0; i < f->n; i++) {                       // no half lines of text above it
        const Cmd *c = &f->cmd[i];
        if (c->type >= CMD_TEXT && c->h < 50 && c->y < cover && c->y + c->h > y + 4) cover = c->y;
    }
    if (cover < y - 2) ui_rect(0, cover, 226, y + h - cover, C_BG, 0);
    ui_rect(8, y - 2, 224, h + 4, C_BG, 0);
    fx_box(4, cover / 2, 112, (y + h + 2 - cover) / 2 + 1, FX_NONE);
    int w0, w1;
    if (fx_wave_rows(&w0, &w1) && w1 > cover && f->fx_y1 > cover) f->fx_y1 = (int16_t)cover;
    FxBox *turn = &f->turn.at;
    if (turn->w && turn->y < y + h && turn->y + turn->h > cover) turn->h = (int16_t)(turn->y < cover ? cover - turn->y : 0);
    ui_rect(10, y, 220, h, g_ui.toast_warn ? C_HOT : C_TEXT, 0);
    ui_text_wrap(g_ui.toast, 22, y + 9, 196, 3, AL_LEFT, C_INK, font);
}

static bool same(const Frame *a, const Cmd *x, const Frame *b, const Cmd *y) {
    if (x->type != y->type || x->font != y->font || x->radius != y->radius || x->border != y->border ||
        x->x != y->x || x->y != y->y || x->w != y->w || x->h != y->h || x->shift != y->shift || x->color != y->color)
        return false;
    return x->type < CMD_TEXT || strcmp(a->text + x->text, b->text + y->text) == 0;
}

static void invalidate(const Cmd *c) {
    lv_area_t a = { c->x, c->y, c->x + c->w, c->y + c->h };
    lv_obj_invalidate_area(s_canvas, &a);
}

void ui_end(void) {
    draw_toast();
    const Frame *was = &s_frame[s_front], *is = back();
    int n = was->n > is->n ? was->n : is->n;
    for (int i = 0; i < n; i++) {
        const Cmd *a = i < was->n ? &was->cmd[i] : NULL;
        const Cmd *b = i < is->n ? &is->cmd[i] : NULL;
        if (a && b && same(was, a, is, b)) continue;
        if (a) invalidate(a);
        if (b) invalidate(b);
    }
    if (memcmp(&was->turn, &is->turn, sizeof(is->turn)) != 0) {
        const FxInvert *t[2] = { &was->turn, &is->turn };
        for (int i = 0; i < 2; i++) if (t[i]->at.w) {
            lv_area_t a = { t[i]->at.x, t[i]->at.y, t[i]->at.x + t[i]->at.w - 1, t[i]->at.y + t[i]->at.h - 1 };
            lv_obj_invalidate_area(s_canvas, &a);
        }
    }
    int from = -1, w0 = 0, w1 = 0;
    bool wave = fx_wave_rows(&w0, &w1) && is->fx_y1;
    static uint16_t tick;
    tick = (uint16_t)(tick + 1u) | 1u;
    for (int y = 0; y <= FX_H; y++) {
        bool changed = false;
        if (y < FX_H && wave) {
            bool on = y * 2 + 1 >= w0 && y * 2 < w1 && y * 2 >= is->fx_y0 && y * 2 < is->fx_y1;
            changed = on || s_row_sum[y];
            s_row_sum[y] = on ? tick : 0;
        } else if (y < FX_H) {
            uint32_t sum = 0;
            if (y * 2 >= is->fx_y0 && y * 2 < is->fx_y1) {
                uint32_t part;
                for (int i = 0; i + 4 <= FX_W / 4; i += 4) { memcpy(&part, &fx_bits[y][i], 4); sum = (sum ^ part) * 0x9E3779B1u; sum ^= sum >> 15; }
                memcpy(&part, &fx_bits[y][FX_W / 4 - 4], 4);
                sum = (sum ^ part) * 0x9E3779B1u;
            }
            changed = s_row_sum[y] != (uint16_t)(sum >> 16);
            s_row_sum[y] = (uint16_t)(sum >> 16);
        }
        if (changed && from < 0) from = y;
        else if (!changed && from >= 0) {
            lv_area_t a = { 0, from * 2, SCREEN_W - 1, y * 2 - 1 };
            lv_obj_invalidate_area(s_canvas, &a);
            from = -1;
        }
    }
    s_front ^= 1;
    bsp_lvgl_unlock();
}

static void boot_frame(lv_timer_t *t) {
    static uint32_t since;
    uint32_t age = since ? now_ms() - since : 0;
    if (!since) since = now_ms();
    (void)t;
    if (!ui_begin_bare()) return;
    ui_fx(0, SCREEN_H);
    fx_sprite(SP_HUSKY, age, 106);
    int on = (int)(age * 12u / 1000u);                       // the bar shows that it is alive, not how much is left
    for (int i = 0; i < 12; i++) fx_box(24 + i * 6, 142, 4, 4, i == on % 12 ? FX_RED : i < on ? FX_WHITE : FX_GREY);
    ui_head_mid("KEYBOX", 246, 200, C_TEXT);
    ui_end();
}

void ui_boot_screen(void) {
    ui_dissolve();
    boot_frame(NULL);
    if (s_boot || !bsp_lvgl_lock(LOCK_MS)) return;
    s_boot = lv_timer_create(boot_frame, 60, NULL);
    bsp_lvgl_unlock();
}

void ui_boot_done(void) {
    if (!s_boot || !bsp_lvgl_lock(1000)) return;
    lv_timer_delete(s_boot);
    s_boot = NULL;
    bsp_lvgl_unlock();
}
