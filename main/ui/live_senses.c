// Pages that use what the badge can feel: the alarm clock with its sunrise, the guard dog, the state of the badge itself.
#include "ui_core.h"
#include "ui_live_api.h"
#include "app_kb.h"
#include "audio_kit.h"
#include "kb_input.h"
#include "mac_link.h"
#include "radio_mgr.h"
#include "senses.h"
#include "sense.h"
#include "store.h"
#include "wake_time.h"
#include "bsp_display.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int s_page;
static bool s_draw_now, s_moving;
static uint32_t s_draw_ms, s_enter_ms;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static bool clock_ok(void) { return time(NULL) >= (time_t)1700000000; }
static uint32_t local_now(void) { return (uint32_t)(time(NULL) + store_tz_min() * 60); }
static void hhmm(uint32_t minute, char out[8]) { snprintf(out, 8, "%02u:%02u", (unsigned)(minute / 60 % 24), (unsigned)(minute % 60)); }

static void span(uint32_t s, char *out, size_t cap) {
    unsigned h = (unsigned)(s / 3600), m = (unsigned)(s / 60 % 60);
    if (s < 60) snprintf(out, cap, T("%u s", "%u 秒"), (unsigned)s);
    else if (!h) snprintf(out, cap, T("%u min", "%u 分钟"), m);
    else if (h < 48 && m) snprintf(out, cap, T("%u h %u min", "%u 小时 %u 分钟"), h, m);
    else if (h < 48) snprintf(out, cap, T("%u h", "%u 小时"), h);
    else snprintf(out, cap, T("%u days", "%u 天"), h / 24);
}

// ---------- alarm ----------

#define RISE_S     300u              // the sun starts this long before the alarm
#define LATE_S     900u              // an alarm missed by less than this still rings: the clock may have just been corrected
#define SNOOZE_S   540u
#define RING_S     600u

static struct { int minute, repeat; bool on, read, changed; int field; } s_al;
static struct { enum { RISE, RING, SNOOZE } state; uint32_t due, again, since, song_ms; int naps; } s_wake;    // due, again: local time
static uint32_t s_skipped;           // the alarm that was called off while the sun rose

static void alarm_read(void) {
    if (s_al.read) return;
    int v = store_alarm();
    s_al.minute = v ? (v & 2047) % 1440 : 420;
    s_al.repeat = v ? (v >> 11 & 3) % WAKE_REPEATS : WAKE_WORKDAYS;
    s_al.on = v >> 13 & 1;
    s_al.read = true;
}

static void alarm_save(void) {
    if (s_al.changed) store_set_alarm(s_al.minute | s_al.repeat << 11 | (int)s_al.on << 13 | 1 << 14);
    s_al.changed = false;
}

int alarm_get(void) { alarm_read(); return s_al.minute | s_al.repeat << 11 | (s_al.on ? 1 << 13 : 0); }

bool alarm_set(int packed) {
    if (!clock_ok()) return false;
    s_al.minute = (packed & 2047) % 1440;
    s_al.repeat = (packed >> 11 & 3) % WAKE_REPEATS;
    s_al.on = packed >> 13 & 1;
    s_al.read = s_al.changed = true;
    alarm_save();
    return true;
}

uint32_t alarm_due_s(void) {
    alarm_read();
    if (!s_al.on || !clock_ok()) return 0;
    uint32_t now = local_now(), in = wake_in(now, s_al.minute, s_al.repeat);
    return now + in == s_skipped ? in + wake_in(now + in, s_al.minute, s_al.repeat) : in;
}

uint32_t alarm_light_s(void) {
    uint32_t due = alarm_due_s();
    return due > RISE_S ? due - RISE_S : due ? 1 : 0;
}

void alarm_time_text(char out[8]) { alarm_read(); hhmm((uint32_t)s_al.minute, out); }

static const char *repeat_text(void) {
    return s_al.repeat == WAKE_ONCE ? T("Once", "只响一次") : s_al.repeat == WAKE_DAILY ? T("Every day", "每天") : T("Monday to Friday", "周一到周五");
}

static int sky_y(int minute) { return 47 + fx_cos(minute * 4096 / 1440) * 16 / 4096; }      // low at midnight, high at noon

static void draw_day(uint32_t now) {
    enum { LEFT = 9, WIDE = 102, HORIZON = 47 };
    for (int x = 0; x < WIDE; x++) {
        fx_dot(LEFT + x, sky_y(x * 1440 / WIDE), FX_GREY);
        if (x % 3 == 0) fx_dot(LEFT + x, HORIZON, FX_GREY);
    }
    for (int i = 0; i < 14; i++) {                              // stars over the night
        uint32_t k = fx_hash((uint32_t)i + 40u);
        int x = (int)(k % 50u), blink = (int)((now / 300u + k) % 9u);
        if (blink) fx_dot(LEFT + (x < 25 ? x : x + WIDE - 50), 26 + (int)(k >> 8) % 16, FX_GREY);
    }
    if (clock_ok()) {
        int x = LEFT + (int)(local_now() % 86400u) * WIDE / 86400;
        fx_box(x, 26, 1, 40, FX_RED);
    }
    int cx = LEFT + s_al.minute * WIDE / 1440, cy = sky_y(s_al.minute);
    bool day = cy < HORIZON;
    for (int y = -7; y <= 7; y++) for (int x = -7; x <= 7; x++) {
        int r = x * x + y * y;
        if (r <= 50) fx_dot(cx + x, cy + y, FX_NONE);
        if (r <= 22 && (day || (x + 3) * (x + 3) + (y + 1) * (y + 1) > 16)) fx_dot(cx + x, cy + y, s_al.on ? FX_WHITE : FX_GREY);
    }
    if (day) for (int i = 0; i < 8; i++) {
        int a = i * 512 + (int)(now / 12u % 512u);
        fx_dot(cx + 7 * fx_sin(a) / 4096, cy + 7 * fx_cos(a) / 4096, s_al.on ? FX_WHITE : FX_GREY);
    }
}

static void draw_alarm(uint32_t now) {
    char t[8], line[64], in[32];
    static int bar_x, bar_w;
    if (!clock_ok()) {
        ui_text_wrap(T("Set the clock first: Wi-Fi, Set clock. Or connect the Mac.", "请先校准时间：在 Wi-Fi 里选“校准时间”，或者连上 Mac。"), 18, 72, 204, 5, AL_LEFT, C_TEXT, F_M);
        ui_text(T("Hold OK to go back", "长按确定键返回"), 40, 294, 160, AL_CENTER, C_MUTED, F_XS);
        return;
    }
    ui_fx(46, 142);
    draw_day(now);
    hhmm((uint32_t)s_al.minute, t);
    uint32_t col = s_al.on ? C_TEXT : C_MUTED;
    char hour[4] = { t[0], t[1] }, *minute = t + 3;
    int hw = ui_text_width(hour, F_3XL), cw = ui_text_width(":", F_3XL), mw = ui_text_width(minute, F_3XL), x = 117 - (hw + cw + mw) / 2;
    ui_text_mid(hour, x + hw / 2, 180, hw + 4, col, F_3XL);
    ui_text_mid(":", x + hw + cw / 2, 176, cw + 4, col, F_3XL);
    ui_text_mid(minute, x + hw + cw + mw / 2, 180, mw + 4, col, F_3XL);
    ui_text_mid(repeat_text(), 120, 228, 196, col, F_M);
    int rw = ui_text_width(repeat_text(), F_M) + 20;
    int want_x = s_al.field == 0 ? x - 3 : s_al.field == 1 ? x + hw + cw - 3 : 120 - rw / 2, want_w = s_al.field == 0 ? hw + 6 : s_al.field == 1 ? mw + 6 : rw;
    if (now - s_enter_ms < 40u) { bar_x = want_x; bar_w = want_w; }
    s_moving = bar_x != want_x || bar_w != want_w;
    ui_glide(&bar_x, want_x);
    ui_glide(&bar_w, want_w);
    ui_select(bar_x, s_al.field == 2 ? 215 : 150, bar_w, s_al.field == 2 ? 26 : 60, col);
    if (!s_al.on) snprintf(line, sizeof(line), "%s", T("Off", "已关闭"));
    else if (store_volume() < 10) snprintf(line, sizeof(line), "%s", T("Volume is off: light only", "音量已关，只有灯光"));
    else { span(alarm_due_s() + 59u, in, sizeof(in)); snprintf(line, sizeof(line), T("Rings in %s", "%s后响"), in); }
    ui_text(line, 12, 243, 216, AL_CENTER, s_al.on && store_volume() < 10 ? C_HOT : C_MUTED, F_S);
    ui_legend_tap("+", T("Next", "下一项"), "-");
    ui_legend_hold(s_al.on ? T("Off", "关闭") : T("On", "打开"), T("Sleep", "睡眠"));
}

static void alarm_key(int kind, int btn) {
    if (!clock_ok()) return;
    if (kind == KB_ACT_LONG) {
        if (btn == KB_BTN_DOWN) { ui_open_from_item(PG_CONFIRM, CF_DEEP_SLEEP); return; }
        s_al.on = !s_al.on;
    } else if (btn == KB_BTN_OK) { s_al.field = (s_al.field + 1) % 3; return; }
    else {
        int up = btn == KB_BTN_UP ? 1 : -1, h = s_al.minute / 60, m = s_al.minute % 60;
        if (s_al.field == 0) h = (h + up + 24) % 24;
        else if (s_al.field == 1) m = up > 0 ? (m / 5 * 5 + 5) % 60 : ((m + 4) / 5 * 5 + 55) % 60;
        else s_al.repeat = (s_al.repeat + up + WAKE_REPEATS) % WAKE_REPEATS;
        s_al.minute = h * 60 + m;
        s_al.on = true;
    }
    s_al.changed = true;
    s_skipped = 0;
}

// ---------- waking up ----------

static void wake_open(int state, uint32_t due) {
    s_wake.state = state;
    s_wake.due = due;
    s_wake.naps = 0;
    s_wake.since = clock_ms();
    ui_wake();
    if (state == RISE) bsp_display_backlight(1);
    if (g_ui.page != PG_WAKE) ui_open_from_item(PG_WAKE, 0);
}

static void wake_ring(uint32_t now) {
    s_wake.state = RING;
    s_wake.since = now;
    s_wake.song_ms = now;
    ui_wake();
    s_draw_now = true;
}

static void wake_nap_more(uint32_t now) {
    audio_kit_morse_stop();
    s_wake.state = SNOOZE;
    s_wake.again = local_now() + SNOOZE_S;
    s_wake.since = now;
    s_wake.naps++;
}

static int wake_light(uint32_t now) {                       // 0..1000
    if (s_wake.state == RING) return 1000;
    if (s_wake.state == SNOOZE) return clampi(1000 - (int)(now - s_wake.since) / 2, 0, 1000);
    uint32_t t = local_now();
    return t >= s_wake.due ? 1000 : clampi(1000 - (int)((s_wake.due - t) * 1000u / RISE_S), 0, 1000);
}

static void draw_sunrise(int p, uint32_t now) {
    enum { GROUND = 104 };
    int sun = GROUND + 18 - p * 74 / 1000;
    for (int y = 0; y < GROUND; y++) {
        int high = (GROUND - y) / 6, red = p / 22 - high, white = (p - 420) / 12 - high;
        if (red > 0) fx_shade_box(0, y, FX_W, 1, red > 16 ? 16 : red, FX_RED);
        if (white > 0) fx_shade_box(0, y, FX_W, 1, white > 16 ? 16 : white, FX_WHITE);
    }
    int c = p > 640 ? FX_RED : FX_WHITE;
    for (int y = -19; y <= 19; y++) for (int x = -19; x <= 19; x++) {
        int r = x * x + y * y;
        if (r <= 360 && sun + y < GROUND) fx_dot(60 + x, sun + y, r <= 270 ? c : FX_NONE);
    }
    for (int x = 0; x < FX_W; x++) {                        // hills
        int h = 5 + (fx_sin(x * 38 + 300) * 4 + fx_sin(x * 83) * 2) / 4096;
        fx_box(x, GROUND - h, 1, h, FX_NONE);
    }
    if (s_wake.state != RING) return;
    for (int i = 0; i < 5; i++) {
        int x = (int)((now / (70u + (uint32_t)i * 9u) + (uint32_t)i * 37u) % 150u) - 15, y = 14 + i * 11 + fx_sin((int)(now + (uint32_t)i * 900u)) * 2 / 4096;
        int flap = (now / 130u + (uint32_t)i) % 3u == 0 ? 2 : -2;
        fx_line(x - 4, y + flap, x, y, FX_NONE);
        fx_line(x, y, x + 4, y + flap, FX_NONE);
    }
}

static void draw_wake(uint32_t now) {
    char t[8], line[48];
    int p = wake_light(now);
    ui_fx(0, 212);
    draw_sunrise(p, now);
    hhmm(local_now() / 60u, t);
    ui_text_mid(t, 117, 246, 220, C_TEXT, F_3XL);
    if (s_wake.state == RING) ui_text(T("Any button: 9 more minutes", "按任意键再睡 9 分钟"), 18, 280, 204, AL_CENTER, C_TEXT, F_XS);
    else {
        hhmm((s_wake.state == RISE ? s_wake.due : s_wake.again) / 60u, line + 40);
        snprintf(line, 40, s_wake.state == RISE ? T("Alarm at %s", "%s 响铃") : T("Rings again at %s", "%s 再响"), line + 40);
        ui_text(line, 18, 280, 204, AL_CENTER, C_TEXT, F_XS);
    }
    ui_text(T("Hold OK: I am up", "长按确定键：起床了"), 30, 297, 180, AL_CENTER, C_MUTED, F_XS);
}

static void sing(uint32_t now) {
    if ((int32_t)(now - s_wake.song_ms) < 0) return;
    uint32_t k = fx_hash(now), rung = now - s_wake.since;
    if (rung > 60000u && k % 2u) (void)audio_kit_chime(4);
    else switch (k % 3u) {
        case 0: for (int i = 0; i < 7; i++) (void)audio_kit_beep(2100 + i * 190, 24); break;
        case 1: for (int i = 0; i < 2; i++) { (void)audio_kit_beep(3100, 80); (void)audio_kit_beep(2450, 120); } break;
        default: for (int i = 0; i < 9; i++) (void)audio_kit_beep(i % 2 ? 2750 : 3300, 28); break;
    }
    s_wake.song_ms = now + (rung < 20000u ? 2600u : 1500u) + (k >> 8) % 900u;
}

static void wake_key(int kind) {
    if (kind != KB_ACT_TAP) return;
    if (s_wake.state == RING) wake_nap_more(clock_ms());
    else ui_toast(T("Hold OK to end the alarm", "长按确定键结束闹钟"), false, 0);
}

static void wake_tick(uint32_t now) {
    g_ui.last_activity_ms = now;
    if (s_wake.state == RISE && local_now() >= s_wake.due) wake_ring(now);
    else if (s_wake.state == SNOOZE && local_now() >= s_wake.again) wake_ring(now);
    else if (s_wake.state == RING) {
        sing(now);
        if (now - s_wake.since > RING_S * 1000u) { if (s_wake.naps < 3) wake_nap_more(now); else { ui_go_back(); return; } }
    }
    int p = wake_light(now);
    bsp_display_backlight((uint8_t)clampi(p * p / 10000, 1, 100));
}

static void alarm_background(uint32_t now) {
    static uint32_t looked, last;
    if (now - looked < 500u) return;
    looked = now;
    alarm_read();
    if (!clock_ok()) { last = 0; return; }
    uint32_t t = local_now(), was = last;
    last = t;
    if (!s_al.on || !was || t < was || t - was > LATE_S) return;
    uint32_t due = was + wake_in(was, s_al.minute, s_al.repeat);
    if (due <= t) {
        if (s_al.repeat == WAKE_ONCE) { s_al.on = false; s_al.changed = true; alarm_save(); }
        if (due == s_skipped) return;
        if (g_ui.page == PG_WAKE) return;                   // it watches the time itself
        wake_open(RING, due);
        wake_ring(now);
    } else if (due - t <= RISE_S && due != s_skipped && g_ui.page != PG_WAKE && !ui_is_busy() && (ui_is_dark() || now - g_ui.last_activity_ms > 60000u)) wake_open(RISE, due);
}

// ---------- guard dog ----------

#define LEAVE_MS   10000u
#define ALERT_MS   8000u
#define PAUSE_MS   30000u            // the same thing is not reported again before this
#define EAR_MS     2500u             // the microphone rests while it barks

enum { WHY_MOVE, WHY_NOISE };
enum { G_OFF, G_LEAVE, G_WATCH, G_ALERT };
enum { G_LOG = 8, G_WIDE = 51 };
static struct {
    int state;
    bool silent, wifi, ears;
    uint32_t since, quiet_since, told[2], ears_at, sample_ms;
    int hush, loud;                                         // the usual level of the room, times 16; how long it has been loud
    uint8_t moves[G_WIDE], sounds[G_WIDE];
    struct { uint8_t why; uint32_t at; } log[G_LOG];        // newest first; local time
    int events;
} s_gd;

static const char *why_text(int why) { return why == WHY_MOVE ? T("Movement", "有动静") : T("Noise", "有声音"); }
static int graph_now(const uint8_t *v) { return v[G_WIDE - 1]; }

static void guard_stop(void) {
    if (s_gd.state == G_OFF) return;
    senses_watch_stop();
    audio_kit_mic_close();
    if (s_gd.state != G_LEAVE) (void)link_tell_guard("off");
    s_gd.state = G_OFF;
    s_gd.since = clock_ms();
}

static void guard_watch(uint32_t now) {
    s_gd.wifi = senses_watch_start();
    s_gd.state = G_WATCH;
    s_gd.since = s_gd.quiet_since = now;
    s_gd.ears = false;
    s_gd.ears_at = now;
    s_gd.hush = -1;
    s_gd.loud = 0;
    s_gd.told[0] = s_gd.told[1] = now - PAUSE_MS;
    memset(s_gd.moves, 0, sizeof(s_gd.moves));
    memset(s_gd.sounds, 0, sizeof(s_gd.sounds));
    (void)link_tell_guard("on");
}

static void bark(void) {
    for (int n = 0; n < 2; n++) {
        for (int f = 340; f <= 560; f += 110) (void)audio_kit_beep(f, 16);
        for (int f = 500; f >= 200; f -= 60) (void)audio_kit_beep(f, 18);
        if (!n) (void)audio_kit_beep(60, 90);
    }
}

static void guard_alert(int why, uint32_t now) {
    bool fresh = now - s_gd.told[why] >= PAUSE_MS;
    s_gd.told[why] = s_gd.quiet_since = now;
    if (!fresh) return;
    memmove(s_gd.log + 1, s_gd.log, sizeof(s_gd.log) - sizeof(s_gd.log[0]));
    s_gd.log[0].why = (uint8_t)why;
    s_gd.log[0].at = clock_ok() ? local_now() : 0;
    s_gd.events++;
    s_gd.state = G_ALERT;
    s_gd.since = now;
    s_draw_now = true;
    ui_wake();
    (void)link_tell_guard(why == WHY_MOVE ? "move" : "noise");
    if (s_gd.silent) return;
    audio_kit_mic_close();
    s_gd.ears = false;
    s_gd.ears_at = now + EAR_MS;
    s_gd.loud = 0;
    bark();
}

static void guard_listen(uint32_t now) {
    uint8_t level[SPEC_BANDS];
    int sum = 0;
    if (!s_gd.ears) {
        if ((int32_t)(now - s_gd.ears_at) < 0) return;
        audio_kit_mic_open();
        s_gd.ears = true;
        s_gd.ears_at = now + 1500u;                         // the codec clicks when it starts
    }
    if (!audio_kit_mic_running() || (int32_t)(now - s_gd.ears_at) < 0) return;
    audio_kit_spectrum(level);
    for (int i = 0; i < SPEC_BANDS; i++) sum += level[i];
    int v = sum * 16 / SPEC_BANDS;
    if (s_gd.hush < 0) s_gd.hush = v;
    int over = v - s_gd.hush;
    s_gd.hush += over > 0 ? (over + 255) / 256 : over / 32;
    int seen = clampi(over / 6, 0, 100);
    if (seen > graph_now(s_gd.sounds)) s_gd.sounds[G_WIDE - 1] = (uint8_t)seen;
    s_gd.loud = clampi(s_gd.loud + (seen >= SENSE_ALARM ? 2 : -1), 0, 12);
    if (s_gd.loud >= 6) { s_gd.loud = 0; guard_alert(WHY_NOISE, now); }
}

static void guard_tick(uint32_t now) {
    if (s_gd.state == G_LEAVE && now - s_gd.since >= LEAVE_MS) guard_watch(now);
    if (s_gd.state < G_WATCH) return;
    if (s_gd.state == G_ALERT && now - s_gd.since >= ALERT_MS) { s_gd.state = G_WATCH; s_gd.quiet_since = now; }
    if (now - s_gd.sample_ms >= 250u) {
        s_gd.sample_ms = now;
        memmove(s_gd.moves, s_gd.moves + 1, G_WIDE - 1);
        memmove(s_gd.sounds, s_gd.sounds + 1, G_WIDE - 1);
        s_gd.moves[G_WIDE - 1] = s_gd.sounds[G_WIDE - 1] = 0;
    }
    if (s_gd.wifi) {
        senses_room_t r;
        senses_room(&r);
        if (!radio_wifi_connected()) { senses_watch_pause(); s_gd.wifi = false; }
        else {
            if (r.level > graph_now(s_gd.moves)) s_gd.moves[G_WIDE - 1] = (uint8_t)r.level;
            if (r.moved) guard_alert(WHY_MOVE, now);
        }
    } else if (s_gd.sample_ms == now && radio_kind() == KB_RADIO_WIFI && radio_wifi_connected()) s_gd.wifi = senses_watch_start();
    guard_listen(now);
}

static void guard_log(int y, int rows, uint32_t col) {
    for (int i = 0; i < rows && i < s_gd.events && i < G_LOG; i++) {
        char t[8] = "";
        if (s_gd.log[i].at) hhmm(s_gd.log[i].at / 60u, t);
        ui_text(t, 18, y + i * 20, 56, AL_LEFT, C_MUTED, F_S);
        ui_text(why_text(s_gd.log[i].why), 74, y + i * 20, 148, AL_LEFT, col, F_S);
    }
}

static void guard_graph(const char *name, const uint8_t *v, int y, bool works) {
    fx_area(60, y, G_WIDE, 18, v, G_WIDE, graph_now(v) >= SENSE_ALARM ? FX_RED : FX_WHITE);
    for (int x = 0; x < G_WIDE; x += 3) fx_dot(60 + x, y + 9, FX_GREY);
    ui_text(name, 18, y * 2 + 10, 100, AL_LEFT, works ? C_TEXT : C_MUTED, F_S);
}

static void draw_guard(uint32_t now) {
    char line[64], t[24];
    if (s_gd.state == G_ALERT) {
        ui_fx(0, 168);
        fx_dog(SP_NEEDS, now - s_gd.since, 84, 0);
        ui_rect(0, 168, 240, 152, C_HOT, 0);
        ui_text(why_text(s_gd.log[0].why), 18, 182, 204, AL_LEFT, C_INK, F_XL);
        if (s_gd.log[0].at) { hhmm(s_gd.log[0].at / 60u, t); ui_text(t, 18, 230, 204, AL_LEFT, C_INK, F_L); }
        ui_text(T("Any button: back on guard", "按任意键继续看守"), 24, 296, 192, AL_CENTER, C_INK, F_XS);
        return;
    }
    if (s_gd.state == G_OFF) {
        ui_fx(46, 146);
        fx_dog(SP_IDLE, now, 72, 0);
        if (s_gd.events) {
            snprintf(line, sizeof(line), s_gd.events == 1 ? T("One thing happened", "发生了 %d 件事") : T("%d things happened", "发生了 %d 件事"), s_gd.events);
            ui_text(line, 18, 156, 204, AL_LEFT, C_TEXT, F_M);
            guard_log(182, 4, C_TEXT);
        } else {
            int y = 156 + ui_text_wrap(T("Put the badge on your desk. It barks at movement or noise.", "把胸牌放在桌上。房间里有动静或声音，它就会叫。"), 18, 156, 204, 4, AL_LEFT, C_TEXT, F_S);
            ui_text_wrap(radio_wifi_connected() ? T("It feels movement through Wi-Fi. Nothing is recorded.", "它通过 Wi-Fi 感觉动静，不录音。") : T("Without Wi-Fi it only hears.", "没有连 Wi-Fi 时只能听声音。"), 18, y + 6, 204, 2, AL_LEFT, C_MUTED, F_XS);
        }
        ui_legend_tap(s_gd.silent ? T("Bark", "要叫") : T("Silent", "不叫"), T("Start", "开始"), s_gd.events ? T("Clear", "清空") : "");
        ui_legend_hold("", "");
        return;
    }
    ui_fx(46, 262);
    if (s_gd.state == G_LEAVE) {
        int left = (int)((LEAVE_MS - (now - s_gd.since) + 999u) / 1000u);
        fx_dog(SP_IDLE, now, 72, 0);
        snprintf(line, sizeof(line), "%d", clampi(left, 0, 99));
        ui_text_mid(line, 120, 190, 200, C_TEXT, F_3XL);
        ui_text(T("Leave the room now", "现在请离开房间"), 18, 230, 204, AL_CENTER, C_TEXT, F_M);
        ui_legend_tap("", T("Stop", "停止"), "");
        ui_legend_hold("", "");
        return;
    }
    senses_room_t r;
    senses_room(&r);
    fx_dog(SP_IDLE, now, 72, 0);
    span((now - s_gd.quiet_since) / 1000u, t, sizeof(t));
    if (s_gd.wifi && r.learning) snprintf(line, sizeof(line), "%s", T("Learning the empty room", "正在熟悉空房间"));
    else snprintf(line, sizeof(line), T("Quiet for %s", "已安静 %s"), t);
    ui_text(line, 18, 152, 204, AL_LEFT, C_TEXT, F_M);
    guard_graph(s_gd.wifi ? T("Movement", "动静") : T("No Wi-Fi", "没有 Wi-Fi"), s_gd.moves, 88, s_gd.wifi);
    guard_graph(T("Sound", "声音"), s_gd.sounds, 110, true);
    ui_legend_tap(s_gd.silent ? T("Bark", "要叫") : T("Silent", "不叫"), T("Stop", "停止"), "");
    ui_legend_hold("", "");
}

static void guard_leave(uint32_t now) {
    s_gd.state = G_LEAVE;
    s_gd.since = now;
    s_gd.events = 0;
}

static void guard_key(int kind, int btn) {
    uint32_t now = clock_ms();
    if (kind != KB_ACT_TAP) return;
    if (s_gd.state == G_ALERT) { audio_kit_morse_stop(); s_gd.state = G_WATCH; s_gd.quiet_since = now; return; }
    if (btn == KB_BTN_UP) {
        s_gd.silent = !s_gd.silent;
        ui_toast(s_gd.silent ? T("It only shows and tells the Mac", "只在屏幕上显示，并通知 Mac") : T("It barks", "它会叫"), false, 0);
    } else if (btn == KB_BTN_OK) {
        if (s_gd.state != G_OFF) guard_stop();
        else { guard_leave(now); app_keybox_post_request(s_gd.silent ? KB_REQ_GUARD_SILENT : KB_REQ_GUARD); }
    } else if (s_gd.state == G_OFF) s_gd.events = 0;
}

// ---------- vitals ----------

static struct { senses_vitals_t v; uint8_t day[96]; int days; uint32_t looked; } s_vi;       // a value for every 15 minutes

static void vitals_look(uint32_t now) {
    uint8_t raw[BATT_SLOTS];
    int n = senses_battery(raw);
    s_vi.looked = now;
    senses_vitals(&s_vi.v);
    s_vi.days = 0;
    for (int i = 0; i < 96; i++) {                          // gaps show as nothing
        int from = n - (96 - i) * 3, top = 0;
        for (int k = from; k < from + 3; k++) if (k >= 0 && raw[k] != BATT_GAP && raw[k] > top) top = raw[k];
        s_vi.day[i] = (uint8_t)top;
        s_vi.days += top > 0;
    }
}

static void vital(const char *name, const char *value, int y, uint32_t col) {
    int w = ui_text_width(value, F_S);
    ui_text(name, 18, y, 196 - w, AL_LEFT, C_MUTED, F_S);
    ui_text(value, 222 - w, y, w, AL_LEFT, col, F_S);
}

static void draw_vitals(uint32_t now) {
    const senses_vitals_t *v = &s_vi.v;
    char big[8], line[48], t[32];
    bool low = v->soc >= 0 && v->soc <= 15;
    snprintf(big, sizeof(big), v->soc < 0 ? "--" : "%d%%", v->soc);
    ui_text(big, 18, 46, 130, AL_LEFT, low ? C_HOT : C_TEXT, F_2XL);
    if (!v->charging && v->minutes_left >= 0) {
        uint32_t step = v->minutes_left >= 600 ? 60u : 10u;
        span((uint32_t)v->minutes_left / step * step * 60u, t, sizeof(t));
        ui_text(T("Time left", "还能用"), 118, 50, 104, AL_RIGHT, C_MUTED, F_S);
        ui_text(t, 106, 70, 116, AL_RIGHT, low ? C_HOT : C_TEXT, F_S);
    } else ui_text(v->charging ? T("Charging", "正在充电") : T("No trend yet", "还看不出趋势"), 118, 60, 104, AL_RIGHT, C_TEXT, F_S);
    ui_fx(98, 172);
    uint32_t shown = (now - s_enter_ms) / 6u;
    for (int i = 0; i < 96; i++) {
        int h = s_vi.day[i] * 32 / 100, x = 12 + i;
        if ((uint32_t)i > shown) break;
        if (h) { fx_shade_box(x, 84 - h, 1, h, 6, FX_WHITE); fx_dot(x, 84 - h, s_vi.day[i] <= 15 ? FX_RED : FX_WHITE); }
    }
    for (int x = 0; x < 96; x++) {
        if (x % 24 == 0 || x == 95) fx_box(12 + x, 82, 1, 3, FX_WHITE);
        else fx_dot(12 + x, 84, FX_GREY);
    }
    ui_text(T("24 h ago", "24 小时前"), 18, 172, 100, AL_LEFT, C_MUTED, F_XS);
    ui_text(T("now", "现在"), 122, 172, 100, AL_RIGHT, C_MUTED, F_XS);
    snprintf(line, sizeof(line), "%d.%02d V", v->mv / 1000, v->mv % 1000 / 10);
    vital(T("Battery voltage", "电池电压"), v->mv > 0 ? line : "--", 194, C_TEXT);
    if (v->chip_c == NO_TEMPERATURE) strcpy(line, "--"); else snprintf(line, sizeof(line), "%d °C", v->chip_c);
    vital(T("Chip temperature", "芯片温度"), line, 214, v->chip_c >= 75 ? C_HOT : C_TEXT);
    if (v->rssi) snprintf(line, sizeof(line), "%s, %d dBm", v->rssi > -60 ? T("strong", "强") : v->rssi > -72 ? T("good", "好") : T("weak", "弱"), v->rssi);
    else snprintf(line, sizeof(line), "%s", T("Wi-Fi is off", "Wi-Fi 未连接"));
    vital(T("Signal", "信号"), line, 234, v->rssi && v->rssi <= -72 ? C_HOT : C_TEXT);
    snprintf(line, sizeof(line), "%u KB", (unsigned)(v->heap / 1024u));
    vital(T("Free memory", "空闲内存"), line, 254, C_TEXT);
    span(v->up_s, line, sizeof(line));
    vital(T("Running for", "已运行"), line, 274, C_TEXT);
    ui_text(T("Hold OK to go back", "长按确定键返回"), 40, 297, 160, AL_CENTER, C_MUTED, F_XS);
}

// ---------- for ui_main ----------

bool senses_live_owns(int page) { return (page >= PG_ALARM && page <= PG_VITALS) || page == PG_SONAR || page == PG_AIR; }
bool senses_live_busy(void) { return s_page == PG_WAKE || (s_page == PG_GUARD && s_gd.state != G_OFF) || air_plays(); }

static const char *title(void) {
    return s_page == PG_ALARM ? T("Alarm", "闹钟") : s_page == PG_GUARD ? T("Guard dog", "看门狗") : s_page == PG_SONAR ? T("Sonar", "声呐测距") : s_page == PG_AIR ? T("Air organ", "隔空琴") : T("Vitals", "胸牌状态");
}

static void draw(uint32_t now) {
    s_moving = false;
    bool bare = s_page == PG_WAKE || (s_page == PG_GUARD && s_gd.state == G_ALERT);
    if (!(bare ? ui_begin_bare() : ui_begin(ui_caps(title())))) { s_draw_now = true; return; }
    if (s_page == PG_ALARM) draw_alarm(now);
    else if (s_page == PG_WAKE) draw_wake(now);
    else if (s_page == PG_GUARD) draw_guard(now);
    else if (s_page == PG_SONAR) sonar_draw(now);
    else if (s_page == PG_AIR) air_draw(now);
    else draw_vitals(now);
    ui_end();
    s_draw_ms = now;
    s_draw_now = false;
}

void senses_live_enter(int page, int param) {
    s_page = page;
    s_enter_ms = clock_ms();
    if (page == PG_ALARM) { alarm_read(); s_al.field = 0; }
    else if (page == PG_VITALS) vitals_look(s_enter_ms);
    else if (page == PG_SONAR) sonar_open();
    else if (page == PG_AIR) air_open(s_enter_ms);
    else if (page == PG_GUARD && param == GUARD_START) guard_key(KB_ACT_TAP, KB_BTN_OK);
    else if (page == PG_GUARD && param) { guard_leave(s_enter_ms); s_gd.silent = param == GUARD_SILENT; }
    draw(s_enter_ms);
}

void senses_live_leave(void) {
    int page = s_page;
    s_page = 0;
    if (page == PG_ALARM) alarm_save();
    else if (page == PG_GUARD) guard_stop();
    else if (page == PG_SONAR) sonar_close();
    else if (page == PG_AIR) air_close();
    else if (page == PG_WAKE) {
        if (s_wake.state == RISE) s_skipped = s_wake.due;
        if (s_wake.state == RISE && s_al.repeat == WAKE_ONCE) { s_al.on = false; s_al.changed = true; alarm_save(); }
        audio_kit_morse_stop();
        bsp_display_backlight((uint8_t)store_brightness());
    }
}

void senses_live_key(int kind, int btn) {
    if (s_page == PG_ALARM) alarm_key(kind, btn);
    else if (s_page == PG_WAKE) wake_key(kind);
    else if (s_page == PG_GUARD) guard_key(kind, btn);
    else if (s_page == PG_SONAR) sonar_key(kind, btn);
    else if (s_page == PG_AIR) air_key(kind, btn);
    else if (kind == KB_ACT_TAP) vitals_look(clock_ms());
    s_draw_now = true;
}

void senses_live_tick(uint32_t now) {
    if (s_page == PG_WAKE) wake_tick(now);
    else if (s_page == PG_GUARD) guard_tick(now);
    else if (s_page == PG_SONAR) sonar_tick(now);
    else if (s_page == PG_AIR) air_tick(now);
    else if (s_page == PG_VITALS && now - s_vi.looked > 3000u) vitals_look(now);
    uint32_t every = ui_is_dimmed() ? 1000u : s_page == PG_VITALS && now - s_enter_ms > 900u && !ui_moving() ? 1000u : 40u;
    if (s_page && (s_draw_now || now - s_draw_ms >= every)) draw(now);
}

void senses_background_tick(uint32_t now) {
    senses_tick(now);
    alarm_background(now);
}
