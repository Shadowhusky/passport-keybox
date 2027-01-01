// Tools, games, settings sliders, help cards and confirmations.
#include "ui_core.h"
#include "ui_live_api.h"
#include "app_kb.h"
#include "kb_input.h"
#include "store.h"
#include "hid_engine.h"
#include "audio_kit.h"
#include "radio_mgr.h"
#include "mac_link.h"
#include "ssh_key.h"
#include "bsp_display.h"
#include "esp_random.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int s_page;
static bool s_draw_now, s_moving;
static uint32_t s_draw_ms;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }
static bool until(uint32_t deadline, uint32_t now) { return (int32_t)(deadline - now) > 0; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static uint32_t pick(uint32_t n) { return esp_random() % n; }

static void toast(const char *msg, bool warn) {
    ui_toast(msg, warn, 0);
    s_draw_now = true;
}

static void dialog(const char *head, uint32_t accent, const char *line, const char *action) {
    ui_rect(22, 94, 196, 124, C_BG, 0);
    fx_box(11, 47, 98, 62, FX_NONE);
    ui_panel(26, 98, 188, 116);
    ui_text_mid(head, 120, 126, 172, accent, F_L);
    ui_text_mid(line, 120, 157, 172, C_TEXT, F_S);
    ui_text_mid(action, 120, 186, 172, C_MUTED, F_S);
}

// ---------- timer: keeps running after the page is left ----------

static struct {
    bool countdown, running, alarm;
    int minutes, seconds;                    // seconds: set by voice, instead of the minutes
    uint32_t since_ms, banked_ms;            // elapsed = banked + (now - since) while running
    uint32_t lap_from_ms, last_lap_ms, best_lap_ms;
    int rings;
    uint32_t ring_ms;
} s_tmr = { .minutes = 25 };

static uint32_t timer_elapsed(uint32_t now) { return s_tmr.banked_ms + (s_tmr.running ? now - s_tmr.since_ms : 0); }
static uint32_t timer_total_s(void) { return s_tmr.seconds ? (uint32_t)s_tmr.seconds : (uint32_t)s_tmr.minutes * 60u; }
static uint32_t timer_left(uint32_t now) {
    uint32_t total = timer_total_s() * 1000u, used = timer_elapsed(now);
    return used >= total ? 0 : total - used;
}

static void timer_reset(void) {
    s_tmr.running = s_tmr.alarm = false;
    s_tmr.banked_ms = s_tmr.lap_from_ms = s_tmr.last_lap_ms = s_tmr.best_lap_ms = 0;
}

void lab_timer_start(int seconds) {
    if (s_tmr.alarm) audio_kit_morse_stop();
    timer_reset();
    s_tmr.countdown = s_tmr.running = true;
    s_tmr.seconds = seconds;
    s_tmr.since_ms = clock_ms();
}

int lab_timer_left(void) { return s_tmr.countdown && s_tmr.running ? (int)((timer_left(clock_ms()) + 999u) / 1000u) : 0; }

static void timer_key(int kind, int btn, uint32_t now) {
    if (s_tmr.alarm) { audio_kit_morse_stop(); timer_reset(); return; }
    if (kind == KB_ACT_LONG) {
        if (btn == KB_BTN_DOWN) {
            if (s_tmr.running) { toast(T("Stop it first", "请先停止"), true); return; }
            s_tmr.countdown = !s_tmr.countdown;
        }
        timer_reset();
        return;
    }
    if (btn == KB_BTN_OK) {
        if (s_tmr.running) { s_tmr.banked_ms = timer_elapsed(now); s_tmr.running = false; }
        else { s_tmr.since_ms = now; s_tmr.running = true; }
        return;
    }
    if (s_tmr.countdown) {
        if (s_tmr.running || s_tmr.banked_ms) { toast(T("Hold UP to reset, then set the time", "长按上键重置后才能改时间"), false); return; }
        if (s_tmr.seconds) { s_tmr.minutes = clampi((s_tmr.seconds + 30) / 60, 1, 90); s_tmr.seconds = 0; }
        int step = s_tmr.minutes + (btn == KB_BTN_UP ? 1 : 0) > 10 ? 5 : 1;
        s_tmr.minutes = clampi(s_tmr.minutes + (btn == KB_BTN_UP ? step : -step), 1, 90);
    } else if (btn == KB_BTN_UP) {
        uint32_t at = timer_elapsed(now);
        if (at <= s_tmr.lap_from_ms) return;
        s_tmr.last_lap_ms = at - s_tmr.lap_from_ms;
        s_tmr.lap_from_ms = at;
        if (!s_tmr.best_lap_ms || s_tmr.last_lap_ms < s_tmr.best_lap_ms) s_tmr.best_lap_ms = s_tmr.last_lap_ms;
    } else {
        s_tmr.last_lap_ms = s_tmr.best_lap_ms = 0;
        s_tmr.lap_from_ms = timer_elapsed(now);
    }
}

bool lab_timer_runs(void) { return s_tmr.running || s_tmr.alarm; }

void lab_background_tick(uint32_t now) {
    if (s_tmr.countdown && s_tmr.running && timer_left(now) == 0) {
        s_tmr.running = false;
        s_tmr.alarm = true;
        s_tmr.rings = 0;
        s_tmr.ring_ms = now;
    }
    if (!s_tmr.alarm || s_tmr.rings >= 6 || until(s_tmr.ring_ms, now)) return;
    s_tmr.ring_ms = now + 3000u;
    s_tmr.rings++;
    (void)audio_kit_chime(4);
    ui_wake();
    if (s_page != PG_TIMERS) ui_toast(T("Time is up", "时间到了"), false, now);
}

static void lap_text(uint32_t ms, char *out, size_t cap) {
    if (!ms) { snprintf(out, cap, "--"); return; }
    unsigned s = (unsigned)(ms / 1000u);
    snprintf(out, cap, "%02u:%02u.%u", s / 60u, s % 60u, (unsigned)(ms % 1000u / 100u));
}

static void draw_dial(uint32_t at) {
    int s = (int)(at / 1000u % 60u), hand = (int)(at % 60000u * 4096u / 60000u);
    for (int i = 0; i < 60; i++) {
        int a = i * 4096 / 60, r = i % 5 ? 28 : 25;
        for (; r < 30; r++) fx_dot(60 + r * fx_sin(a) / 4096, 57 - r * fx_cos(a) / 4096, at && i <= s ? FX_WHITE : FX_GREY);
    }
    for (int k = 0; k < 3; k++) {                    // a short tail behind the hand
        int a = hand - k * 40;
        fx_line(60 + 6 * fx_sin(a) / 4096, 57 - 6 * fx_cos(a) / 4096, 60 + 21 * fx_sin(a) / 4096, 57 - 21 * fx_cos(a) / 4096, k ? FX_GREY : FX_RED);
        if (!at) break;
    }
}

static void draw_timer(uint32_t now) {
    char big[16], line[32];
    if (s_tmr.alarm) {
        bool on = now / 400u % 2u;
        ui_fx(48, 190);
        fx_glass(60 + (now / 60u % 2u ? 1 : -1) * (now % 1200u < 500u), 26, 68, 0, now, false);
        ui_rect(18, 200, 204, 40, on ? C_HOT : C_BG, 0);
        ui_text_mid(T("Time is up", "时间到了"), 120, 220, 200, on ? C_INK : C_HOT, F_LB);
        ui_text_mid(T("Any button stops it", "按任意键停止"), 120, 252, 204, C_MUTED, F_XS);
        ui_legend_tap(T("Stop", "停止"), T("Stop", "停止"), T("Stop", "停止"));
        ui_legend_hold("", "");
        return;
    }
    ui_fx(46, 190);
    if (s_tmr.countdown) {
        uint32_t left = timer_left(now);
        unsigned s = (unsigned)((left + 999u) / 1000u), all = (unsigned)timer_total_s();
        fx_glass(60, 26, 64, (int)(left / timer_total_s()), now, s_tmr.running);
        if (s < 3600u || !s_tmr.seconds) snprintf(big, sizeof(big), "%02u:%02u", s / 60u, s % 60u);
        else snprintf(big, sizeof(big), "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
        ui_text_mid(big, big[5] ? 118 : 117, 219, 226, C_TEXT, big[5] ? F_2XL : F_3XL);
        if (!s_tmr.running && !s_tmr.banked_ms) snprintf(line, sizeof(line), "%s", T("Rings even if you leave", "离开本页也会响铃"));
        else if (all % 60u) snprintf(line, sizeof(line), T("Set to %u min %u s", "设定 %u 分 %u 秒"), all / 60u, all % 60u);
        else snprintf(line, sizeof(line), T("Set to %u min", "设定 %u 分钟"), all / 60u);
        ui_text_mid(line, 120, 254, 204, C_MUTED, F_XS);
        const char *more = s_tmr.minutes >= 10 && !s_tmr.seconds ? "+5" : "+1", *less = s_tmr.minutes > 10 && !s_tmr.seconds ? "-5" : "-1";
        ui_legend_tap(more, s_tmr.running ? T("Stop", "停止") : T("Start", "开始"), less);
    } else {
        uint32_t at = timer_elapsed(now);
        unsigned s = (unsigned)(at / 1000u);
        draw_dial(at);
        if (s < 3600u) snprintf(big, sizeof(big), "%02u:%02u.%u", s / 60u, s % 60u, (unsigned)(at % 1000u / 100u));
        else snprintf(big, sizeof(big), "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
        ui_text_mid(big, 118, 201, 220, C_TEXT, F_2XL);
        ui_text(T("Last lap", "上一圈"), 18, 224, 100, AL_LEFT, C_MUTED, F_S);
        lap_text(s_tmr.last_lap_ms, line, sizeof(line));
        ui_text(line, 120, 224, 102, AL_RIGHT, C_TEXT, F_S);
        ui_text(T("Best lap", "最快一圈"), 18, 244, 100, AL_LEFT, C_MUTED, F_S);
        lap_text(s_tmr.best_lap_ms, line, sizeof(line));
        ui_text(line, 120, 244, 102, AL_RIGHT, C_TEXT, F_S);
        ui_legend_tap(T("Lap", "计圈"), s_tmr.running ? T("Stop", "停止") : T("Start", "开始"), T("Clear", "清圈"));
    }
    ui_legend_hold(T("Reset", "重置"), s_tmr.countdown ? T("Watch", "秒表") : T("Timer", "倒计时"));
}

// ---------- brightness and time zone ----------

static void bright_key(int kind, int btn) {
    int v = store_brightness();
    if (kind == KB_ACT_LONG) v = btn == KB_BTN_UP ? 100 : 10;
    else if (btn == KB_BTN_OK) v = v < 50 ? 50 : (v < 75 ? 75 : (v < 100 ? 100 : 25));
    else v += btn == KB_BTN_UP ? 5 : -5;
    store_set_brightness(v);
}

static void draw_bright(void) {
    char pct[8];
    static int shown;
    int v = ui_glide(&shown, store_brightness());
    snprintf(pct, sizeof(pct), "%d%%", store_brightness());
    ui_fx(48, 176);
    for (int y = -15; y <= 15; y++) for (int x = -15; x <= 15; x++) if (x * x + y * y < 235) fx_shade(60 + x, 54 + y, 1 + v * 15 / 100, FX_WHITE);
    fx_ping(60, 54, 15, FX_WHITE);
    for (int i = 0; i < 16; i++) {
        int a = i * 256, to = 20 + v * (i & 1 ? 5 : 9) / 100;
        for (int r = 20; r <= to; r++) fx_dot(60 + r * fx_sin(a) / 4096, 54 + r * fx_cos(a) / 4096, FX_WHITE);
    }
    ui_text_mid(pct, 117, 206, 220, C_TEXT, F_3XL);
    ui_text(T("Saved right away", "调整后立即保存"), 12, 238, 216, AL_CENTER, C_MUTED, F_XS);
    ui_legend_tap("+5", T("Preset", "预设"), "-5");
    ui_legend_hold("100%", "10%");
}

static const struct { int16_t min; Tr city; } ZONES[] = {
    { -600, { "Honolulu", "檀香山" } }, { -480, { "Los Angeles (winter)", "洛杉矶（冬）" } },
    { -420, { "Denver, LA (summer)", "丹佛、洛杉矶（夏）" } }, { -360, { "Chicago (winter)", "芝加哥（冬）" } },
    { -300, { "New York (winter)", "纽约（冬）" } }, { -240, { "New York (summer)", "纽约（夏）" } },
    { -180, { "Sao Paulo", "圣保罗" } }, { 0, { "London (winter)", "伦敦（冬）" } },
    { 60, { "Paris, London (summer)", "巴黎、伦敦（夏）" } }, { 120, { "Paris (summer), Cairo", "巴黎（夏）、开罗" } },
    { 180, { "Istanbul, Moscow", "伊斯坦布尔、莫斯科" } }, { 210, { "Tehran", "德黑兰" } },
    { 240, { "Dubai", "迪拜" } }, { 300, { "Karachi", "卡拉奇" } }, { 330, { "Delhi, Mumbai", "德里、孟买" } },
    { 360, { "Dhaka", "达卡" } }, { 420, { "Bangkok, Hanoi", "曼谷、河内" } },
    { 480, { "Beijing, Singapore", "北京、新加坡" } }, { 540, { "Tokyo, Seoul", "东京、首尔" } },
    { 570, { "Adelaide (winter)", "阿德莱德（冬）" } }, { 600, { "Sydney (winter)", "悉尼（冬）" } },
    { 660, { "Sydney (summer)", "悉尼（夏）" } }, { 720, { "Auckland (winter)", "奥克兰（冬）" } },
    { 780, { "Auckland (summer)", "奥克兰（夏）" } },
};

static void zone_key(int kind, int btn) {
    if (btn == KB_BTN_OK) { ui_go_back(); return; }
    int step = kind == KB_ACT_LONG ? 180 : 30;
    store_set_tz_min(clampi(store_tz_min() + (btn == KB_BTN_UP ? step : -step), -720, 840));
}

static void draw_zone(uint32_t now) {
    static int facing;
    int min = store_tz_min(), a = min < 0 ? -min : min;
    char big[16], line[32];
    time_t t = time(NULL);
    bool clock = t >= (time_t)1700000000;
    snprintf(big, sizeof(big), "%c%d:%02d", min < 0 ? '-' : '+', a / 60, a % 60);
    ui_fx(46, 188);
    s_moving = facing != min / 4;
    fx_globe(60, 55, 31, ui_glide(&facing, min / 4), (uint32_t)t, false, 0, 0, now);
    ui_text_mid(big, 120, 206, 216, C_TEXT, F_XL);
    const char *city = "";
    for (size_t i = 0; i < sizeof(ZONES) / sizeof(ZONES[0]); i++) if (ZONES[i].min == min) city = tr(ZONES[i].city);
    ui_text(city, 12, 226, 216, AL_CENTER, C_TEXT, F_S);
    if (clock) {
        struct tm tm;
        t += min * 60;
        gmtime_r(&t, &tm);
        snprintf(line, sizeof(line), T("It is %02d:%02d there", "当地时间 %02d:%02d"), tm.tm_hour, tm.tm_min);
    } else snprintf(line, sizeof(line), "%s", T("Hours from UTC", "与 UTC 相差"));
    ui_text(line, 12, 246, 216, AL_CENTER, C_MUTED, F_XS);
    ui_legend_tap("+30m", T("Done", "完成"), "-30m");
    ui_legend_hold("+3h", "-3h");
}

// ---------- scoreboard ----------

static struct { int score[2], undo[2]; uint32_t reset_until, lit_until; int lit; } s_sc;

static void score_key(int kind, int btn, uint32_t now) {
    if (btn == KB_BTN_OK) {
        if (!until(s_sc.reset_until, now)) {
            s_sc.reset_until = now + 2500u;
            toast(T("Press OK again to clear both", "再按一次确定键清零"), true);
            return;
        }
        s_sc.score[0] = s_sc.score[1] = 0;
        s_sc.reset_until = now;
        g_ui.toast_until = now;
        (void)audio_kit_chime(0);
        return;
    }
    int team = btn == KB_BTN_UP ? 0 : 1;
    s_sc.score[team] = clampi(s_sc.score[team] + (kind == KB_ACT_TAP ? 1 : -1), 0, 999);
    s_sc.lit = team;
    s_sc.lit_until = now + 180u;
    (void)audio_kit_beep(kind == KB_ACT_TAP ? 880 : 520, 35);
}

static void draw_score(uint32_t now) {
    for (int i = 0; i < 2; i++) {
        char num[8];
        uint32_t col = i ? C_TEXT : C_HOT;
        snprintf(num, sizeof(num), "%d", s_sc.score[i]);
        bool lit = s_sc.lit == i && until(s_sc.lit_until, now);
        int x = 12 + i * 111;
        ui_box(x, UI_BODY_TOP, 105, 204, lit ? col : C_BG);
        ui_text_mid(i ? T("White", "白队") : T("Red", "红队"), x + 52, 72, 92, lit ? C_INK : col, F_L);
        ui_text_mid(num, x + 53, 148, 100, lit ? C_INK : C_TEXT, num[2] ? F_2XL : F_3XL);
        ui_icon(i ? IC_DOWN : IC_UP, x + 52, 218, 22, lit ? C_INK : C_MUTED);
    }
    ui_legend_tap(T("Red", "红队"), T("Clear", "清零"), T("White", "白队"));
    ui_legend_hold("-1", "-1");
}

// ---------- generator, dice and coin ----------

enum { GEN_PASS, GEN_HEX, GEN_UUID, GEN_DICE, GEN_COIN, GEN_MODES };
enum { ROLL_MS = 700 };
static struct { int mode, d6, d20, d100; bool heads; char text[40]; uint32_t at; } s_gen;

static void gen_roll(void) {
    static const char *const sets[4] = { "ABCDEFGHJKLMNPQRSTUVWXYZ", "abcdefghijkmnopqrstuvwxyz", "23456789", "!@#$%&*+-=.?" };
    static const char hex[] = "0123456789abcdef";
    char *t = s_gen.text;
    memset(t, 0, sizeof(s_gen.text));
    s_gen.at = clock_ms();
    if (s_gen.mode == GEN_PASS) {
        // One of each kind first, the rest drawn evenly from all of them, then shuffled.
        unsigned total = 0;
        for (int k = 0; k < 4; k++) total += (unsigned)strlen(sets[k]);
        for (int i = 0; i < 24; i++) {
            if (i < 4) { t[i] = sets[i][pick((uint32_t)strlen(sets[i]))]; continue; }
            unsigned r = pick(total);
            int k = 0;
            while (r >= strlen(sets[k])) r -= (unsigned)strlen(sets[k++]);
            t[i] = sets[k][r];
        }
        for (int i = 23; i > 0; i--) {
            int j = (int)pick((uint32_t)i + 1u);
            char c = t[i]; t[i] = t[j]; t[j] = c;
        }
    } else if (s_gen.mode == GEN_HEX) {
        for (int i = 0; i < 32; i++) t[i] = hex[pick(16)];
    } else if (s_gen.mode == GEN_UUID) {
        for (int i = 0; i < 36; i++) {
            if (i == 8 || i == 13 || i == 18 || i == 23) t[i] = '-';
            else if (i == 14) t[i] = '4';
            else t[i] = hex[i == 19 ? 8u + pick(4) : pick(16)];
        }
    } else if (s_gen.mode == GEN_DICE) {
        s_gen.d6 = 1 + (int)pick(6);
        s_gen.d20 = 1 + (int)pick(20);
        s_gen.d100 = 1 + (int)pick(100);
        snprintf(t, sizeof(s_gen.text), "D6 %d, D20 %d, D100 %d", s_gen.d6, s_gen.d20, s_gen.d100);
    } else {
        s_gen.heads = pick(2) != 0;
        snprintf(t, sizeof(s_gen.text), "%s", s_gen.heads ? "Heads" : "Tails");
    }
}

static void gen_key(int kind, int btn) {
    if (kind == KB_ACT_LONG) {
        if (btn != KB_BTN_UP) return;
        if (hid_engine_link_state() == 0) toast(ui_no_computer(), true);
        else if (hid_engine_send_text(s_gen.text, 0) > 0) toast(T("Typing now", "正在输入"), false);
        else toast(T("Busy, try again", "正忙，请再试一次"), true);
        return;
    }
    if (btn == KB_BTN_UP) s_gen.mode = (s_gen.mode + GEN_MODES - 1) % GEN_MODES;
    else if (btn == KB_BTN_DOWN) s_gen.mode = (s_gen.mode + 1) % GEN_MODES;
    gen_roll();
}

static void draw_die_face(int cx, int cy, int v) {
    ui_rect(cx - 36, cy - 36, 72, 72, C_TEXT, 0);
    static const int8_t at[6][6] = {   // positions on a 3x3 grid, -1 ends the list
        { 4, -1 }, { 2, 6, -1 }, { 2, 4, 6, -1 }, { 0, 2, 6, 8, -1 }, { 0, 2, 4, 6, 8, -1 }, { 0, 2, 3, 5, 6, 8 },
    };
    for (int i = 0; i < 6 && at[v - 1][i] >= 0; i++) {
        int p = at[v - 1][i];
        ui_rect(cx - 6 + (p % 3 - 1) * 20, cy - 6 + (p / 3 - 1) * 20, 12, 12, C_INK, 0);
    }
}

static void draw_gen(uint32_t now) {
    static const Tr names[GEN_MODES] = {
        { "Password, 24 characters", "密码，24 位" }, { "Hex key, 128 bit", "十六进制密钥，128 位" },
        { "UUID, version 4", "UUID 第 4 版" }, { "Dice", "骰子" }, { "Coin", "硬币" },
    };
    char line[24], text[40];
    uint32_t age = now - s_gen.at;
    bool rolling = age < ROLL_MS;
    s_moving = rolling;
    snprintf(text, sizeof(text), "%s", s_gen.text);
    for (int i = 0; rolling && s_gen.mode <= GEN_UUID && text[i]; i++)   // it settles from the left
        if (i >= (int)age / 16 && text[i] != '-') text[i] = "0123456789abcdefKMRTXYZ#%&"[fx_hash(now / 40u * 64u + (uint32_t)i) % 26u];
    int d6 = s_gen.d6, d20 = s_gen.d20, d100 = s_gen.d100;
    if (rolling) {
        uint32_t k = fx_hash(now / 70u);
        d6 = 1 + (int)(k % 6u);
        d20 = 1 + (int)(k % 20u);
        d100 = 1 + (int)(k % 100u);
    }
    for (int i = 0; i < GEN_MODES; i++) ui_rect(82 + i * 16, UI_BODY_TOP, 10, 3, i == s_gen.mode ? C_TEXT : C_PANEL2, 2);
    ui_text(tr(names[s_gen.mode]), 12, 60, 216, AL_CENTER, C_TEXT, F_S);
    ui_panel(12, 82, 216, 150);
    if (s_gen.mode == GEN_PASS || s_gen.mode == GEN_HEX) {
        int rows = s_gen.mode == GEN_PASS ? 3 : 4;
        for (int r = 0; r < rows; r++) {
            snprintf(line, sizeof(line), "%.4s %.4s", text + r * 8, text + r * 8 + 4);
            ui_text_mid(line, 120, 157 + (2 * r - rows + 1) * 17, 204, C_TEXT, F_L);
        }
    } else if (s_gen.mode == GEN_UUID) {
        snprintf(line, sizeof(line), "%.19s", text);
        ui_text_mid(line, 120, 142, 208, C_TEXT, F_M);
        ui_text_mid(text + 19, 120, 172, 208, C_TEXT, F_M);
    } else if (s_gen.mode == GEN_DICE) {
        draw_die_face(120, 136, d6);
        snprintf(line, sizeof(line), "D20 %d", d20);
        ui_text_mid(line, 66, 204, 96, C_TEXT, F_M);
        snprintf(line, sizeof(line), "D100 %d", d100);
        ui_text_mid(line, 172, 204, 100, C_TEXT, F_M);
    } else {
        int up = rolling ? 88 * fx_cos((int)((ROLL_MS - age) * (ROLL_MS - age) / 28u)) / 4096 : 88;      // it turns over and lands
        if (up < 0) up = -up;
        if (up < 6) up = 6;
        ui_fx(92, 194);
        for (int y = 0; y < up / 2; y++) for (int x = -22; x < 22; x++) {
            int v = (2 * y + 1 - up / 2) * 44 / (up / 2) / 2, d = x * x + v * v;
            if (d < 484) fx_dot(60 + x, 71 - up / 4 + y, d > 440 || d < 360 ? FX_WHITE : FX_GREY);
        }
        if (!rolling) {
            uint32_t rows[24];
            int w = 0, h = ui_icon_rows(s_gen.heads ? IC_SUN : IC_MOON, rows, &w);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (rows[y] >> (31 - x) & 1u) fx_dot(60 - w / 2 + x, 71 - h / 2 + y, FX_NONE);
            ui_text_mid(s_gen.heads ? T("Heads", "正面") : T("Tails", "反面"), 120, 212, 200, C_TEXT, F_L);
        }
    }
    ui_text(T("Nothing here is stored", "内容不会保存在胸牌上"), 12, 241, 216, AL_CENTER, C_MUTED, F_XS);
    ui_legend_tap(T("Kind", "类型"), T("New", "再来"), T("Kind", "类型"));
    ui_legend_hold(T("Type it", "输入"), "");
}

// ---------- snake ----------

#define SN_COLS 13
#define SN_ROWS 14
#define SN_CELL 16
#define SN_MAX  60
static struct {
    int8_t x[SN_MAX], y[SN_MAX];
    int len, dir, turn[3], turns, score, step_ms, fx, fy;
    uint32_t last_ms;
    bool started, running, over;
} s_sn;
static int s_sn_best;

static bool snake_on(int x, int y) {
    for (int i = 0; i < s_sn.len; i++) if (s_sn.x[i] == x && s_sn.y[i] == y) return true;
    return false;
}

static void snake_food(void) {
    do { s_sn.fx = (int)pick(SN_COLS); s_sn.fy = (int)pick(SN_ROWS); } while (snake_on(s_sn.fx, s_sn.fy));
}

static void snake_setup(void) {
    memset(&s_sn, 0, sizeof(s_sn));
    s_sn.len = 4;
    for (int i = 0; i < 4; i++) { s_sn.x[i] = (int8_t)(6 - i); s_sn.y[i] = 7; }
    s_sn.dir = 1;
    s_sn.step_ms = 260;
    snake_food();
}

static void snake_key(int kind, int btn, uint32_t now) {
    if (kind != KB_ACT_TAP) return;
    if (btn == KB_BTN_OK) {
        if (s_sn.over || !s_sn.started) { snake_setup(); s_sn.started = s_sn.running = true; }
        else s_sn.running = !s_sn.running;
        s_sn.last_ms = now;
    } else if (s_sn.running && s_sn.turns < 3) {
        int from = s_sn.turns ? s_sn.turn[s_sn.turns - 1] : s_sn.dir;
        s_sn.turn[s_sn.turns++] = (from + (btn == KB_BTN_UP ? 3 : 1)) & 3;
    }
}

static void snake_tick(uint32_t now) {
    static const int dx[4] = { 0, 1, 0, -1 }, dy[4] = { -1, 0, 1, 0 };
    if (!s_sn.running || now - s_sn.last_ms < (uint32_t)s_sn.step_ms) return;
    s_sn.last_ms = now;
    s_draw_now = true;
    if (s_sn.turns) {
        s_sn.dir = s_sn.turn[0];
        memmove(&s_sn.turn[0], &s_sn.turn[1], 2 * sizeof(int));
        s_sn.turns--;
    }
    int nx = s_sn.x[0] + dx[s_sn.dir], ny = s_sn.y[0] + dy[s_sn.dir];
    bool eat = nx == s_sn.fx && ny == s_sn.fy;
    bool hit = nx < 0 || nx >= SN_COLS || ny < 0 || ny >= SN_ROWS;
    for (int i = 0; i < s_sn.len - (eat ? 0 : 1); i++) hit |= s_sn.x[i] == nx && s_sn.y[i] == ny;
    if (hit) {
        s_sn.over = true;
        s_sn.running = false;
        (void)audio_kit_chime(2);
        return;
    }
    if (eat && s_sn.len < SN_MAX) s_sn.len++;
    memmove(&s_sn.x[1], &s_sn.x[0], (size_t)s_sn.len - 1u);
    memmove(&s_sn.y[1], &s_sn.y[0], (size_t)s_sn.len - 1u);
    s_sn.x[0] = (int8_t)nx;
    s_sn.y[0] = (int8_t)ny;
    if (!eat) return;
    s_sn.score += 10;
    if (s_sn.score > s_sn_best) s_sn_best = s_sn.score;
    s_sn.step_ms = clampi(s_sn.step_ms - 5, 120, 260);
    snake_food();
    if (!audio_kit_is_busy()) (void)audio_kit_beep(1320, 25);
}

static void draw_snake(uint32_t now) {
    enum { X0 = 16, Y0 = 44 };
    char line[32];
    ui_rect(X0 - 2, Y0 - 2, 2, SN_ROWS * SN_CELL + 4, C_TEXT, 0);
    ui_rect(X0 + SN_COLS * SN_CELL, Y0 - 2, 2, SN_ROWS * SN_CELL + 4, C_TEXT, 0);
    ui_rect(X0, Y0 + SN_ROWS * SN_CELL, SN_COLS * SN_CELL, 2, C_TEXT, 0);
    ui_fx(Y0, Y0 + SN_ROWS * SN_CELL);
    for (int y = 0; y < SN_ROWS; y++) for (int x = 0; x < SN_COLS; x++) fx_dot(X0 / 2 + x * 8 + 4, Y0 / 2 + y * 8 + 4, FX_GREY);
    int fx = X0 / 2 + s_sn.fx * 8 + 4, fy = Y0 / 2 + s_sn.fy * 8 + 4, beat = (int)(now % 900u) / 100;
    fx_box(fx - 2, fy - 2, 5, 5, FX_RED);
    if (s_sn.running && beat < 4) fx_ping(fx, fy, 3 + beat, FX_RED);
    for (int i = s_sn.len - 1; i >= 0; i--) {
        int x = X0 / 2 + s_sn.x[i] * 8, y = Y0 / 2 + s_sn.y[i] * 8;
        if (s_sn.over && now / 150u % 2u) { fx_shade_box(x, y, 8, 8, 6, FX_WHITE); continue; }
        fx_box(x, y, 8, 8, FX_WHITE);
        if (i) { fx_box(x + 3, y + 3, 2, 2, FX_NONE); continue; }
        static const int8_t eye[4][4] = { { 1, 2, 6, 2 }, { 5, 1, 5, 6 }, { 1, 5, 6, 5 }, { 2, 1, 2, 6 } };
        for (int k = 0; k < 4; k += 2) fx_box(x + eye[s_sn.dir][k], y + eye[s_sn.dir][k + 1], 1, 1, FX_NONE);
    }
    for (int i = 1; i < s_sn.len; i++) {                      // gaps between the coils, not along the body
        int dx = s_sn.x[i - 1] - s_sn.x[i], dy = s_sn.y[i - 1] - s_sn.y[i];
        int x = X0 / 2 + s_sn.x[i] * 8, y = Y0 / 2 + s_sn.y[i] * 8;
        if (dx) { fx_box(x, y, 8, 1, FX_NONE); fx_box(x, y + 7, 8, 1, FX_NONE); }
        else if (dy) { fx_box(x, y, 1, 8, FX_NONE); fx_box(x + 7, y, 1, 8, FX_NONE); }
    }
    if (!s_sn.running) {
        snprintf(line, sizeof(line), T("Score %d, best %d", "得分 %d，最高 %d"), s_sn.score, s_sn_best);
        dialog(s_sn.over ? T("Game over", "游戏结束") : s_sn.started ? T("Paused", "已暂停") : T("Snake", "贪吃蛇"),
               s_sn.over ? C_HOT : C_TEXT, line,
               s_sn.over ? T("OK plays again", "按确定键再玩一次") : s_sn.started ? T("OK goes on", "按确定键继续") : T("OK starts", "按确定键开始"));
    }
    ui_legend_tap(T("Left", "左转"), s_sn.running ? T("Pause", "暂停") : T("Play", "开始"), T("Right", "右转"));
    ui_legend_hold("", "");
}

// ---------- sky runner ----------

#define SKY_TOP   42
#define SKY_FLOOR 262
#define GAP_H     72
static struct { float x[2], y, vy, gone; int gap[2], score; bool passed[2], paused; int state; uint32_t last_ms; } s_fl;
static int s_fl_best;

static int sky_gap(void) { return 66 + (int)pick(100); }

static void sky_setup(bool run, uint32_t now) {
    memset(&s_fl, 0, sizeof(s_fl));
    s_fl.x[0] = 196;
    s_fl.x[1] = 316;
    s_fl.gap[0] = sky_gap();
    s_fl.gap[1] = sky_gap();
    s_fl.y = 140;
    s_fl.vy = run ? -300 : 0;
    s_fl.state = run ? 1 : 0;
    s_fl.last_ms = now;
}

static void sky_key(int kind, int btn, uint32_t now) {
    if (kind != KB_ACT_TAP) return;
    if (btn == KB_BTN_DOWN) {
        if (s_fl.state == 1) s_fl.paused = !s_fl.paused;
    } else if (s_fl.state != 1) {
        sky_setup(true, now);
    } else if (s_fl.paused) {
        s_fl.paused = false;
    } else {
        s_fl.vy = -325;
    }
    s_fl.last_ms = now;
}

static void sky_tick(uint32_t now) {
    if (s_fl.state != 1 || s_fl.paused) { s_fl.last_ms = now; return; }
    uint32_t ms = now - s_fl.last_ms;
    if (ms < 32u) return;
    s_fl.last_ms = now;
    s_draw_now = true;
    float dt = (float)(ms > 80u ? 80u : ms) * 0.001f;
    s_fl.vy = s_fl.vy + 1080.0f * dt > 390.0f ? 390.0f : s_fl.vy + 1080.0f * dt;
    s_fl.y += s_fl.vy * dt;
    if (s_fl.y < SKY_TOP) { s_fl.y = SKY_TOP; if (s_fl.vy < 0) s_fl.vy = 0; }
    bool hit = s_fl.y >= SKY_FLOOR - 12;
    for (int i = 0; i < 2; i++) {
        s_fl.x[i] -= 60.0f * dt;
        s_fl.gone += 30.0f * dt;
        if (s_fl.x[i] < -28.0f) {
            s_fl.x[i] = s_fl.x[i ^ 1] + 120.0f;
            s_fl.gap[i] = sky_gap();
            s_fl.passed[i] = false;
        }
        if (!s_fl.passed[i] && s_fl.x[i] + 26.0f < 56.0f) {
            s_fl.passed[i] = true;
            if (++s_fl.score > s_fl_best) s_fl_best = s_fl.score;
            if (!audio_kit_is_busy()) (void)audio_kit_beep(1320, 25);
        }
        if (s_fl.x[i] < 65.0f && s_fl.x[i] + 25.0f > 58.0f &&
            (s_fl.y + 1.0f < (float)s_fl.gap[i] || s_fl.y + 11.0f > (float)(s_fl.gap[i] + GAP_H))) hit = true;
    }
    if (!hit) return;
    if (s_fl.y > SKY_FLOOR - 12) s_fl.y = SKY_FLOOR - 12;
    s_fl.state = 2;
    (void)audio_kit_chime(2);
}

static void draw_sky(void) {
    static const uint8_t wing[3][8] = {                      // glides, flaps, falls
        { 0x0C, 0x1E, 0x1B, 0xFF, 0x7E, 0x3C, 0x00, 0x00 }, { 0x4C, 0x7E, 0x3B, 0x1F, 0x1E, 0x0C, 0x00, 0x00 }, { 0x0C, 0x1E, 0x1B, 0x1F, 0x3E, 0x7C, 0x40, 0x00 },
    };
    ui_fx(SKY_TOP + 2, SKY_FLOOR);
    for (int i = 0; i < 34; i++) {                           // far stars go by slower
        uint32_t k = fx_hash((uint32_t)i + 31u);
        int far = 1 + (int)(k % 3u), x = 127 - (int)(((uint32_t)s_fl.gone * (uint32_t)far / 6u + (k >> 9)) % 128u);
        fx_dot(x, SKY_TOP / 2 + 2 + (int)((k >> 18) % 106u), far == 3 ? FX_WHITE : FX_GREY);
    }
    for (int i = 0; i < 2; i++) {
        int x = (int)s_fl.x[i] / 2, top = s_fl.gap[i] / 2, bot = (s_fl.gap[i] + GAP_H) / 2;
        for (int s = 0; s < 2; s++) {
            int y = s ? bot : SKY_TOP / 2, h = s ? SKY_FLOOR / 2 - bot : top - SKY_TOP / 2;
            fx_box(x, y, 13, h, FX_NONE);
            fx_box(x, y, 2, h, FX_WHITE);
            fx_box(x + 12, y, 1, h, FX_WHITE);
            fx_shade_box(x + 2, y, 4, h, 9, FX_WHITE);
            fx_box(x - 1, s ? bot : top - 5, 15, 5, FX_WHITE);
        }
    }
    int y = (int)s_fl.y / 2, pose = s_fl.state != 1 ? 0 : s_fl.vy < -80 ? 2 : s_fl.vy > 160 ? 1 : 0;
    fx_box(26, y - 2, 11, 10, FX_NONE);
    for (int j = 0; j < 8; j++) for (int i = 0; i < 8; i++) if (wing[pose][j] >> (7 - i) & 1) fx_dot(27 + i, y - 1 + j, FX_WHITE);
    fx_box(35, y + 2, 2, 1, FX_RED);
    ui_rect(0, SKY_FLOOR, 240, 2, C_TEXT, 0);
    char line[32];
    if (s_fl.state != 1 || s_fl.paused) {
        snprintf(line, sizeof(line), T("Score %d, best %d", "得分 %d，最高 %d"), s_fl.score, s_fl_best);
        dialog(s_fl.paused ? T("Paused", "已暂停") : s_fl.state == 2 ? T("Crashed", "撞上了") : T("Sky Runner", "飞鸟"),
               s_fl.state == 2 ? C_HOT : C_TEXT, line,
               s_fl.paused ? T("OK goes on", "按确定键继续") : s_fl.state == 2 ? T("OK plays again", "按确定键再玩一次") : T("OK starts", "按确定键开始"));
    }
    ui_legend_tap(T("Flap", "飞"), T("Flap", "飞"), T("Pause", "暂停"));
    ui_legend_hold("", "");
}

// ---------- torch ----------

enum { TORCH_SOFT, TORCH_FULL, TORCH_WARM, TORCH_RED, TORCH_BEACON, TORCH_MODES };
static struct { int mode; bool lit; uint32_t label_until; } s_to;

// The torch drives the backlight itself so the saved brightness never changes.
static void torch_light(void) {
    bool full = s_to.lit && (s_to.mode == TORCH_FULL || s_to.mode == TORCH_BEACON);
    bsp_display_backlight((uint8_t)(full ? 100 : store_brightness()));
}

static void torch_key(int kind, int btn, uint32_t now) {
    if (kind == KB_ACT_LONG) {
        if (btn != KB_BTN_DOWN) return;
        s_to.mode = TORCH_BEACON;
        s_to.lit = true;
    } else if (btn == KB_BTN_OK) {
        s_to.lit = !s_to.lit;
    } else {
        s_to.mode = (s_to.mode + (btn == KB_BTN_UP ? TORCH_MODES - 1 : 1)) % TORCH_MODES;
        s_to.lit = true;
    }
    s_to.label_until = now + 2500u;
    torch_light();
}

static void draw_torch(uint32_t now) {
    static const Tr names[TORCH_MODES] = {
        { "Soft white", "柔和白光" }, { "Full power", "最亮" }, { "Warm", "暖光" }, { "Night red", "夜间红光" }, { "Beacon", "闪烁信号" },
    };
    static const uint32_t cols[TORCH_MODES] = { 0xFFFFFF, 0xFFFFFF, 0xFFB45A, 0xE02030, 0xFFFFFF };
    uint32_t bg = s_to.lit ? cols[s_to.mode] : C_BG;
    if (s_to.lit && s_to.mode == TORCH_BEACON && now % 1000u >= 500u) bg = C_BG;
    uint32_t fg = bg == C_BG ? C_TEXT : C_INK;
    ui_rect(0, 0, 240, 320, bg, 0);
    if (s_to.lit && !until(s_to.label_until, now)) return;
    ui_icon(IC_TORCH, 120, 110, 36, fg);
    ui_text_mid(s_to.lit ? tr(names[s_to.mode]) : T("Torch is off", "手电筒已关"), 120, 160, 220, fg, F_L);
    ui_text_mid(T("UP and DOWN change the light", "上下键切换灯光"), 120, 200, 220, fg, F_XS);
    ui_text_mid(T("OK turns it on or off", "确定键开关"), 120, 222, 220, fg, F_XS);
    ui_text_mid(T("Hold OK to go back", "长按确定键返回"), 120, 244, 220, fg, F_XS);
}

// ---------- synth ----------

static struct { int note, octave, chime; } s_sy;
static const int16_t NOTE_HZ[12] = { 262, 294, 330, 349, 392, 440, 494, 523, 587, 659, 698, 784 };
static const char NOTE_NAME[] = "CDEFGABCDEFG";

static int synth_hz(void) {
    int hz = NOTE_HZ[s_sy.note];
    return s_sy.octave < 0 ? hz / 2 : hz << s_sy.octave;
}

static void synth_key(int kind, int btn) {
    if (kind == KB_ACT_LONG) {
        if (btn == KB_BTN_UP) s_sy.octave = s_sy.octave >= 2 ? -1 : s_sy.octave + 1;
        else if (!audio_kit_is_busy()) { s_sy.chime = s_sy.chime % 5 + 1; (void)audio_kit_chime(s_sy.chime); }
        return;
    }
    if (btn != KB_BTN_OK) s_sy.note = (s_sy.note + (btn == KB_BTN_UP ? 11 : 1)) % 12;
    if (!audio_kit_is_busy() && !audio_kit_beep(synth_hz(), btn == KB_BTN_OK ? 380 : 120))
        toast(T("The speaker is busy", "扬声器正忙"), true);
}

static void draw_synth(uint32_t now) {
    static int swing;
    char name[16], hz[16];
    bool busy = audio_kit_is_busy();
    snprintf(name, sizeof(name), "%c%d", NOTE_NAME[s_sy.note], 4 + (s_sy.note >= 7) + s_sy.octave);
    snprintf(hz, sizeof(hz), "%d Hz", synth_hz());
    ui_text(name, 18, 48, 90, AL_LEFT, busy ? C_HOT : C_TEXT, F_2XL);
    ui_text(hz, 122, 66, 100, AL_RIGHT, C_MUTED, F_M);
    ui_fx(94, 134);
    ui_glide(&swing, busy ? 9 : 0);                           // the wave gets tighter with the note
    s_moving = busy || swing;
    int last = 0;
    for (int x = 0; x < 102; x++) {
        int v = swing * fx_sin(x * synth_hz() / 14 + (int)now * 6) / 4096;
        for (int j = x ? (last < v ? last : v) : v; j <= (x && last > v ? last : v); j++) fx_dot(9 + x, 57 + j, busy ? FX_RED : FX_WHITE);
        last = v;
    }
    for (int i = 0; i < 12; i++) ui_rect(18 + i * 17, 142, 15, 100, i == s_sy.note ? C_HOT : C_TEXT, 0);
    for (int i = 0; i < 11; i++) if (i % 7 != 2 && i % 7 != 6) {
        ui_rect(18 + i * 17 + 10, 142, 12, 60, C_BG, 0);
        ui_rect(18 + i * 17 + 12, 142, 8, 58, C_PANEL2, 0);
    }
    if (store_volume() == 0) ui_text(T("Volume is 0 in Settings", "设置里的音量是 0"), 12, 246, 216, AL_CENTER, C_HOT, F_XS);
    ui_legend_tap(T("Lower", "低音"), T("Play", "弹奏"), T("Higher", "高音"));
    ui_legend_hold(T("Octave", "八度"), T("Tune", "旋律"));
}

// ---------- morse ----------

#define MORSE_UNITS 128
static const char *const MORSE_TEXT[4] = { "SOS", "HELLO", "KEY BOX", "OPEN" };
static struct {
    int preset, wpm, units, unit_ms;
    uint32_t start_ms;
    bool playing;
    char marks[48];
    uint8_t plan[MORSE_UNITS];
} s_mo = { .wpm = 15, .unit_ms = 80 };

static const char *morse_of(char c) {
    static const char *const az[26] = {
        ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--",
        "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--..",
    };
    return c >= 'A' && c <= 'Z' ? az[c - 'A'] : "";
}

static void morse_units(int on, int n) {
    while (n-- > 0 && s_mo.units < MORSE_UNITS) s_mo.plan[s_mo.units++] = (uint8_t)on;
}

static void morse_plan(void) {
    size_t used = 0;
    s_mo.units = 0;
    s_mo.marks[0] = '\0';
    for (const char *p = MORSE_TEXT[s_mo.preset]; *p; p++) {
        if (*p == ' ') { morse_units(0, 4); used += (size_t)snprintf(s_mo.marks + used, sizeof(s_mo.marks) - used, "/ "); continue; }
        const char *code = morse_of(*p);
        for (const char *m = code; *m; m++) { morse_units(1, *m == '-' ? 3 : 1); morse_units(0, 1); }
        morse_units(0, 2);
        used += (size_t)snprintf(s_mo.marks + used, sizeof(s_mo.marks) - used, "%s ", code);
    }
}

static void morse_stop(void) {
    if (s_mo.playing) audio_kit_morse_stop();
    s_mo.playing = false;
}

static void morse_key(int kind, int btn, uint32_t now) {
    if (kind == KB_ACT_LONG) {
        if (btn != KB_BTN_UP) return;
        morse_stop();
        s_mo.wpm = s_mo.wpm >= 25 ? 10 : s_mo.wpm + 5;
        return;
    }
    if (btn != KB_BTN_OK) {
        morse_stop();
        s_mo.preset = (s_mo.preset + (btn == KB_BTN_UP ? 3 : 1)) % 4;
        morse_plan();
        return;
    }
    if (s_mo.playing) { morse_stop(); return; }
    if (!audio_kit_morse_start(MORSE_TEXT[s_mo.preset], s_mo.wpm)) { toast(T("The speaker is busy", "扬声器正忙"), true); return; }
    s_mo.unit_ms = 1200 / s_mo.wpm;
    s_mo.start_ms = now;
    s_mo.playing = true;
}

static void draw_morse(uint32_t now) {
    char line[24];
    int unit = s_mo.playing ? (int)((now - s_mo.start_ms) / (uint32_t)s_mo.unit_ms) : 0;
    if (s_mo.playing && unit >= s_mo.units) s_mo.playing = false;
    bool lamp = s_mo.playing && s_mo.plan[unit];
    ui_box(12, UI_BODY_TOP, 216, 110, lamp ? C_TEXT : C_BG);
    ui_text_mid(MORSE_TEXT[s_mo.preset], 120, 105, 200, lamp ? C_INK : C_TEXT, F_XL);
    ui_fx(172, 200);
    int step = 3 * (s_mo.playing ? (int)((now - s_mo.start_ms) % (uint32_t)s_mo.unit_ms) : 0) / s_mo.unit_ms;
    int still = s_mo.units * 3 > 102 ? 9 : 60 - s_mo.units * 3 / 2;
    for (int i = 0; i < s_mo.units && (s_mo.playing || still + i * 3 < 110); i++) {   // the tape runs past the red mark
        int x = (s_mo.playing ? 60 - unit * 3 - step : still) + i * 3;
        if (s_mo.plan[i]) fx_box(x, 89, i + 1 < s_mo.units && s_mo.plan[i + 1] ? 3 : 2, 6, s_mo.playing && i < unit ? FX_GREY : FX_WHITE);
    }
    if (s_mo.playing) fx_box(60, 86, 1, 12, FX_RED);
    ui_text_mid(s_mo.marks, 120, 214, 216, C_MUTED, F_S);
    snprintf(line, sizeof(line), T("%d words a minute", "每分钟 %d 词"), s_mo.wpm);
    ui_text(line, 12, 232, 216, AL_CENTER, C_MUTED, F_S);
    ui_legend_tap(T("Prev", "上一条"), s_mo.playing ? T("Stop", "停止") : T("Send", "发送"), T("Next", "下一条"));
    ui_legend_hold(T("Speed", "速度"), "");
}

// ---------- sound spectrum ----------

static struct { int val[10], peak[10], gain; bool frozen; uint32_t poll_ms, decay_ms; } s_mi = { .gain = 100 };

static void mic_key(int kind, int btn) {
    if (kind != KB_ACT_TAP) return;
    if (btn == KB_BTN_OK) s_mi.frozen = !s_mi.frozen;
    else s_mi.gain = clampi(s_mi.gain + (btn == KB_BTN_UP ? 25 : -25), 50, 300);
}

static void mic_tick(uint32_t now) {
    if (s_mi.frozen || !audio_kit_mic_running() || now - s_mi.poll_ms < 40u) return;
    s_mi.poll_ms = now;
    uint8_t level[SPEC_BANDS];
    audio_kit_spectrum(level);
    memset(s_mi.val, 0, sizeof(s_mi.val));
    for (int b = 0; b < SPEC_BANDS; b++) if (level[b] > s_mi.val[b * 10 / SPEC_BANDS]) s_mi.val[b * 10 / SPEC_BANDS] = level[b];
    bool fall = now - s_mi.decay_ms >= 120u;
    if (fall) s_mi.decay_ms = now;
    for (int i = 0; i < 10; i++) {
        s_mi.val[i] = clampi(s_mi.val[i] * s_mi.gain / 100, 0, 100);
        if (fall) s_mi.peak[i] -= 2;
        if (s_mi.peak[i] < s_mi.val[i]) s_mi.peak[i] = s_mi.val[i];
    }
    s_draw_now = true;
}

static void draw_mic(void) {
    char line[32];
    if (!audio_kit_mic_running()) {
        ui_icon(IC_MIC, 120, 116, 36, C_TEXT);
        ui_text_mid(T("Starting the microphone...", "正在启动麦克风…"), 120, 160, 200, C_TEXT, F_S);
    } else {
        ui_fx(52, 222);
        for (int i = 0; i < 10; i++) {
            int x = 11 + i * 10, n = s_mi.val[i] * 27 / 100, top = s_mi.peak[i] * 27 / 100;
            for (int k = 0; k < 28; k++) {
                if (k <= n) fx_box(x, 108 - k * 3, 8, 2, k > 20 ? FX_RED : FX_WHITE);
                else if (k == top) fx_box(x, 108 - k * 3, 8, 1, k > 20 ? FX_RED : FX_WHITE);
                else fx_dot(x + 4, 108 - k * 3, FX_GREY);
            }
        }
    }
    ui_text(T("Low", "低音"), 22, 226, 60, AL_LEFT, C_MUTED, F_XS);
    ui_text(T("High", "高音"), 158, 226, 60, AL_RIGHT, C_MUTED, F_XS);
    snprintf(line, sizeof(line), T("Gain x%d.%02d", "增益 x%d.%02d"), s_mi.gain / 100, s_mi.gain % 100);
    ui_text(line, 80, 226, 80, AL_CENTER, C_TEXT, F_XS);
    ui_text(T("Nothing is recorded", "不会录音"), 12, 244, 216, AL_CENTER, C_MUTED, F_XS);
    ui_legend_tap(T("Louder", "调高"), s_mi.frozen ? T("Go on", "继续") : T("Freeze", "定格"), T("Softer", "调低"));
    ui_legend_hold("", "");
}

// ---------- help cards: "# " heading, "$ " command, "- " bullet ----------

static int s_info_top, s_info_h;

static int info_layout(const char *p, bool paint) {
    int y = UI_BODY_TOP + 2 - s_info_top;
    while (*p) {
        char kind = p[0] && p[1] == ' ' ? p[0] : 0;
        bool head = kind == '#', cmd = kind == '$', dot = kind == '-';
        if (head || cmd || dot) p += 2;
        int font = head ? F_M : F_S, x = dot ? 26 : head ? 26 : (cmd ? 22 : 14), w = (cmd ? 214 : 224) - x;
        int step = ui_font(font)->line_height + (head ? 4 : 5);
        uint32_t col = cmd ? C_INK : C_TEXT;
        if (head && y > UI_BODY_TOP + 2 - s_info_top) y += 8;
        if (cmd) y += 5;
        bool first = true;
        do {
            size_t len = ui_line_break(p, font, w), vis = len;
            while (vis > 0 && p[vis - 1] == ' ') vis--;
            if (paint && y >= UI_BODY_TOP - 2 && y + step <= UI_BODY_BOT + 2) {
                char line[120];
                ui_utf8_copy(line, vis + 1 < sizeof(line) ? vis + 1 : sizeof(line), p);
                if (cmd) ui_rect(14, y - 4, 208, step + 3, C_TEXT, 0);
                if (head && first) ui_rect(14, y + 3, 6, 12, C_TEXT, 0);
                if (dot && first) ui_rect(14, y + 6, 4, 4, C_HOT, 0);
                ui_text(line, x, y, w + 4, AL_LEFT, col, font);
            }
            p += len;
            while (*p == ' ') p++;
            y += step;
            first = false;
        } while (*p && *p != '\n');
        if (*p == '\n') p++;
        y += cmd ? 7 : 3;
    }
    return y + s_info_top - UI_BODY_TOP;
}

static void info_key(int kind, int btn) {
    int room = s_info_h - (UI_BODY_BOT - UI_BODY_TOP);
    if (room < 0) room = 0;
    int step = kind == KB_ACT_LONG ? 600 : 60;
    if (btn == KB_BTN_OK) s_info_top = s_info_top >= room ? 0 : s_info_top + 180;
    else s_info_top += btn == KB_BTN_UP ? -step : step;
    s_info_top = clampi(s_info_top, 0, room);
}

static void draw_info(void) {
    const char *body = help_card_body(g_ui.param);
    s_info_h = info_layout(body, true);
    int view = UI_BODY_BOT - UI_BODY_TOP;
    if (s_info_h > view) {
        int thumb = view * view / s_info_h;
        ui_rect(230, UI_BODY_TOP, 3, view, C_PANEL2, 0);
        ui_rect(230, UI_BODY_TOP + (view - thumb) * s_info_top / (s_info_h - view), 3, thumb, C_TEXT, 1);
        ui_legend_tap(T("Up", "向上"), T("Page", "翻页"), T("Down", "向下"));
        ui_legend_hold(T("Top", "顶部"), T("End", "底部"));
    } else {
        ui_legend_tap("", "", "");
        ui_legend_hold("", "");
    }
}

// ---------- phone setup ----------

static void draw_phone(void) {
    int st = app_keybox_hotspot_state();
    if (st != KB_HOTSPOT_ON) {
        ui_qr_hide();
        bool bad = st == KB_HOTSPOT_FAILED;
        ui_icon(bad ? IC_WARN : IC_WIFI, 120, 116, 36, bad ? C_HOT : C_TEXT);
        ui_text_wrap(bad ? T("The hotspot did not start. Go back and try again.", "热点没有启动，请返回后重试。")
                         : T("Starting the hotspot...", "正在开启热点…"), 20, 150, 200, 3, AL_CENTER, C_TEXT, F_M);
        ui_legend_tap("", "", "");
        ui_legend_hold("", "");
        return;
    }
    char line[48];
    ui_text(T("1. Scan with your phone", "1. 用手机相机扫码连接"), 14, 46, 212, AL_LEFT, C_TEXT, F_S);
    ui_qr_plate(62, 74, 116);
    char qr[64];
    snprintf(qr, sizeof(qr), "WIFI:T:WPA;S:%s;P:%s;;", radio_ap_ssid(), radio_ap_pass());
    ui_qr_show(qr, 62, 74, 116);
    ui_text(T("2. Open this page", "2. 打开网页"), 14, 204, 212, AL_LEFT, C_TEXT, F_S);
    ui_text("http://192.168.4.1", 14, 222, 212, AL_LEFT, C_TEXT, F_M);
    snprintf(line, sizeof(line), "3. PIN  %06u", (unsigned)app_keybox_web_pin());
    ui_text(line, 14, 246, 212, AL_LEFT, C_TEXT, F_M);
    snprintf(line, sizeof(line), T("Password: %s", "密码：%s"), radio_ap_pass());
    ui_text(line, 14, 272, 212, AL_LEFT, C_MUTED, F_XS);
    ui_legend_hold("", "");
}

// ---------- confirmations ----------

static struct { int choice; bool sent, fresh; } s_cf;
static const struct { Tr ask, why, yes; const char *icon; } CONFIRMS[] = {
    [CF_CLEAR_BONDS] = { { "Forget all pairings?", "清除所有配对？" },
        { "Remove KeyBox in your computer's Bluetooth list too, then pair again.", "电脑蓝牙列表里的 KeyBox 也要删除，然后重新配对。" },
        { "Forget", "清除" }, IC_BT_OFF },
    [CF_DEEP_SLEEP] = { { "Go to deep sleep?", "进入深度睡眠？" },
        { "Everything turns off until you press a button or the alarm is due.", "全部功能关闭，按任意键或闹钟到点时醒来。" },
        { "Sleep", "睡眠" }, IC_MOON },
    [CF_BOOT_STOCK] = { { "Start the original firmware?", "启动原厂系统？" },
        { "Your keys stay here. To come back, run keybox toolbox on the Mac.", "密钥会保留。想回来时，在 Mac 上运行 keybox toolbox。" },
        { "Switch", "切换" }, IC_UNDO },
    [CF_REBOOT_DEVICE] = { { "Restart KeyBox?", "重新启动？" },
        { "It is back in a few seconds. Nothing is lost.", "几秒后恢复，数据不会丢失。" }, { "Restart", "重启" }, IC_SYNC },
    [CF_FORGET_WIFI] = { { "Forget saved Wi-Fi?", "忘记已保存的 Wi-Fi？" },
        { "The network name and password are erased. Other settings stay.", "网络名称和密码会被删除，其他设置不变。" },
        { "Forget", "忘记" }, IC_WIFI_OFF },
    [CF_FORGET_SSH] = { { "Delete the SSH key?", "删除 SSH 密钥？" },
        { "It cannot come back. Servers that know it will refuse you.", "删除后无法恢复，用它登录的服务器会拒绝你。" },
        { "Delete", "删除" }, IC_KEY },
};

static int confirm_id(void) { return clampi(g_ui.param, CF_CLEAR_BONDS, CF_FORGET_SSH); }

static void draw_confirm(void) {
    int id = confirm_id();
    ui_fx(46, 94);
    spin_icon(CONFIRMS[id].icon, 60, 35, 1, 700 + 700);        // this page stands still
    int asked = ui_text_wrap(tr(CONFIRMS[id].ask), 14, 94, 212, 2, AL_CENTER, C_TEXT, F_M);
    ui_text_wrap(tr(CONFIRMS[id].why), 18, 102 + asked, 204, 3, AL_CENTER, C_MUTED, F_S);
    if (s_cf.sent) {
        ui_text_mid(T("One moment...", "请稍候…"), 120, 230, 208, C_TEXT, F_L);
    } else {
        static int at;
        if (s_cf.fresh) at = s_cf.choice * 111;
        s_cf.fresh = false;
        for (int i = 0; i < 2; i++) {
            ui_box(12 + i * 111, 208, 105, 46, C_BG);
            ui_text_mid(i ? tr(CONFIRMS[id].yes) : T("Cancel", "取消"), 65 + i * 111, 231, 92, C_TEXT, F_M);
        }
        s_moving = at != s_cf.choice * 111;
        ui_select(14 + ui_glide(&at, s_cf.choice * 111), 210, 101, 42, s_cf.choice ? C_HOT : C_TEXT);
    }
    if (!s_cf.sent) ui_legend_tap(T("Pick", "选择"), T("OK", "确定"), T("Pick", "选择"));
    ui_legend_hold("", "");
}

static void draw(uint32_t now);

static void confirm_key(int kind, int btn) {
    if (s_cf.sent || kind != KB_ACT_TAP) return;
    if (btn != KB_BTN_OK) { s_cf.choice ^= 1; return; }
    if (!s_cf.choice) { ui_go_back(); return; }
    switch (confirm_id()) {
    case CF_CLEAR_BONDS:
        app_keybox_post_request(KB_REQ_FORGET_BONDS);
        ui_go_back();
        return;
    case CF_FORGET_WIFI:
        store_forget_wifi();
        ui_go_back();
        toast(T("Saved Wi-Fi erased", "已忘记 Wi-Fi"), false);
        return;
    case CF_FORGET_SSH:
        ssh_key_forget();
        (void)link_tell_key();
        ui_go_back();
        toast(T("SSH key deleted", "SSH 密钥已删除"), false);
        return;
    case CF_BOOT_STOCK:    app_keybox_post_request(KB_REQ_BOOT_STOCK); break;
    case CF_REBOOT_DEVICE: app_keybox_post_request(KB_REQ_REBOOT); break;
    case CF_DEEP_SLEEP:    app_keybox_post_request(KB_REQ_DEEP_SLEEP); break;
    default: break;
    }
    s_cf.sent = true;
    draw(clock_ms());
}

// ---------- page plumbing ----------

static const char *page_title(void) {
    static char score[32];
    switch (s_page) {
        case PG_TIMERS:        return s_tmr.alarm ? T("Timer", "计时器") : s_tmr.countdown ? T("Timer", "倒计时") : T("Laps", "秒表");
        case PG_BRIGHT_SLIDER: return T("Light", "屏幕亮度");
        case PG_TIMEZONE:      return T("Time zone", "时区");
        case PG_SCOREBOARD:    return T("Score", "记分牌");
        case PG_KEY_GEN:       return s_gen.mode >= GEN_DICE ? T("Luck", "骰子和硬币") : T("Generator", "随机生成");
        case PG_SNAKE:         snprintf(score, sizeof(score), T("Score %d", "得分 %d"), s_sn.score); return score;
        case PG_FLAPPY:        snprintf(score, sizeof(score), T("Score %d", "得分 %d"), s_fl.score); return score;
        case PG_SYNTH:         return T("Synth", "电子琴");
        case PG_MORSE_VIEW:    return T("Morse", "摩尔斯电码");
        case PG_MIC_VIEW:      return T("Spectrum", "声音频谱");
        case PG_INFO_CARD:     return help_card_title(g_ui.param);
        case PG_PHONE_SETUP:   return T("By phone", "用手机设置");
        case PG_CONFIRM:       return T("Sure?", "请确认");
        default:               return "KeyBox";
    }
}

static void draw(uint32_t now) {
    s_moving = false;
    if (!(s_page == PG_TORCH ? ui_begin_bare() : ui_begin(ui_caps(page_title())))) { s_draw_now = true; return; }
    switch (s_page) {
        case PG_TIMERS:        draw_timer(now); break;
        case PG_BRIGHT_SLIDER: draw_bright(); break;
        case PG_TIMEZONE:      draw_zone(now); break;
        case PG_SCOREBOARD:    draw_score(now); break;
        case PG_KEY_GEN:       draw_gen(now); break;
        case PG_SNAKE:         draw_snake(now); break;
        case PG_FLAPPY:        draw_sky(); break;
        case PG_TORCH:         draw_torch(now); break;
        case PG_SYNTH:         draw_synth(now); break;
        case PG_MORSE_VIEW:    draw_morse(now); break;
        case PG_MIC_VIEW:      draw_mic(); break;
        case PG_INFO_CARD:     draw_info(); break;
        case PG_PHONE_SETUP:   draw_phone(); break;
        case PG_CONFIRM:       draw_confirm(); break;
        default: break;
    }
    ui_end();
    s_draw_ms = now;
    s_draw_now = false;
}

bool lab_live_owns(int page) {
    return (page >= PG_TIMERS && page <= PG_MIC_VIEW) || (page >= PG_INFO_CARD && page <= PG_PHONE_SETUP);
}

bool lab_live_keeps_screen_on(void) {
    switch (s_page) {
        case PG_TORCH:       return s_to.lit;
        case PG_TIMERS:      return s_tmr.running;
        case PG_MIC_VIEW:    return !s_mi.frozen;
        case PG_MORSE_VIEW:  return s_mo.playing;
        case PG_SNAKE:       return s_sn.running;
        case PG_FLAPPY:      return s_fl.state == 1 && !s_fl.paused;
        case PG_PHONE_SETUP: return true;
        default:             return false;
    }
}

void lab_live_enter(int page, int param) {
    uint32_t now = clock_ms();
    s_page = page;
    switch (page) {
    case PG_KEY_GEN:
        s_gen.mode = clampi(param, 0, GEN_MODES - 1);
        gen_roll();
        break;
    case PG_SNAKE:      snake_setup(); break;
    case PG_FLAPPY:     sky_setup(false, now); break;
    case PG_MORSE_VIEW: s_mo.playing = false; morse_plan(); break;
    case PG_INFO_CARD:  s_info_top = 0; break;
    case PG_CONFIRM:    memset(&s_cf, 0, sizeof(s_cf)); s_cf.fresh = true; break;
    case PG_TORCH:
        s_to.mode = TORCH_FULL;
        s_to.lit = true;
        s_to.label_until = now + 2500u;
        torch_light();
        break;
    case PG_MIC_VIEW:
        memset(s_mi.val, 0, sizeof(s_mi.val));
        memset(s_mi.peak, 0, sizeof(s_mi.peak));
        s_mi.frozen = false;
        audio_kit_mic_open();
        break;
    case PG_PHONE_SETUP:
        if (app_keybox_hotspot_state() != KB_HOTSPOT_ON) app_keybox_post_request(KB_REQ_AP_WIZARD);
        break;
    default:
        break;
    }
    draw(now);
}

void lab_live_leave(void) {
    int page = s_page;
    s_page = 0;
    if (page == PG_MIC_VIEW) audio_kit_mic_close();
    else if (page == PG_MORSE_VIEW) morse_stop();
    else if (page == PG_TORCH) bsp_display_backlight((uint8_t)store_brightness());
    else if (page == PG_KEY_GEN) memset(s_gen.text, 0, sizeof(s_gen.text));
    else if (page == PG_PHONE_SETUP) {
        ui_qr_hide();
        if (app_keybox_hotspot_state() != KB_HOTSPOT_OFF) app_keybox_post_request(KB_REQ_TO_BLE);
    }
}

void lab_live_key(int kind, int btn) {
    uint32_t now = clock_ms();
    switch (s_page) {
        case PG_TIMERS:        timer_key(kind, btn, now); break;
        case PG_BRIGHT_SLIDER: bright_key(kind, btn); break;
        case PG_TIMEZONE:      zone_key(kind, btn); break;
        case PG_SCOREBOARD:    score_key(kind, btn, now); break;
        case PG_KEY_GEN:       gen_key(kind, btn); break;
        case PG_SNAKE:         snake_key(kind, btn, now); break;
        case PG_FLAPPY:        sky_key(kind, btn, now); break;
        case PG_TORCH:         torch_key(kind, btn, now); break;
        case PG_SYNTH:         synth_key(kind, btn); break;
        case PG_MORSE_VIEW:    morse_key(kind, btn, now); break;
        case PG_MIC_VIEW:      mic_key(kind, btn); break;
        case PG_INFO_CARD:     info_key(kind, btn); break;
        case PG_CONFIRM:       confirm_key(kind, btn); break;
        default: break;
    }
    s_draw_now = true;
}

void lab_live_tick(uint32_t now) {
    if (!s_page) return;
    if (s_page == PG_SNAKE) snake_tick(now);
    else if (s_page == PG_FLAPPY) sky_tick(now);
    else if (s_page == PG_MIC_VIEW) mic_tick(now);
    bool still = s_page == PG_INFO_CARD || s_page == PG_PHONE_SETUP || s_page == PG_CONFIRM || s_page == PG_TIMEZONE || s_page == PG_KEY_GEN;
    uint32_t every = ui_is_dimmed() ? 1000u : s_page == PG_MORSE_VIEW ? 20u : still && !s_moving && !ui_moving() ? 250u : 40u;
    if (s_draw_now || now - s_draw_ms >= every) draw(now);
}
