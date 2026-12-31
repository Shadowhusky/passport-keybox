// 2FA codes, saved logins, media, slides and mouse pages.
#include "ui_core.h"
#include "ui_live_api.h"
#include "kb_input.h"
#include "hid_engine.h"
#include "hid_defs.h"
#include "store.h"
#include "rec_fmt.h"
#include "totp.h"
#include "crypto_hash.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define FOCUS_DELAY_MS 3000u

static int s_page;
static uint32_t s_enter_ms;        // restarts the scrolling of long names
static uint32_t s_draw_ms;
static bool s_draw_now, s_shown;     // s_shown: this page has been on the screen

static bool s_armed;               // counting down before typing
static uint32_t s_fire_ms;
static bool s_totp_enter;
static bool s_reveal;

static int s_media_sel;

static bool s_pointer, s_black;
static int s_slides;
static int s_last_act;             // index into SLIDE_ACTS
static uint32_t s_act_ms;

enum { MOUSE_V, MOUSE_H, MOUSE_WHEEL, MOUSE_MODES };
static int s_mouse_mode;
static int s_steps_left, s_dx, s_dy;
static uint32_t s_step_ms;
static int s_cx, s_cy;             // the on-screen cursor, only a visual echo
static int s_lit_btn;
static uint32_t s_lit_until;

static const struct { Tr name; const char *icon; uint16_t usage; } MEDIA[6] = {
    { { "Volume +", "音量加" },     IC_SPEAKER,     KB_CC_VOL_UP },
    { { "Volume -", "音量减" },     IC_SPEAKER_LOW, KB_CC_VOL_DOWN },
    { { "Previous", "上一首" },     IC_PREV,        KB_CC_PREV },
    { { "Next", "下一首" },         IC_NEXT,        KB_CC_NEXT },
    { { "Play/Pause", "播放/暂停" }, IC_PLAY,       KB_CC_PLAY_PAUSE },
    { { "Mute", "静音" },           IC_MUTE,        KB_CC_MUTE },
};
enum { MEDIA_NEXT = 3, MEDIA_PLAY = 4, MEDIA_MUTE = 5 };

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }
static bool until(uint32_t deadline, uint32_t now) { return (int32_t)(deadline - now) > 0; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void wipe(void *p, size_t n) {
    volatile uint8_t *b = p;
    while (n--) *b++ = 0;
}

static void toast(const char *msg, bool warn) {
    ui_toast(msg, warn, 0);
    s_draw_now = true;
}

static bool need_computer(void) {
    if (hid_engine_link_state() != 0) return true;
    toast(ui_no_computer(), true);
    return false;
}

static bool clock_ok(void) { return time(NULL) >= (time_t)1700000000; }

static void draw_link(int y) {
    int link = hid_engine_link_state();
    const char *txt = link == 1 ? T("Typing over Bluetooth", "通过蓝牙输入")
                    : link == 2 ? T("Typing over USB", "通过 USB 输入")
                    : link == 3 ? T("Typing over Wi-Fi", "通过 Wi-Fi 输入")
                                : T("No computer connected", "未连接电脑");
    ui_text(txt, 12, y, 216, AL_CENTER, link ? C_TEXT : C_HOT, F_XS);
}

// ---------- records ----------

static bool read_totp(int slot, kb_totp_rec_t *out) {
    memset(out, 0, sizeof(*out));
    return slot >= 0 && slot < KB_MAX_TOTP && store_totp_read(slot, out) == 1;
}

static bool read_login(int slot, kb_cred_rec_t *out) {
    memset(out, 0, sizeof(*out));
    return slot >= 0 && slot < KB_MAX_VAULT && store_vault_read(slot, out) == 1;
}

static bool totp_code(const kb_totp_rec_t *rec, char out[16]) {
    uint8_t key[64];
    out[0] = '\0';
    int len = kb_base32_decode(rec->b32, key, sizeof(key));
    // Codes always use UTC; the time zone setting must never shift them.
    if (len > 0 && kb_totp_compute(kb_hmac_digest, rec->algo ? 1 : 0, key, (size_t)len, (uint64_t)time(NULL),
                                   rec->period ? rec->period : 30, rec->digits, out) != 0)
        out[0] = '\0';
    wipe(key, sizeof(key));
    return out[0] != '\0';
}

static bool slot_used(int slot) {
    bool ok;
    if (s_page == PG_TOTP_LIVE) {
        kb_totp_rec_t t;
        ok = read_totp(slot, &t);
        wipe(&t, sizeof(t));
    } else {
        kb_cred_rec_t c;
        ok = read_login(slot, &c);
        wipe(&c, sizeof(c));
    }
    return ok;
}

static void step_slot(int dir) {
    int max = s_page == PG_TOTP_LIVE ? KB_MAX_TOTP : KB_MAX_VAULT;
    int cur = clampi(g_ui.param, 0, max - 1);
    s_armed = false;
    s_reveal = false;
    for (int i = 1; i < max; i++) {
        int slot = (cur + dir * i + max * 2) % max;
        if (!slot_used(slot)) continue;
        g_ui.param = slot;
        s_enter_ms = clock_ms();
        s_draw_now = true;
        return;
    }
    toast(T("This is the only one", "只有这一个"), false);
}

// ---------- typing ----------

static bool typeable(const char *s) {
    for (; *s; s++) if (!kb_hid_char(*s).key) return false;
    return true;
}

static void arm(void) {
    if (s_armed) {
        s_armed = false;
        toast(T("Cancelled", "已取消"), false);
        return;
    }
    if (!need_computer()) return;
    if (s_page == PG_TOTP_LIVE) {
        kb_totp_rec_t rec;
        char code[16];
        if (!clock_ok()) { toast(T("Set the clock first: Settings, Set clock", "请先校准时间：设置里的“校准时间”"), true); return; }
        bool ok = read_totp(g_ui.param, &rec) && totp_code(&rec, code);
        wipe(&rec, sizeof(rec));
        wipe(code, sizeof(code));
        if (!ok) { toast(T("This secret is not valid", "这个密钥无效"), true); return; }
    } else {
        kb_cred_rec_t rec;
        bool ok = read_login(g_ui.param, &rec);
        bool plain = ok && typeable(rec.user) && typeable(rec.pass);
        wipe(&rec, sizeof(rec));
        if (!ok) return;
        if (!plain) { toast(T("It has characters a keyboard cannot type", "含有键盘打不出的字符，无法输入"), true); return; }
    }
    g_ui.toast_until = clock_ms();
    s_fire_ms = clock_ms() + FOCUS_DELAY_MS;
    s_armed = true;
    s_draw_now = true;
}

static void fire(void) {
    s_armed = false;
    if (!need_computer()) return;
    bool ok = false;
    if (s_page == PG_TOTP_LIVE) {
        kb_totp_rec_t rec;
        char code[16];
        ok = read_totp(g_ui.param, &rec) && clock_ok() && totp_code(&rec, code);
        if (ok) {
            hid_engine_send_text(code, 0);
            if (s_totp_enter) hid_engine_send_key(0, KB_K_ENTER);
        }
        wipe(code, sizeof(code));
        wipe(&rec, sizeof(rec));
    } else {
        kb_cred_rec_t rec;
        ok = read_login(g_ui.param, &rec);
        if (ok) hid_engine_send_login(rec.user, rec.pass, (rec.flags & 1) != 0);
        wipe(&rec, sizeof(rec));
    }
    toast(ok ? T("Typing now", "正在输入") : T("Nothing was typed", "没有输入任何内容"), !ok);
}

// ---------- 2FA and logins ----------

static void draw_countdown(uint32_t now) {
    char num[8];
    uint32_t left = until(s_fire_ms, now) ? s_fire_ms - now : 0;
    snprintf(num, sizeof(num), "%u", (unsigned)clampi((int)((left + 999u) / 1000u), 1, 3));
    ui_fx(44, 264);
    int r = 24 + (int)(left % 1000u) * 9 / 1000;                    // closes in once a second
    for (int i = 0; i < 3; i++) fx_ping(60, 57, r + i, FX_RED);
    for (int i = 0; i < 24; i++) if (i * 125 < (int)left) fx_box(24 + i * 3, 126, 2, 3, FX_WHITE);
    ui_text_mid(num, 118, 115, 60, C_HOT, F_3XL);
    ui_text_wrap(T("Click the box on your computer", "请点一下电脑上的输入框"), 18, 184, 204, 2, AL_CENTER, C_TEXT, F_M);
    ui_text_mid(T("OK cancels", "按确定键取消"), 120, 238, 204, C_MUTED, F_S);
}

static void draw_empty(uint32_t now) {
    ui_fx(80, 262);
    fx_sprite(SP_HUSKY, now, 131);
    const char *head = T("Nothing saved here", "这里还没有内容");
    ui_text_mid(head, 120, 72, 204, C_TEXT, ui_text_width(head, F_L) <= 204 ? F_L : F_M);
}

static void draw_enter_row(int y, bool on) {
    ui_text(T("Then press Enter", "输入后按回车"), 18, y, 150, AL_LEFT, C_TEXT, F_S);
    ui_text(on ? T("On", "开") : T("Off", "关"), 172, y, 50, AL_RIGHT, on ? C_TEXT : C_MUTED, F_S);
}

// A new code settles digit by digit, from the left.
static void scramble(char *code, uint32_t now) {
    static uint32_t shown, since;
    uint32_t key = ((uint32_t)time(NULL) / 30u << 8 | (uint32_t)(g_ui.param & 255)) + 1u;
    if (key != shown) { shown = key; since = now; }
    int done = (int)((now - since) / 45u) - 2;
    for (int i = 0; code[i]; i++) if (i >= done && code[i] != ' ') code[i] = (char)('0' + fx_hash(now / 40u * 16u + (uint32_t)i) % 10u);
}

static void draw_totp(uint32_t now) {
    kb_totp_rec_t rec;
    if (!read_totp(g_ui.param, &rec)) { draw_empty(now); return; }
    if (s_armed) {
        draw_countdown(now);
    } else if (!clock_ok()) {
        ui_icon(IC_CLOCK, 120, 96, 36, C_HOT);
        ui_text_wrap(T("The clock is not set yet. Plug into your Mac or use Set clock.", "时间还没校准。连接 Mac，或使用“校准时间”。"),
                     18, 130, 204, 4, AL_CENTER, C_TEXT, F_M);
        draw_link(242);
    } else {
        int period = rec.period ? rec.period : 30;
        int left = kb_otp_remaining(period, (uint64_t)time(NULL));
        char code[16], shown[20] = "", secs[24];
        bool ok = totp_code(&rec, code);
        int half = rec.digits == 8 ? 4 : 3;
        if (ok) snprintf(shown, sizeof(shown), "%.*s %s", half, code, code + half);
        if (ok && !ui_is_dimmed()) scramble(shown, now);
        ui_text_mid(ok ? shown : T("Bad secret", "密钥无效"), 118, 74, 216, ok ? C_TEXT : C_HOT, ok ? rec.digits == 8 ? F_XL : F_2XL : F_L);
        ui_fx(98, 230);
        fx_ring(60, 82, 32, (int)((left * 30 + period - 1) / period), left <= 5 ? FX_RED : FX_WHITE);
        snprintf(secs, sizeof(secs), "%d", left);
        ui_text_mid(secs, 120, 164, 80, left <= 5 ? C_HOT : C_TEXT, F_XL);
        wipe(code, sizeof(code));
        wipe(shown, sizeof(shown));
        draw_link(242);
    }
    wipe(&rec, sizeof(rec));
}

static void draw_login(uint32_t now) {
    kb_cred_rec_t rec;
    if (!read_login(g_ui.param, &rec)) { draw_empty(now); return; }
    if (s_armed) {
        draw_countdown(now);
    } else {
        ui_text(T("User name", "用户名"), 18, 54, 204, AL_LEFT, C_MUTED, F_S);
        ui_text_marquee(rec.user[0] ? rec.user : "-", 18, 74, 204, C_TEXT, F_L, s_enter_ms, now);
        ui_rect(18, 110, 204, 1, C_TEXT, 0);
        ui_text(T("Password", "密码"), 18, 120, 204, AL_LEFT, C_MUTED, F_S);
        if (s_reveal) ui_text_wrap(rec.pass, 18, 141, 204, 4, AL_LEFT, C_TEXT, F_M);
        else for (int i = 0; i < 10; i++) ui_rect(18 + i * 18, 150, 10, 10, C_TEXT, 0);
        if (!s_reveal) {
            ui_rect(18, 178, 204, 1, C_TEXT, 0);
            draw_enter_row(192, rec.flags & 1);
        }
        draw_link(246);
    }
    wipe(&rec, sizeof(rec));
}

// ---------- media ----------

static void send_media(int i) {
    if (!need_computer()) return;
    s_lit_btn = i;
    s_lit_until = clock_ms() + 220u;
    s_draw_now = true;
    if (hid_engine_send_consumer(MEDIA[i].usage) <= 0) toast(T("Busy, try again", "正忙，请再试一次"), true);
}

static void draw_media(uint32_t now) {
    static int bx, by;
    int x0 = 12 + (s_media_sel % 2) * 110, y0 = 52 + (s_media_sel / 2) * 65;
    if (!s_shown) { bx = x0; by = y0; }
    for (int i = 0; i < 6; i++) {
        int x = 12 + (i % 2) * 110, y = 52 + (i / 2) * 65;
        bool lit = i != s_media_sel && i == s_lit_btn && until(s_lit_until, now);
        ui_box(x, y, 106, 60, lit ? C_HOT : C_BG);
        ui_icon(MEDIA[i].icon, x + 53, y + 20, 22, lit ? C_INK : C_TEXT);
        ui_text_mid(tr(MEDIA[i].name), x + 53, y + 44, 98, lit ? C_INK : C_TEXT, F_S);
    }
    ui_select(ui_glide(&bx, x0) + 2, ui_glide(&by, y0) + 2, 102, 56, s_media_sel == s_lit_btn && until(s_lit_until, now) ? C_HOT : C_TEXT);
    draw_link(249);
}

// ---------- slides ----------

enum { ACT_NONE, ACT_PREV, ACT_NEXT, ACT_SPACE, ACT_BLACK, ACT_CLICK, ACT_MOVE };
static const struct { Tr name; const char *icon; } SLIDE_ACTS[] = {
    { { "Ready", "准备好了" }, IC_SLIDES }, { { "Previous slide", "上一页" }, IC_PREV },
    { { "Next slide", "下一页" }, IC_NEXT }, { { "Space bar", "空格键" }, IC_PLAY },
    { { "Screen black", "黑屏" }, IC_SLIDES }, { { "Click", "单击" }, IC_CROSSHAIR },
    { { "Pointer moved", "指针已移动" }, IC_CROSSHAIR },
};

static void did(int act) {
    s_last_act = act;
    s_act_ms = clock_ms();
    s_draw_now = true;
}

static void slide_key(uint8_t key, int act, int delta) {
    if (!need_computer()) return;
    hid_engine_send_key(0, key);
    s_slides += delta;
    s_black = false;             // Keynote and PowerPoint leave the black screen on any slide key
    did(act);
}

static void toggle_black(void) {
    if (!need_computer()) return;
    kb_hid_keycode_t b = kb_hid_char('b');
    hid_engine_send_key(b.mod, b.key);
    s_black = !s_black;
    did(s_black ? ACT_BLACK : ACT_NONE);
}

static void slide_card(int x, int act) {
    if (x <= -80 || x >= FX_W) return;
    fx_box(x, 30, 80, 48, FX_WHITE);
    fx_box(x + 1, 31, 78, 46, FX_NONE);
    if (s_black) { fx_shade_box(x + 1, 31, 78, 46, 3, FX_GREY); return; }
    fx_box(x + 1, 31, 78, 4, act == ACT_CLICK ? FX_RED : FX_GREY);
}

static void draw_slides(uint32_t now) {
    enum { TURN_MS = 240 };
    char num[12];
    uint32_t age = now - s_act_ms;
    int dir = s_last_act == ACT_PREV ? -1 : s_last_act == ACT_NEXT || s_last_act == ACT_SPACE ? 1 : 0;
    bool turning = dir && age < TURN_MS;
    int off = turning ? dir * (int)((TURN_MS - age) * (TURN_MS - age) * 100u / (TURN_MS * TURN_MS)) : 0;
    ui_fx(48, 170);
    slide_card(20 + off, s_last_act);
    if (turning) slide_card(20 + off - dir * 100, ACT_NONE);
    if (s_last_act == ACT_CLICK && age < 400u) fx_ping(60, 56, 4 + (int)age / 25, FX_RED);
    if (s_pointer) ui_icon(IC_CROSSHAIR, 120, 114, 36, C_TEXT);
    else if (!turning && !s_black) {
        snprintf(num, sizeof(num), s_slides ? "%+d" : "0", s_slides);
        ui_text_mid(num, 120, 114, 140, C_TEXT, F_2XL);
    }
    ui_text_mid(s_black ? T("Black screen", "现在是黑屏") : tr(SLIDE_ACTS[s_last_act].name), 120, 186, 208, C_TEXT, F_L);
    ui_text_mid(s_pointer ? T("Moves the mouse, OK clicks", "上下键移动鼠标，确定键单击") : T("Slides moved", "已翻页数"),
                120, 218, 212, C_MUTED, F_XS);
    draw_link(240);
}

// ---------- mouse ----------

static const char *mouse_mode_name(void) {
    return s_mouse_mode == MOUSE_V ? T("Up and down", "上下移动")
         : s_mouse_mode == MOUSE_H ? T("Left and right", "左右移动") : T("Scroll", "滚动");
}

static void move_echo(int dx, int dy) {
    s_cx = clampi(s_cx + dx / 2, 40, 200);
    s_cy = clampi(s_cy + dy / 2, 106, 218);
}

static void light(int btn) {
    s_lit_btn = btn;
    s_lit_until = clock_ms() + 200u;
    s_draw_now = true;
}

static void mouse_go(int btn) {
    if (!need_computer()) return;
    int dir = btn == KB_BTN_UP ? -1 : 1;
    light(btn);
    if (s_mouse_mode == MOUSE_WHEEL) {
        hid_engine_mouse_step(0, 0, (int8_t)(-dir * 3));
        move_echo(0, dir * 24);
        return;
    }
    s_steps_left = 6;
    s_dx = s_mouse_mode == MOUSE_H ? dir * 15 : 0;
    s_dy = s_mouse_mode == MOUSE_V ? dir * 15 : 0;
    s_step_ms = clock_ms();
}

static void mouse_click(uint8_t button) {
    if (!need_computer()) return;
    hid_engine_mouse_click(button);
    light(KB_BTN_OK);
    if (button == KB_MOUSE_RIGHT) toast(T("Right click", "右键单击"), false);
}

static void mouse_glide(uint32_t now) {
    if (s_steps_left <= 0 || until(s_step_ms, now)) return;
    s_step_ms = now + 33u;
    s_steps_left--;
    if (hid_engine_link_state() != 0) hid_engine_mouse_step((int8_t)s_dx, (int8_t)s_dy, 0);
    move_echo(s_dx, s_dy);
    s_draw_now = true;
}

static void draw_mouse(uint32_t now) {
    static const uint8_t arrow[11] = { 0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xF0, 0xD8, 0x98, 0x0C };
    bool click = s_lit_btn == KB_BTN_OK && until(s_lit_until, now);
    int x = s_cx / 2, y = s_cy / 2;
    ui_icon(IC_MOUSE, 28, 63, 22, C_TEXT);
    ui_text(mouse_mode_name(), 46, 54, 176, AL_LEFT, C_TEXT, F_M);
    ui_box(12, 84, 216, 156, C_BG);
    ui_fx(86, 238);
    for (int j = 46; j < 118; j += 6) for (int i = 12; i < 110; i += 6) fx_dot(i, j, FX_GREY);
    if (s_mouse_mode != MOUSE_H) fx_line(x, 44, x, 117, FX_GREY);
    if (s_mouse_mode == MOUSE_H) fx_line(8, y, 111, y, FX_GREY);
    if (s_mouse_mode == MOUSE_WHEEL) for (int i = -3; i <= 3; i++) fx_box(x - 6, y + i * 8, 13, 1, FX_GREY);
    for (int j = 0; j < 11; j++) for (int i = 0; i < 8; i++) if (arrow[j] >> (7 - i) & 1) fx_dot(x + i, y + j, click ? FX_RED : FX_WHITE);
    if (click) fx_ping(x, y, 4 + (int)(200u - (s_lit_until - now)) / 18, FX_RED);
    draw_link(246);
}

// ---------- page plumbing ----------

static void draw(uint32_t now) {
    const char *title = s_page == PG_TOTP_LIVE ? T("2FA code", "动态验证码") : s_page == PG_VAULT_LIVE ? T("Login", "登录信息")
                      : s_page == PG_MEDIA_REMOTE ? T("Media", "媒体控制") : s_page == PG_PRES_REMOTE ? T("Slides", "演示翻页")
                                                                                                    : T("Mouse", "鼠标");
    char label[40] = "";
    if (s_page == PG_TOTP_LIVE) {
        kb_totp_rec_t rec;
        if (read_totp(g_ui.param, &rec)) ui_utf8_copy(label, sizeof(label), rec.label);
        wipe(&rec, sizeof(rec));
    } else if (s_page == PG_VAULT_LIVE) {
        kb_cred_rec_t rec;
        if (read_login(g_ui.param, &rec)) ui_utf8_copy(label, sizeof(label), rec.label);
        wipe(&rec, sizeof(rec));
    }
    if (!ui_begin(label[0] ? "" : ui_caps(title))) { s_draw_now = true; return; }
    if (label[0]) ui_text_marquee(label, 18, 7, 152, C_TEXT, ui_text_width(label, F_LB) <= 152 ? F_LB : F_L, s_enter_ms, now);
    const char *type = s_armed ? T("Cancel", "取消") : T("Type", "输入");
    switch (s_page) {
    case PG_TOTP_LIVE:
        draw_totp(now);
        ui_legend_tap(T("Prev", "上一个"), type, T("Next", "下一个"));
        ui_legend_hold(s_totp_enter ? T("No Enter", "不回车") : T("+ Enter", "加回车"), "");
        break;
    case PG_VAULT_LIVE:
        draw_login(now);
        ui_legend_tap(T("Prev", "上一个"), type, T("Next", "下一个"));
        ui_legend_hold(s_reveal ? T("Hide", "隐藏") : T("Show", "显示"), "");
        break;
    case PG_MEDIA_REMOTE:
        draw_media(now);
        ui_legend_tap(T("Move", "上移"), T("Send", "发送"), T("Move", "下移"));
        ui_legend_hold(T("Mute", "静音"), T("Next", "下一首"));
        break;
    case PG_PRES_REMOTE:
        draw_slides(now);
        if (s_pointer) ui_legend_tap(T("Up", "上移"), T("Click", "单击"), T("Down", "下移"));
        else ui_legend_tap(T("Prev", "上一页"), T("Space", "空格"), T("Next", "下一页"));
        ui_legend_hold(T("Black", "黑屏"), s_pointer ? T("Slides", "翻页") : T("Laser", "指针"));
        break;
    default:
        draw_mouse(now);
        if (s_mouse_mode == MOUSE_H) ui_legend_tap(T("Left", "左移"), T("Click", "单击"), T("Right", "右移"));
        else ui_legend_tap(T("Up", "上移"), T("Click", "单击"), T("Down", "下移"));
        ui_legend_hold(T("Mode", "模式"), T("Right", "右键"));
        break;
    }
    ui_end();
    s_draw_ms = now;
    s_draw_now = false;
    s_shown = true;
}

bool keys_live_owns(int page) { return page >= PG_TOTP_LIVE && page <= PG_MOUSE_REMOTE; }

void keys_live_enter(int page, int param) {
    s_page = page;
    s_shown = false;
    g_ui.param = param;
    s_enter_ms = clock_ms();
    s_armed = s_totp_enter = s_reveal = false;
    s_media_sel = MEDIA_PLAY;
    s_pointer = s_black = false;
    s_slides = 0;
    s_last_act = ACT_NONE;
    s_act_ms = s_enter_ms - 1000u;
    s_lit_until = s_enter_ms;
    s_lit_btn = -1;
    s_mouse_mode = MOUSE_V;
    s_steps_left = 0;
    s_cx = 120;
    s_cy = 162;
    if ((page == PG_TOTP_LIVE || page == PG_VAULT_LIVE) && !slot_used(param)) step_slot(1);
    draw(s_enter_ms);
}

void keys_live_leave(void) {
    s_armed = s_reveal = false;
    s_steps_left = 0;
    s_page = 0;
}

static void slides_input(int kind, int btn) {
    if (kind == KB_ACT_LONG) {
        if (btn == KB_BTN_UP) { toggle_black(); return; }
        s_pointer = !s_pointer;
        s_last_act = ACT_NONE;
        s_draw_now = true;
        return;
    }
    if (!s_pointer) {
        if (btn == KB_BTN_UP) slide_key(KB_K_LEFT, ACT_PREV, -1);
        else if (btn == KB_BTN_DOWN) slide_key(KB_K_RIGHT, ACT_NEXT, 1);
        else slide_key(KB_K_SPACE, ACT_SPACE, 1);
        return;
    }
    if (!need_computer()) return;
    if (btn == KB_BTN_OK) { hid_engine_mouse_click(KB_MOUSE_LEFT); did(ACT_CLICK); }
    else { hid_engine_mouse_step(0, btn == KB_BTN_UP ? -28 : 28, 0); did(ACT_MOVE); }
}

void keys_live_key(int kind, int btn) {
    bool tap = kind == KB_ACT_TAP;
    int dir = btn == KB_BTN_UP ? -1 : 1;
    switch (s_page) {
    case PG_TOTP_LIVE:
    case PG_VAULT_LIVE:
        if (tap && btn == KB_BTN_OK) arm();
        else if (tap) step_slot(dir);
        else if (btn == KB_BTN_UP) {
            if (s_page == PG_TOTP_LIVE) s_totp_enter = !s_totp_enter;
            else s_reveal = !s_reveal;
        }
        break;
    case PG_MEDIA_REMOTE:
        if (tap && btn == KB_BTN_OK) send_media(s_media_sel);
        else if (tap) s_media_sel = (s_media_sel + dir + 6) % 6;
        else send_media(btn == KB_BTN_UP ? MEDIA_MUTE : MEDIA_NEXT);
        break;
    case PG_PRES_REMOTE:
        slides_input(kind, btn);
        break;
    case PG_MOUSE_REMOTE:
        if (!tap && btn == KB_BTN_UP) { s_mouse_mode = (s_mouse_mode + 1) % MOUSE_MODES; s_steps_left = 0; }
        else if (!tap) mouse_click(KB_MOUSE_RIGHT);
        else if (btn == KB_BTN_OK) mouse_click(KB_MOUSE_LEFT);
        else mouse_go(btn);
        break;
    default:
        break;
    }
    s_draw_now = true;
}

void keys_live_tick(uint32_t now) {
    if (!s_page) return;
    if (s_armed && !until(s_fire_ms, now)) fire();
    if (s_page == PG_MOUSE_REMOTE) mouse_glide(now);
    if (s_draw_now || now - s_draw_ms >= (ui_is_dimmed() ? 1000u : 40u)) draw(now);
}
