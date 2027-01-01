// Runs the real badge UI on the Mac: no radio, no storage, sample data, a clock the script controls.
// Reads commands on stdin and writes one PPM per `shot`. See run.py.
#include "../../main/ui/ui_kit.c"

#include "ui_live_api.h"
#include "kb_input.h"
#include "store.h"
#include "net_tools.h"
#include "audio_kit.h"
#include "sonar.h"
#include "app_kb.h"
#include "mac_link.h"
#include "hid_defs.h"
#include "senses.h"
#include "ssh_key.h"
#include "crypto_hash.h"
#include <math.h>
#include <stdlib.h>
#include <sys/time.h>

#ifndef EPOCH
#define EPOCH 1798700000LL          // a fixed date, so every run draws the same clock
#endif

static int64_t s_us = 5000000;
static int s_lang_v, s_bright = 88, s_vol = 75, s_sleep_s, s_tz = 0, s_route_v, s_backlight;
static int s_link, s_radio = KB_RADIO_BT, s_joined, s_long, s_empty, s_hot, s_soc = 93, s_web, s_requests, s_problems;
static char s_out[512] = ".";
static int s_alarm;
static net_result_t s_res;
static uint32_t s_res_seq;
static int s_job, s_last_request, s_alerts;
static radio_trouble_t s_trouble;
static uint16_t s_fb[SCREEN_W * SCREEN_H];

int64_t esp_timer_get_time(void) { return s_us; }
uint32_t esp_random(void) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
time_t time(time_t *t) { time_t v = (time_t)(EPOCH + s_us / 1000000); if (t) *t = v; return v; }
int gettimeofday(struct timeval *tv, void *tz) { (void)tz; tv->tv_sec = time(NULL); tv->tv_usec = (int)(s_us % 1000000); return 0; }
bool bsp_lvgl_lock(int ms) { (void)ms; return true; }
void bsp_lvgl_unlock(void) {}
void bsp_display_backlight(uint8_t p) { s_backlight = p; }
int bsp_battery_soc(void) { return s_soc; }
int bsp_battery_mv(void) { return 4012; }

// ---------- storage ----------
int store_lang(void) { return s_lang_v; }            void store_set_lang(int v) { s_lang_v = v; }
int store_brightness(void) { return s_bright; }      void store_set_brightness(int v) { s_bright = v; }
int store_volume(void) { return s_vol; }             void store_set_volume(int v) { s_vol = v; }
int store_sleep_sec(void) { return s_sleep_s; }      void store_set_sleep_sec(int v) { s_sleep_s = v; }
int store_tz_min(void) { return s_tz; }              void store_set_tz_min(int v) { s_tz = v; }
int store_route(void) { return s_route_v; }          void store_set_route(int v) { s_route_v = v; }
void store_btname(char *o, size_t n) { snprintf(o, n, "KeyBox"); }
void store_wifi_ssid(char *o, size_t n) { snprintf(o, n, "%s", s_empty ? "" : (s_long ? "Grandmother's Cottage Guest 5GHz" : "Home")); }
int store_wifi_pass(char *o, size_t n) { snprintf(o, n, "x"); return 1; }
void store_forget_wifi(void) {}
void store_bridge(char *u, size_t un, char *t, size_t tn) { snprintf(u, un, "%s", s_empty ? "" : "http://10.0.0.2"); snprintf(t, tn, "x"); }

static const char *const NAMES[] = { "GitHub", "Google", "Amazon", "招商银行", "Dropbox", "Steam", "Work VPN" };
static const char *const LONGS[] = { "Amazon Web Services production root 01", "中国工商银行个人网上银行登录", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" };
static const char *name_at(int i) { return s_long ? LONGS[i % 3] : NAMES[i % 7]; }
static bool has(int i, int n) { return !s_empty && i >= 0 && i < n; }

int store_totp_read(int i, kb_totp_rec_t *o) {
    memset(o, 0, sizeof(*o));
    if (!has(i, 7)) return 0;
    snprintf(o->label, sizeof(o->label), "%s", name_at(i));
    strcpy(o->b32, "JBSWY3DPEHPK3PXP");
    o->period = 30; o->digits = s_long ? 8 : 6;
    return 1;
}
int store_vault_read(int i, kb_cred_rec_t *o) {
    memset(o, 0, sizeof(*o));
    if (!has(i, 5)) return 0;
    snprintf(o->label, sizeof(o->label), "%s", name_at(i));
    snprintf(o->user, sizeof(o->user), "%s", s_long ? "a.very.long.address.for.testing+keybox@subdomain.example-company.co.uk" : "sam@example.com");
    snprintf(o->pass, sizeof(o->pass), "%s", s_long ? "correct-horse-battery-staple-WWWWWWWWWWWWWWWWWWWWWWWWWWWW-0123456789-end" : "Blue-Kite-42!");
    o->flags = 1;
    return 1;
}
int store_macro_read(int i, kb_macro_rec_t *o) {
    static const char *const n[] = { "Spotlight", "Lock Screen", "App Switcher", "Emoji Panel", "Mission Ctrl", "Desktop Reveal",
                                     "Area Capture", "Copy", "Paste", "Play / Pause", "Mute Toggle", "Next Track" };
    memset(o, 0, sizeof(*o));
    if (!has(i, 12)) return 0;
    snprintf(o->label, sizeof(o->label), "%s", s_long ? name_at(i) : n[i]);
    static const char *const spec[] = { "cmd+space", "ctrl+cmd+q", "cmd+tab", "ctrl+cmd+space", "ctrl+up", "ctrl+down", "shift+cmd+4", "cmd+c", "cmd+v", "c:play", "c:mute", "c:next" };
    strcpy(o->spec, spec[i]);
    return 1;
}
int store_skey_read(int i, kb_skey_rec_t *o) {
    static const char *const n[] = { "Desk lamp", "Garage door", "客厅灯" };
    memset(o, 0, sizeof(*o));
    if (!has(i, 3)) return 0;
    snprintf(o->label, sizeof(o->label), "%s", s_long ? name_at(i) : n[i]);
    strcpy(o->url, "http://10.0.0.9/toggle");
    o->method = i & 1;
    return 1;
}
int store_wol_read(int i, char *l, size_t n, uint8_t m[6]) {
    if (!has(i, 2)) return 0;
    snprintf(l, n, "%s", s_long ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWW" : (i ? "NAS" : "Gaming PC"));
    memset(m, 0xAB, 6);
    return 1;
}

static int s_say_on = 1;
int store_say(void) { return s_say_on; }             void store_set_say(int v) { s_say_on = v; }
int store_alarm(void) { return s_alarm; }             void store_set_alarm(int v) { printf("  alarm saved %02d:%02d repeat=%d on=%d\n", (v & 2047) / 60, (v & 2047) % 60, v >> 11 & 3, v >> 13 & 1); s_alarm = v; }
static int s_covered, s_home_v;
int store_home(void) { return s_home_v; }             void store_set_home(int v) { printf("  home %x\n", v); s_home_v = v; }
int store_money_hidden(void) { return s_covered; }  void store_set_money_hidden(int v) { s_covered = v; }
int store_alerts(void) { return s_alerts; }          void store_set_alerts(int v) { s_alerts = v; }
static char s_pass_name[44] = "Sam Lee";
void store_pass(char *n, size_t nc, char *l, size_t lc, char *k, size_t kc) {
    bool on = !s_empty && s_pass_name[0];
    snprintf(n, nc, "%s", !on ? "" : s_long ? "Alexandra Montgomery-Whitfield" : s_pass_name);
    snprintf(l, lc, "%s", !on ? "" : s_long ? "Principal engineer, infrastructure and developer tools" : s_lang_v ? "做点东西" : "Builds things");
    snprintf(k, kc, "%s", on ? "https://example.com/sam" : "");
}

// ---------- the Mac ----------
static int s_mac = LINK_WIFI, s_scene, s_talk_on, s_talk_end;
static uint32_t s_alert_n, s_detail_n, s_said_n;
static link_alert_t s_sim_alert;
static link_said_t s_sim_said;
static uint32_t ep(int min) { return (uint32_t)(time(NULL) + min * 60); }
int link_kind(void) { return s_mac; }
bool link_paired(void) { return !s_empty; }
int link_agents(link_agent_t o[LINK_MAX_AGENTS], int c[AGENT_STATES]) {
    static const char *const n[2][5] = { { "web-shop", "api-tests", "docs", "Fix the login page", "release-notes" }, { "网店改版", "api-tests", "写文档", "修好登录页面", "发布说明" } };
    static const uint8_t st[5][5] = { { 1, 1, 1, 3, 4 }, { 0, 1, 1, 3, 4 }, { 2, 2, 4, 4, 4 }, { 3, 3, 4, 4, 4 }, { 4, 4, 4, 4, 4 } };
    static const int ago[5] = { 12, 4, 31, 9, 95 };
    static const uint8_t busy[3][8] = { { 5, 7, 3, 8, 9, 6, 2, 5 }, { 0, 3, 5, 0, 2, 4, 6, 1 }, { 0, 0, 2, 0, 0, 3, 0, 0 } };
    memset(c, 0, sizeof(int) * AGENT_STATES);
    if (s_mac == LINK_NONE || s_empty) return 0;
    for (int i = 0; i < 5; i++) {
        memset(&o[i], 0, sizeof(o[i]));
        snprintf(o[i].id, sizeof(o[i].id), "agent%03d", i);
        snprintf(o[i].name, sizeof(o[i].name), "%s", s_long ? LONGS[i % 3] : n[s_lang_v][i]);
        o[i].state = st[s_scene][i];
        o[i].at = o[i].state == AGENT_LIMIT ? ep(118) : ep(-ago[i]);
        o[i].codex = i == 1 || i == 3;
        o[i].busy = o[i].state == AGENT_WORK ? busy[i][s_us / 1000000 % 8] : 0;
        c[o[i].state]++;
    }
    return 5;
}
bool link_today(link_today_t *o) {
    memset(o, 0, sizeof(*o));
    if (s_mac == LINK_NONE) return false;
    if (s_empty) return true;
    o->calendar = o->weather = true;
    o->count = 2;
    o->event[0] = (link_event_t){ ep(18), ep(48), "Design review", "Room 4" };
    o->event[1] = (link_event_t){ ep(130), ep(190), "Dentist", "" };
    if (s_lang_v) { strcpy(o->event[0].name, "设计评审"); strcpy(o->event[0].where, "4 号会议室"); strcpy(o->event[1].name, "看牙医"); }
    if (s_long) for (int i = 0; i < 2; i++) snprintf(o->event[i].name, sizeof(o->event[i].name), "%s", LONGS[i]);
    o->temp = 12; o->low = 8; o->high = 15; o->code = 61; o->rain = ep(75);
    o->placed = !s_long; o->lat = 51; o->lon = 0;
    return true;
}
uint32_t link_alert(link_alert_t *o) { if (o) *o = s_sim_alert; return s_alert_n; }
// 1 words, 2 options, 3 yes or no, 4 the same but too long for the screen, 5 long options, 6 a question that fills the screen
static int s_offer, s_then, s_spoken;           // s_then: what it asks after an answer
static void sim_offer(link_detail_t *o) {
    static const char *const zh[] = { "跳转到新页面", "直接下线", "先跳转三个月，再下线" }, *const en[] = { "Lead to the new page", "Go away", "Lead there for three months, then go away" };
    if (!s_offer) return;
    o->n = 40 + s_offer;
    o->reply = s_offer == 1 ? REPLY_SAY : s_offer == 3 || s_offer == 4 ? REPLY_MAY : REPLY_PICK;
    if (s_offer == 1) return;
    o->ask[0] = 0;
    if (o->reply == REPLY_MAY) {
        strcpy(o->ask, s_lang_v ? "把改好的结账页面发布到测试站" : "Put the new checkout on the test site");
        strcpy(o->text, "npm run build -- --mode staging && rsync -av --delete dist/ deploy@staging.example.com:/var/www/shop/");
        if (s_offer == 4) while (strlen(o->text) < 560) strcat(o->text, " && echo one-more-step");
        return;
    }
    strcpy(o->text, s_lang_v ? "旧的结账链接怎么办？" : "What about the old checkout links?");
    if (s_offer == 6) for (int i = 0; i < 8; i++) strcat(o->text, s_lang_v ? "老邮件里还有这些链接，搜索引擎也收录了。" : " Old mails still have them, and so do search engines.");
    o->options = s_offer == 5 ? 4 : 3;
    for (int i = 0; i < o->options; i++) snprintf(o->option[i], sizeof(o->option[i]), "%s", s_offer == 5 ? (i == 1 ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" : "重新检查一遍然后写一份很长的报告给大家") : (s_lang_v ? zh : en)[i]);
}
uint32_t link_details(void) { return s_detail_n; }
static char s_detail_of[10];
bool link_detail(const char *id, link_detail_t *o) {
    int c[AGENT_STATES];
    link_agent_t a[LINK_MAX_AGENTS];
    link_agents(a, c);
    static const char *const step[] = { "run", "edit", "help" }, *const on[2][3] = { { "Run the tests of the checkout", "cart_test.py", "Compare both price lists" }, { "跑一遍结账的测试", "cart_test.py", "核对两份价目表" } };
    int at = 0;
    while (at < 5 && strcmp(a[at].id, id) != 0) at++;
    if (at == 5 || strcmp(s_detail_of, id) != 0) return false;
    memset(o, 0, sizeof(*o));
    o->who = a[at];
    snprintf(o->folder, sizeof(o->folder), "%s", s_long ? "a-very-long-folder-name-for-a-proj" : "web-shop");
    if (o->who.state == AGENT_WORK) {
        strcpy(o->step, step[at % 3]);
        snprintf(o->on, sizeof(o->on), "%s", s_long ? LONGS[at % 3] : on[s_lang_v][at % 3]);
        o->steps = s_long ? 1234 : 14 + at;
    }
    o->can_read = true;
    o->can_show = at != 2;
    o->can_stop = at == 2 && o->who.state == AGENT_WORK;
    strcpy(o->ask, s_lang_v ? "把结账页面改成一步完成，手机上也要好用。" : "Make the checkout a single step, and make it work on phones.");
    strcpy(o->text, s_lang_v ? "结账现在只有一步了，手机和电脑都试过。购物车为空时会显示提示。还剩一件事要你决定：旧的结账链接要跳转到新页面，还是直接下线？跳转更稳妥，老邮件里的链接不会失效。"
                             : "Checkout is one step now, tried on a phone and a laptop. An empty cart shows a hint. One thing is yours to decide: should the old checkout links lead to the new page, or go away? Leading them on is safer, links in old emails keep working.");
    sim_offer(o);
    return true;
}
static link_eye_t s_eye_at;
static uint8_t s_eye_px[60][15];
uint32_t link_eye(link_eye_t *o) { if (o) *o = s_eye_at; return s_eye_at.picture; }
bool link_eye_row(int y, uint8_t row[15]) { if (y < 0 || y >= s_eye_at.h) return false; memcpy(row, s_eye_px[y], 15); return true; }
void link_eye_forget(void) { memset(&s_eye_at, 0, sizeof(s_eye_at)); }
// A made-up Mac screen: menu bar, a window with lines of text and a button, the Dock. `kind` moves the window.
static void sim_eye(int kind, int x, int y) {
    s_eye_at.x = x;
    s_eye_at.y = y;
    if (kind < 0) return;
    static uint32_t n;
    int wx = 10 + kind * 9, wy = 8 + kind * 3, ww = 58, wh = 34;
    s_eye_at.w = 96; s_eye_at.h = 54; s_eye_at.picture = ++n;
    memset(s_eye_px, 0, sizeof(s_eye_px));
    for (int j = 0; j < 54; j++) for (int i = 0; i < 96; i++) {
        bool on = (i + j) % 4 == 0 && j % 2 == 0;
        if (j < 3) on = i % 9 < 6;
        if (j >= 47 && i > 22 && i < 74) on = i % 6 != 0 && j < 52;
        if (i >= wx && i < wx + ww && j >= wy && j < wy + wh) {
            int u = i - wx, v = j - wy;
            on = true;
            if (v == 2 && u < 8 && u % 3 == 1) on = false;
            if (v > 6 && v % 4 == 0 && u > 4 && u < 20 + (v * 7 + kind * 5) % 34 && u % 7) on = false;
            if (v > 25 && v < 31 && u > 40 && u < 54) on = false;
        }
        if (on) s_eye_px[j][i / 8] |= (uint8_t)(0x80 >> (i & 7));
    }
}
uint32_t link_said(link_said_t *o) { if (o) *o = s_sim_said; return s_said_n; }
static int s_old_hub;
bool link_can_act(void) { return !s_old_hub; }
bool link_ask_detail(const char *id, bool peek) {
    printf("  link get %s%s\n", id, peek ? ", a look" : "");
    snprintf(s_detail_of, sizeof(s_detail_of), "%s", id);
    s_detail_n++;
    return true;
}
void link_detail_done(void) {}
bool link_talk_start(int to, int n, bool say) { printf("  link talk to=%d n=%d%s\n", to, n, say ? " aloud" : ""); s_talk_on = 1 + to; return s_mac != LINK_NONE; }
bool link_talk_stop(bool drop) { printf("  link talk stop drop=%d\n", drop); if (drop) s_talk_on = 0; else s_talk_end = 1; return s_mac != LINK_NONE; }
void link_voice_stop(void) { if (audio_kit_saying()) printf("  link hush\n"); audio_kit_say_stop(); }
static int s_replies;
static bool s_too_late;
uint32_t link_did(bool *ok) { if (ok) *ok = true; return 0; }
uint32_t link_replied(bool *ok) { if (ok) *ok = !s_too_late; return (uint32_t)s_replies; }
bool link_reply_spoken(int n) { printf("  reply %d as spoken\n", n); s_spoken = 1; return s_mac != LINK_NONE; }
bool link_reply_words(int n, const char *words) { printf("  reply %d: \"%s\"\n", n, words); if (!s_too_late) { s_offer = 0; s_detail_n++; } s_replies++; return s_mac != LINK_NONE; }
bool link_act(const char *id, int act) { printf("  act %d on %s\n", act, id); s_replies++; return s_mac != LINK_NONE; }
bool link_reply(int n, int choice) {
    printf("  reply %d: %d\n", n, choice);
    if (!s_too_late) { s_offer = s_then; s_detail_n++; }
    s_replies++;
    return s_mac != LINK_NONE;
}
bool link_can_type(void) { return true; }
static int s_ai;
void assistant_tick(uint32_t now) { (void)now; }
bool link_can_ask(void) { return s_ai; }
bool link_may(int n, bool ok, bool shown) { printf("  may %d %s%s\n", n, ok ? "yes" : "no", shown ? "" : ", too long to show"); return true; }
static uint32_t s_tool_at, s_clip_n, s_stats_n;
static int s_speeding, s_clip, s_mute;          // s_clip: 0 text, 1 empty, 2 long, 3 hidden, 4 failed; s_mute: an old hub
bool link_tool(const char *a) {
    printf("  tool %s\n", a);
    if (s_mac == LINK_NONE) return false;
    if (s_mute) return true;
    if (strcmp(a, "speed") == 0) { s_speeding = 1; s_tool_at = (uint32_t)(s_us / 1000); }
    else if (strcmp(a, "stop") == 0) s_speeding = 0;
    else if (strcmp(a, "clip") == 0) s_clip_n++;
    else s_stats_n++;
    return true;
}
uint32_t link_speed(link_speed_t *o) {
    static uint32_t n, last;
    uint32_t t = (uint32_t)(s_us / 1000) - s_tool_at, step = t / 400;
    if (s_speeding && step != last) { last = step; n++; }
    if (o && s_speeding) {
        float f = 1.0f - 1.0f / (1.0f + (float)t / 900.0f), k = s_long ? 28.4f : 1.0f;
        *o = (link_speed_t){ SPEED_RUN, 384.0f * f * k, 61.0f * f * k, 0, 0 };
        if (t >= 10000) { *o = s_empty ? (link_speed_t){ .state = SPEED_FAIL } : (link_speed_t){ SPEED_DONE, 352.2f * k, 58.6f * k, 12, s_long ? 11840 : 512 }; s_speeding = 0; }
    }
    return n;
}
uint32_t link_clip(link_clip_t *o) {
    static const char *const err[] = { "", "empty", "long", "hidden", "failed" };
    if (o) {
        memset(o, 0, sizeof(*o));
        o->ok = !s_clip;
        strcpy(o->err, err[s_clip]);
        if (o->ok) { strcpy(o->text, "https://example.com/tickets/42"); if (s_long) for (int i = 0; i < 10; i++) strcat(o->text, "?a-rather-long-part-of-a-link"); }
    }
    return s_clip_n;
}
void link_clip_forget(void) {}
uint32_t link_stats(link_stats_t *o) {
    if (o) {
        *o = (link_stats_t){ 34 + (int)(fx_hash((uint32_t)(s_us / 3000000)) % 40u) - 14, 67, 211, 3, { { "Xcode", 12.4f }, { "Google Chrome", 8.1f }, { "WindowServer", 3.7f } } };
        if (s_long) { o->cpu = 100; o->mem = 97; o->disk = 11840; strcpy(o->top[0].name, "Adobe Premiere Pro 2027 Beta x"); o->top[0].cpu = 100.0f; }
    }
    return s_stats_n;
}
static int s_market = MARKET_OK, s_market_tab, s_market_late;
static uint32_t s_market_n, s_market_key, s_market_at;
static const struct { const char *en, *zh, *note, *price; int change; } SIM_HELD[] = {
    { "Vanguard S&P 500 (Acc)", "Vanguard S&P 500 (Acc)", "24.5", "£96.42", 1240 }, { "NVIDIA", "NVIDIA", "3.2", "$903.10", 419 }, { "Tesla", "Tesla", "4", "$248.50", -312 },
};
static const struct { const char *en, *zh, *price; int change; } SIM_WATCH[] = {
    { "Gold", "黄金", "2,641.30", 81 }, { "US 100", "纳指 100", "20,784.40", 42 }, { "US 500", "标普 500", "5,842.16", 31 }, { "Oil", "原油", "78.20", -164 }, { "EUR/USD", "欧元/美元", "1.0824", 20 }, { "Bitcoin", "比特币", "67,420.00", 193 },
};
static int sim_curve(int seed, int i, int n, int up) {
    int v = 50 + fx_sin(i * 9000 / n + seed * 700) * 14 / 4096 + fx_sin(i * 31000 / n + seed * 1900) * 7 / 4096 + (int)(fx_hash((uint32_t)(seed * 131 + i)) % 7u) + (up ? i * 30 / n : -i * 30 / n);
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
void link_market_open(void) { s_market_at = 0; }
void link_market_close(void) { s_market_at = 0; }
bool link_market_ask(int tab, uint32_t key) {
    if (s_mac == LINK_NONE) return false;
    if (s_mute) return true;
    if (!s_market_at || tab != s_market_tab) s_market_at = (uint32_t)(s_us / 1000) + 1u;
    s_market_tab = tab;
    s_market_key = key;
    s_market_n++;
    return true;
}
uint32_t link_market(link_market_t *o) {
    memset(o, 0, sizeof(*o));
    if (!s_market_at || (uint32_t)(s_us / 1000) < s_market_at + (uint32_t)s_market_late) return 0;
    o->tab = s_market_tab;
    o->state = s_market;
    if (o->tab && (s_market == MARKET_NO_KEY || s_market == MARKET_REFUSED)) o->state = MARKET_OK;
    if (!o->tab && s_market == MARKET_EMPTY) o->state = MARKET_OK;
    o->has = o->state == MARKET_OK || o->state == MARKET_OLD;
    if (o->state == MARKET_OLD) strcpy(o->at, "14:32");
    o->count = !o->has || (s_empty && !o->tab) ? 0 : s_long ? 12 : o->tab ? 6 : 3;
    strcpy(o->sum, s_long ? "PLN 1,204,480.55" : s_empty ? "£0.00" : "£4,213.86");
    strcpy(o->gain, s_long ? "-PLN 104,312.40" : s_empty ? "£0.00" : "+£312.40");
    o->change = s_long ? -12345 : s_empty ? 0 : 801;
    return s_market_n + 1000u * (uint32_t)(o->tab + 1);
}
bool link_quote(int i, link_quote_t *o) {
    link_market_t m;
    link_market(&m);
    if (i < 0 || i >= m.count) return false;
    memset(o, 0, sizeof(*o));
    o->key = (uint32_t)(100 * (m.tab + 1) + i);
    if (m.tab) {
        int k = i % 6;
        strcpy(o->name, s_lang_v ? SIM_WATCH[k].zh : SIM_WATCH[k].en);
        strcpy(o->price, SIM_WATCH[k].price);
        o->change = SIM_WATCH[k].change;
        o->points = MARKET_SPARK;
        for (int j = 0; j < MARKET_SPARK; j++) o->spark[j] = (uint8_t)sim_curve(k, j, MARKET_SPARK, o->change > 0);
        o->closed = k == 3;
        if (k < 4) strcpy(o->note, "late");
    } else {
        int k = i % 3;
        strcpy(o->name, SIM_HELD[k].en);
        strcpy(o->note, SIM_HELD[k].note);
        strcpy(o->price, SIM_HELD[k].price);
        o->change = SIM_HELD[k].change;
    }
    if (s_long) {
        strcpy(o->name, i % 2 ? "iShares Core MSCI Emerging Markets IMI (Acc)" : "字节跳动科技全球股票指数基金");
        strcpy(o->price, i % 2 ? "HUF 1,234,567.89" : "1,234,567.89p");
        if (!m.tab) strcpy(o->note, "12,345.6789");
        o->change = i % 2 ? 123456 : -9999;
    }
    if (i == 1) { o->moved = 1; o->moved_ms = (uint32_t)(s_us / 1000) / 2000 * 2000; }
    return true;
}
int link_quote_row(uint32_t key) {
    link_market_t m;
    link_market(&m);
    int i = (int)key - 100 * (m.tab + 1);
    return i >= 0 && i < m.count ? i : -1;
}
bool link_quote1(link_quote1_t *o) {
    link_quote_t q;
    if (!s_market_key || !link_quote(link_quote_row(s_market_key), &q)) return false;
    memset(o, 0, sizeof(*o));
    o->key = q.key;
    strcpy(o->name, q.name);
    strcpy(o->price, q.price);
    strcpy(o->gain, s_long ? "-PLN 104,312.40" : q.change < 0 ? "-£38.16" : "+£38.16");
    static const char *const FACT[3][3] = { { "24.5", "£2,362.29", "£85.78" }, { "2,618.40", "2,656.90", "2,620.10" }, { "12,345.6789", "PLN 1,104,312.40", "HUF 1,234,567.89" } };
    for (int i = 0; i < 3; i++) strcpy(o->fact[i], FACT[s_long ? 2 : s_market_tab][i]);
    o->change = q.change;
    o->closed = q.closed;
    o->mark = q.change > 1000 ? -1 : 42;
    if (!s_market_tab && q.key == 101) return true;               // nothing has moved yet
    o->points = MARKET_LINE;
    for (int j = 0; j < MARKET_LINE; j++) o->line[j] = (uint8_t)sim_curve((int)q.key, j, MARKET_LINE, q.change > 0);
    strcpy(o->from, "08:00");
    strcpy(o->to, "16:24");
    return true;
}
bool link_mac_action(const char *a) { printf("  mac %s\n", a); return s_mac != LINK_NONE; }
static void sim_alert(int st, int secs) {
    static const char *const en[] = { "Should the old checkout links lead to the new page, or go away?", "", "", "Checkout is one step now. All 42 tests pass." };
    static const char *const zh[] = { "旧的结账链接要跳转到新页面，还是直接下线？", "", "", "结账现在只有一步了，42 个测试都通过。" };
    int c[AGENT_STATES];
    link_agent_t a[LINK_MAX_AGENTS];
    link_agents(a, c);
    s_sim_alert.who = a[0];
    s_sim_alert.who.state = (uint8_t)st;
    if (st == AGENT_LIMIT) s_sim_alert.who.at = ep(118);
    s_sim_alert.secs = (uint32_t)secs;
    s_sim_alert.note = false;
    snprintf(s_sim_alert.text, sizeof(s_sim_alert.text), "%s", s_lang_v ? zh[st] : en[st]);
    s_alert_n++;
}
static void sim_said(const char *how) {
    static const char *const bad[] = { "silence", "model", "failed", "link", "key", "credit", "busy", "net", "gone" };
    s_sim_said.ok = true;
    s_sim_said.page = -1;
    for (int i = 0; i < 9; i++) if (strcmp(how, bad[i]) == 0) s_sim_said.ok = false;
    snprintf(s_sim_said.how, sizeof(s_sim_said.how), "%s", how);
    strcpy(s_sim_said.text, s_lang_v ? "把登录页面的按钮改成黑色，然后跑一遍测试。" : "Make the button on the login page black, then run the tests.");
    if (strcmp(how, "check") == 0 || strcmp(how, "sent") == 0) strcpy(s_sim_said.text, s_lang_v ? "跳转到新页面，三个月以后再下线。" : "Lead them to the new page, and drop them in three months.");
    s_talk_on = 0;
    s_sim_said.steps = strcmp(how, "step") == 0 ? s_sim_said.steps + 1 : 0;
    s_said_n++;
}

// "ask HOW|text|command|page|param": a message of the assistant, "~" fills the longest that fits
static void sim_ask(char *given) {
    char *part[5] = { "", "", "", "-1", "0" };
    int n = 0;
    given[strcspn(given, "\n")] = 0;
    for (char *p = given; p && n < 5; n++) { part[n] = p; p = strchr(p, '|'); if (p) *p++ = 0; }
    sim_said(part[0]);
    snprintf(s_sim_said.text, sizeof(s_sim_said.text), "%s", part[1]);
    if (strcmp(part[0], "heard") == 0) snprintf(s_sim_said.heard, sizeof(s_sim_said.heard), "%s", part[1]);
    snprintf(s_sim_said.cmd, sizeof(s_sim_said.cmd), "%s", part[2]);
    if (part[2][0] == '~') { memset(s_sim_said.cmd, part[2][1], 230); s_sim_said.cmd[230] = 0; }
    s_sim_said.n = 1;
    s_sim_said.page = atoi(part[3]);
    s_sim_said.param = atoi(part[4]);
}

// ---------- SSH, the room, the badge itself ----------
static int s_has_ssh;
static link_sign_t s_sim_sign;
static uint32_t s_sign_n;
bool ssh_key_point(uint8_t o[SSH_POINT]) { if (o) for (int i = 0; i < SSH_POINT; i++) o[i] = (uint8_t)(i ? i * 37 + s_has_ssh * 101 : 4); return s_has_ssh > 0; }
bool ssh_key_make(const uint32_t noise[8]) { (void)noise; printf("  ssh key made\n"); s_has_ssh = 1; return true; }
void ssh_key_forget(void) { printf("  ssh key deleted\n"); s_has_ssh = 0; }
bool ssh_key_sign(const uint8_t h[32], uint8_t s[64]) { (void)h; memset(s, 1, 64); return true; }
uint32_t link_sign(link_sign_t *o) { if (o) *o = s_sim_sign; return s_sign_n; }
bool link_signed(int n, const uint8_t *s) { printf("  ssh %d %s\n", n, s ? "signed" : "refused"); return true; }
bool link_tell_key(void) { printf("  ssh key told\n"); return s_mac != LINK_NONE; }
bool link_tell_guard(const char *what) { printf("  guard %s\n", what); return s_mac != LINK_NONE; }
static void sim_sign(int kind, const char *name, const char *host, const char *by) {
    memset(&s_sim_sign, 0, sizeof(s_sim_sign));
    s_sim_sign.n = kind ? (int)s_sign_n + 1 : 0;
    s_sim_sign.ask.kind = kind;
    snprintf(s_sim_sign.ask.name, sizeof(s_sim_sign.ask.name), "%s", name);
    snprintf(s_sim_sign.host, sizeof(s_sim_sign.host), "%s", strcmp(host, "-") ? host : "");
    snprintf(s_sim_sign.by, sizeof(s_sim_sign.by), "%s", strcmp(by, "-") ? by : "");
    s_sign_n++;
}
static int s_watch, s_stir;                     // s_stir: how much moves in the room, 0..100
static uint32_t s_watch_at;
bool senses_watch_start(void) { s_watch = radio_wifi_connected(); s_watch_at = (uint32_t)(s_us / 1000); return s_watch; }
void senses_watch_pause(void) { s_watch = 0; }
void senses_watch_stop(void) { s_watch = 0; }
bool senses_watching(void) { return s_watch; }
void senses_room(senses_room_t *o) {
    uint32_t t = (uint32_t)(s_us / 1000) - s_watch_at;
    bool learns = t < 6000;
    *o = (senses_room_t){ learns, !learns && s_stir >= 50, learns ? 0 : s_stir + 8 + (int)(fx_hash(t / 200u) % 14u), t / 40u };
}
void senses_vitals(senses_vitals_t *o) {
    *o = (senses_vitals_t){ s_soc, s_empty ? -1 : 3700 + s_soc * 5, s_long ? 78 : 41, radio_wifi_connected() ? (s_long ? -78 : -52) : 0,
                            s_empty ? -1 : s_soc * 11, false, (uint32_t)(s_us / 1000000), 39u * 1024u };
}
int senses_battery(uint8_t o[BATT_SLOTS]) {
    if (s_empty) { o[0] = (uint8_t)s_soc; return 1; }
    for (int i = 0; i < BATT_SLOTS; i++) { int v = i < 130 ? 88 - i / 2 : i < 170 ? 23 + (i - 130) * 2 : 100 - (i - 170) * (100 - s_soc) / 118; o[i] = (uint8_t)(i > 60 && i < 84 ? BATT_GAP : v); }
    return BATT_SLOTS;
}
void senses_tick(uint32_t now) { (void)now; }
static sonar_t *s_sonar;
static int s_wall = 142, s_hand, s_chirps, s_since;         // cm and mm, 0 = none; below 0 the chirp itself is not heard
void audio_kit_sonar_start(sonar_t *s) { s_sonar = s; }
void audio_kit_sonar_tone(int hz) { (void)hz; }
static void sim_sonar(int ms) {
    static const int things[][2] = { {0, 0}, {300, 20}, {640, 30}, {920, 16}, {2050, 12} };     // mm, and percent of a wall there
    static int32_t x[SONAR_CHUNK * SONAR_FAR];
    if (!s_sonar) return;
    int n = SONAR_CHUNK * s_sonar->chunks;
    for (s_since += ms; s_since >= s_sonar->chunks * 5; s_since -= s_sonar->chunks * 5) {
        memset(x, 0, sizeof(x));
        for (int k = 0; k <= 6 && s_wall >= 0; k++) {
            int mm = k < 5 ? things[k][0] : k == 5 ? s_wall * 10 : s_hand, loud = k < 5 ? things[k][1] : k == 5 ? 100 : 40;
            if (k && !mm) continue;
            for (int i = 0; i < SONAR_CHIRP; i++) x[(1100 + (k ? mm - 12 : 0) * 2 * 48 / 343 + i) % n] += k ? s_sonar->wave[i] * loud / 100 * 9 / 2 / mm : s_sonar->wave[i] / 2;
        }
        for (int i = 0; i < n; i += SONAR_CHUNK) {
            int16_t pcm[SONAR_CHUNK];
            for (int j = 0; j < SONAR_CHUNK; j++) pcm[j] = (int16_t)(x[i + j] + (int)(fx_hash((uint32_t)(++s_chirps)) % 9u) - 4);
            sonar_hear(s_sonar, pcm);
        }
    }
}
bool audio_kit_sonar_stop(void) { s_sonar = NULL; return true; }
void audio_kit_noise(uint32_t o[8]) { for (uint32_t i = 0; i < 8; i++) o[i] = fx_hash((uint32_t)(s_us / 60000) * 8u + i); }

// ---------- radio, keys, sound ----------
kb_radio_kind_t radio_kind(void) { return (kb_radio_kind_t)s_radio; }
bool radio_wifi_connected(void) { return s_radio == KB_RADIO_WIFI && s_joined == 1; }
bool radio_wifi_joining(void) { return s_radio == KB_RADIO_WIFI && s_joined == 2; }
void radio_wifi_ip(char *o, size_t n) { snprintf(o, n, "%s", radio_wifi_connected() ? "192.168.100.123" : ""); }
esp_netif_t *radio_ap_netif(void) { return s_hot ? (esp_netif_t *)1 : NULL; }
const char *radio_ap_ssid(void) { return "KeyBox-Setup"; }
const char *radio_ap_pass(void) { return "w4kp7mhx2q"; }
radio_trouble_t radio_wifi_take_trouble(void) { radio_trouble_t t = s_trouble; s_trouble = RADIO_TROUBLE_NONE; return t; }
esp_err_t radio_wifi_start_sta(bool c) { (void)c; s_radio = KB_RADIO_WIFI; return ESP_OK; }
esp_err_t radio_wifi_connect(const char *a, const char *b) { (void)a; (void)b; s_joined = 2; return ESP_OK; }
esp_err_t radio_wifi_scan_start(void) { return ESP_OK; }
static radio_ap_t s_ap[14];
int radio_wifi_scan_refresh(void) {
    if (s_empty) return 0;
    static const char *const n[] = { "Home", "Neighbour", "CoffeeHouse Free", "ChinaNet-办公室", "Grandmother's Cottage Guest 5GHz", "TP-LINK_8C2A" };
    for (int i = 0; i < 6; i++) { strcpy(s_ap[i].ssid, n[i]); s_ap[i].rssi = (int8_t)(-41 - i * 9); s_ap[i].open = i == 2; s_ap[i].key = 1u + (uint32_t)i; }
    return 6;
}
const radio_ap_t *radio_wifi_scan_get(int i) { return i >= 0 && i < 6 ? &s_ap[i] : NULL; }
void radio_packet_meter_enable(bool on) { (void)on; }
int radio_packet_meter_read(uint16_t b[13]) {
    static const uint16_t v[13] = { 30, 12, 8, 6, 9, 44, 14, 6, 4, 10, 25, 9, 3 };
    int t = 0;
    for (int i = 0; i < 13; i++) { b[i] = v[i]; t += v[i]; }
    return t;
}
bool kb_bt_is_on(void) { return s_radio == KB_RADIO_BT; }
bool kb_bt_is_connected(void) { return s_link == 1; }
static bool s_scan;
bool kb_bt_scan_running(void) { return s_scan; }
void kb_bt_scan_stop(void) { s_scan = false; }
static kb_bt_scan_item_cb s_cb;
esp_err_t kb_bt_scan_start(kb_bt_scan_item_cb cb, void *u) { (void)u; s_cb = cb; s_scan = true; return ESP_OK; }
static void feed_scan(void) {
    static const char *const n[] = { "MX Master 3S", "", "Sam 的 AirPods Pro", "A Bluetooth name that is long" };
    if (!s_scan || !s_cb || s_empty) return;
    for (int i = 0; i < 4; i++) {
        uint8_t a[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, (uint8_t)i };
        s_cb(a, 0, -48 - i * 13 + (int)(s_us / 300000 % 4), n[i], NULL);
    }
}
int hid_engine_link_state(void) { return s_link; }
int hid_engine_queue_pending(void) { return 0; }
void hid_engine_abort_queue(void) {}
static int said(const char *what) { printf("  hid: %s\n", what); return s_link ? 1 : 0; }
int hid_engine_send_key(uint8_t m, uint8_t k) { char b[40]; snprintf(b, sizeof(b), "key %02x+%02x", m, k); return said(b); }
int hid_engine_send_consumer(uint16_t u) { char b[40]; snprintf(b, sizeof(b), "media %02x", u); return said(b); }
int hid_engine_send_text(const char *t, uint32_t d) { (void)d; char b[80]; snprintf(b, sizeof(b), "text %s", t); return said(b); }
int hid_engine_send_login(const char *u, const char *p, bool e) { char b[200]; snprintf(b, sizeof(b), "login %s %s enter=%d", u, p, e); return said(b); }
int hid_engine_run_macro_spec(const char *s) { return said(s); }
void hid_engine_mouse_step(int8_t x, int8_t y, int8_t w) { char b[40]; snprintf(b, sizeof(b), "mouse %d %d %d", x, y, w); said(b); }
void hid_engine_mouse_click(uint8_t b) { char t[40]; snprintf(t, sizeof(t), "click %d", b); said(t); }

static int s_mic, s_say, s_quiet;
static FILE *s_heard;                           // 16 kHz mono s16, instead of the made-up voice
static spectrum_t s_spec;
// Syllables of a made-up voice, as soft as the badge's microphone hears a real one, in a room that is never quite silent.
static int16_t sim_voice(void) {
    static uint32_t n;
    static double turn;
    double t = n++ / 16000.0, beat = t * 4.3, in = beat - floor(beat), v = 0;
    uint32_t k = fx_hash((uint32_t)beat);
    bool pause = (uint32_t)beat % 9u > 6u || s_quiet;
    double f0 = 125 + (k & 63) + 25 * in, f1 = 300 + (k >> 6 & 511), f2 = 900 + (k >> 15 & 1023) + 400 * in, loud = pause ? 0 : pow(sin(3.14159 * in), 0.6);
    turn += f0 / 16000;
    for (int h = 1; h * f0 < 5200; h++) {
        double f = h * f0, a = 1 / (1 + pow((f - f1) / 110, 2)) + 0.5 / (1 + pow((f - f2) / 160, 2)) + 0.2 / (1 + pow((f - 2900) / 260, 2)) + 0.01;
        v += a * sin(6.283185 * h * turn);
    }
    double hiss = ((double)(fx_hash(n) & 1023) / 512 - 1), s = (k >> 28 < 5u && in < 0.3 && !pause) ? hiss * 0.5 : 0;
    return (int16_t)((v * loud + s) * 420 + hiss * 14);
}
static void sim_sound(int ms) {
    sim_sonar(ms);
    if (!s_mic && !s_say) return;
    for (int i = 0; i < ms * 16; i++) {
        int16_t v = sim_voice();
        if (s_heard && fread(&v, 2, 1, s_heard) != 1) v = (int16_t)(v / 60);
        (void)spectrum_feed(&s_spec, &v, 1);
    }
}
void audio_kit_spectrum(uint8_t o[SPEC_BANDS]) { memcpy(o, s_spec.level, SPEC_BANDS); }
void audio_kit_mic_open(void) { s_mic = 1; s_say = 0; spectrum_start(&s_spec); }
void audio_kit_mic_close(void) { s_mic = 0; }
bool audio_kit_mic_running(void) { return s_mic; }
void audio_kit_say(void) { s_say = 1; spectrum_start(&s_spec); }
void audio_kit_say_stop(void) { s_say = 0; }
bool audio_kit_saying(void) { return s_say; }
#ifndef SIM_WEB
int audio_kit_beep(int f, int d) { (void)f; (void)d; return 1; }
int audio_kit_chime(int k) { printf("  chime %d\n", k); return 1; }
int audio_kit_morse_start(const char *t, int w) { printf("  morse %s %d\n", t, w); return 1; }
void audio_kit_morse_stop(void) {}
bool audio_kit_is_busy(void) { return false; }
int audio_kit_morse_progress(char *o, size_t n) { if (n) o[0] = 0; return 0; }
#endif

bool net_web_running(void) { return s_web || radio_wifi_connected(); }
int net_tools_fire_skey(int i) { printf("  http %d\n", i); s_job = NET_RESULT_HTTP; return 1; }
int net_tools_fire_wol(int i) { printf("  wol %d\n", i); s_job = NET_RESULT_WOL; return 1; }
int net_tools_sync_now(bool q) { printf("  sync quiet=%d\n", q); s_job = NET_RESULT_CLOCK; return 1; }
uint32_t net_tools_result(net_result_t *o) { *o = s_res; return s_res_seq; }

void app_keybox_post_request(int id) {
    printf("  request %d\n", id);
    s_last_request = id;
    s_requests++;
    if (id == KB_REQ_TO_WIFI) { s_radio = KB_RADIO_WIFI; if (!s_joined) s_joined = 2; }
    if (id == KB_REQ_TO_BLE) { s_radio = KB_RADIO_BT; s_hot = 0; }
    if (id == KB_REQ_AP_WIZARD && s_hot == 0) { s_radio = KB_RADIO_WIFI; s_hot = 1; s_joined = 0; }
}
uint32_t app_keybox_web_pin(void) { return 482913; }
int app_keybox_hotspot_state(void) { return s_hot; }

// ---------- checks on the finished frame ----------
static bool outside_corner(int x, int y) {
    int r = 30, dx = x < r ? r - x : (x >= SCREEN_W - r ? x - (SCREEN_W - r - 1) : 0);
    int dy = y < r ? r - y : (y >= SCREEN_H - r ? y - (SCREEN_H - r - 1) : 0);
    return dx * dx + dy * dy > r * r;
}

static void check(const char *shot) {
    const Frame *f = &s_frame[s_front];
    if (f->n >= MAX_CMDS) { printf("PROBLEM %s: display list is full\n", shot); s_problems++; }
    if (f->used > TEXT_BYTES - 100) { printf("PROBLEM %s: text buffer nearly full (%d)\n", shot, f->used); s_problems++; }
    for (int i = 0; i < f->n; i++) {
        const Cmd *c = &f->cmd[i];
        if (c->type != CMD_TEXT && c->type != CMD_ICON) continue;
        const char *t = f->text + c->text;
        if (c->type == CMD_TEXT) {
            size_t n = strlen(t);
            if (n > 3 && strcmp(t + n - 3, "...") == 0) printf("CUT %s: \"%s\"\n", shot, t);
            const char *p = t;
            for (uint32_t cp; (cp = ui_utf8_next(&p)) != 0;) {
                lv_font_glyph_dsc_t g;
                memset(&g, 0, sizeof(g));
                if (cp >= 32 && (!lv_font_get_glyph_dsc(ui_font(c->font), &g, cp, 0) || g.is_placeholder)) {
                    printf("PROBLEM %s: no glyph U+%04X in \"%s\"\n", shot, (unsigned)cp, t); s_problems++;
                }
            }
        }
        int x0 = c->x, x1 = c->x + c->w - 2, y0 = c->y + 3, y1 = c->y + c->h - 4;
        if (x0 < 0 || x1 >= SCREEN_W || y0 < 0 || y1 >= SCREEN_H || outside_corner(x0, y0) || outside_corner(x1, y0) ||
            outside_corner(x0, y1) || outside_corner(x1, y1)) {
            printf("PROBLEM %s: off the screen \"%s\" %d,%d %dx%d\n", shot, c->type == CMD_TEXT ? t : "(icon)", c->x, c->y, c->w, c->h);
            s_problems++;
        }
        for (int k = i + 1; k < f->n; k++) {
            const Cmd *d = &f->cmd[k];
            if (d->type != CMD_TEXT || c->type != CMD_TEXT || (d->text != c->text && d->x == c->x && d->y == c->y && c->shift)) continue;
            int ox = LV_MIN(c->x + c->w, d->x + d->w) - LV_MAX(c->x, d->x);
            int oy = LV_MIN(c->y + c->h, d->y + d->h) - LV_MAX(c->y, d->y);
            bool covered = false;           // a panel drawn in between (a message) hides the first one on purpose
            for (int m = i + 1; m < k; m++) if (f->cmd[m].type == CMD_RECT && f->cmd[m].x <= c->x && f->cmd[m].y <= c->y + 6 &&
                f->cmd[m].x + f->cmd[m].w >= c->x + c->w && f->cmd[m].y + f->cmd[m].h >= c->y + c->h - 6) covered = true;
            if (ox > 1 && oy > 5 && !covered) { printf("PROBLEM %s: \"%s\" overlaps \"%s\"\n", shot, t, f->text + d->text); s_problems++; }
        }
    }
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
    ui_compose(a->x1, a->y1, a->x2, a->y2, px, (size_t)(a->x2 - a->x1 + 1) * 2);
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++, px += 2) s_fb[y * SCREEN_W + x] = *(uint16_t *)px;
    lv_display_flush_ready(d);
}
static uint32_t tick(void) { return (uint32_t)(s_us / 1000); }

static void film_frame(void);

static void run(int ms) {
    while (ms > 0) {
        int step = ms > 15 ? 15 : ms;
        s_us += step * 1000;
        ms -= step;
        feed_scan();
        sim_sound(step);
        ui_tick(tick());
        lv_timer_handler();
        film_frame();
    }
}

#ifdef SIM_WEB
static void film_frame(void) {}
#else
static void save(const char *name) {
    char path[700];
    snprintf(path, sizeof(path), "%s/%s.ppm", s_out, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
    for (int y = 0; y < SCREEN_H; y++) for (int x = 0; x < SCREEN_W; x++) {
        uint16_t v = outside_corner(x, y) ? 0 : s_fb[y * SCREEN_W + x];
        uint8_t c[3] = { (uint8_t)((v >> 11) * 255 / 31), (uint8_t)((v >> 5 & 63) * 255 / 63), (uint8_t)((v & 31) * 255 / 31) };
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}

static void shot(const char *name) {
    lv_refr_now(NULL);
    check(name);
    save(name);
}

static char s_film[100];
static int s_film_n, s_film_us = 60000;
static int64_t s_film_next;

static void film_frame(void) {
    if (!s_film[0] || s_us < s_film_next) return;
    s_film_next = s_us + s_film_us;
    char name[120];
    snprintf(name, sizeof(name), "%s-%04d", s_film, s_film_n++);
    lv_refr_now(NULL);
    save(name);
}

int main(int argc, char **argv) {
    if (argc > 1) snprintf(s_out, sizeof(s_out), "%s", argv[1]);
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(SCREEN_W, SCREEN_H);
    static uint8_t buf[SCREEN_W * 40 * 2];               // same partial refresh as the badge, so missed repaints show
    lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    ui_init_shell();
    ui_boot_screen();
    for (int i = 0; i < 80; i++) { s_us += 15000; lv_timer_handler(); }
    shot("00-boot");
    ui_boot_done();
    ui_go_home();

    char line[1024], a[200];
    int x, y, z;
    while (fgets(line, sizeof(line), stdin)) {
        if (sscanf(line, "shot %199s", a) == 1) shot(a);
        else if (sscanf(line, "wait %d", &x) == 1) run(x);
        else if (sscanf(line, "film %99s", s_film) == 1) { s_film_n = 0; s_film_next = 0; }   // a frame every 60 ms until "cut"
        else if (sscanf(line, "hear %199s", a) == 1) s_heard = fopen(a, "rb");
        else if (sscanf(line, "pace %d", &x) == 1) s_film_us = x * 1000;
        else if (sscanf(line, "aloud %d", &x) == 1) { if (x) audio_kit_say(); else audio_kit_say_stop(); }
        else if (sscanf(line, "quiet %d", &x) == 1) s_quiet = x;
        else if (strncmp(line, "cut", 3) == 0) s_film[0] = 0;
        else if (sscanf(line, "open %d %d", &x, &y) == 2) { g_ui.toast[0] = 0; ui_go_home(); ui_open_from_item(x, y); run(400); }
        else if (sscanf(line, "press %d", &x) == 1) ui_handle_action(KB_ACT_TAP, x);
        else if (sscanf(line, "tap %d", &x) == 1) { ui_handle_action(KB_ACT_TAP, x); run(260); }
        else if (sscanf(line, "hold %d", &x) == 1) { ui_handle_action(KB_ACT_LONG, x); run(260); }
        else if (sscanf(line, "release %d", &x) == 1) { ui_handle_action(KB_ACT_RELEASE, x); run(260); }
        else if (sscanf(line, "face %d", &x) == 1) { g_ui.toast[0] = 0; ui_go_home(); g_ui.sel = x; run(400); }
        else if (sscanf(line, "mac %d", &x) == 1) s_mac = x;
        else if (sscanf(line, "scene %d", &x) == 1) s_scene = x;
        else if (sscanf(line, "clip %d", &x) == 1) s_clip = x;
        else if (sscanf(line, "mute %d", &x) == 1) s_mute = x;
        else if (sscanf(line, "market %d %d", &x, &y) == 2) { s_market = x; s_market_late = y; }     // MARKET_ state, ms until the answer
        else if (sscanf(line, "oldhub %d", &x) == 1) s_old_hub = x;
        else if (sscanf(line, "alert %d %d", &x, &y) == 2) { sim_alert(x, y); run(200); }
        else if (strncmp(line, "note ", 5) == 0) {
            sim_alert(AGENT_DONE, 0);
            line[strcspn(line, "\n")] = 0;
            char *words = strchr(line, '|');
            s_sim_alert.note = true;
            if (words) { *words++ = 0; snprintf(s_sim_alert.text, sizeof(s_sim_alert.text), "%s", words); }
            snprintf(s_sim_alert.who.name, sizeof(s_sim_alert.who.name), "%s", line + 5);
            run(200);
        }
        else if (sscanf(line, "said %199s", a) == 1) { sim_said(a); run(200); }
        else if (sscanf(line, "ai %d", &x) == 1) s_ai = x;
        else if (sscanf(line, "offer %d %d", &x, &y) >= 1) { s_offer = x; s_then = strchr(line + 6, ' ') ? y : 0; s_detail_n++; run(300); }
        else if (sscanf(line, "late %d", &x) == 1) s_too_late = x;
        else if (sscanf(line, "eye %d %d %d", &z, &x, &y) == 3) sim_eye(z, x, y);
        else if (sscanf(line, "timer %d", &x) == 1) lab_timer_start(x);
        else if (sscanf(line, "sshkey %d", &x) == 1) s_has_ssh = x;
        else if (strncmp(line, "sign ", 5) == 0) {                                   // sign KIND name host by, "-" for nothing, "_" for a blank
            char name[40] = "-", host[48] = "-", by[28] = "-";
            x = 0;
            sscanf(line + 5, "%d %39s %47s %27s", &x, name, host, by);
            for (char *p = by; *p; p++) if (*p == '_') *p = ' ';
            sim_sign(x, name, host, by);
            run(200);
        }
        else if (sscanf(line, "stir %d", &x) == 1) s_stir = x;
        else if (sscanf(line, "wall %d", &x) == 1) s_wall = x;
        else if (sscanf(line, "hand %d", &x) == 1) s_hand = x;
        else if (sscanf(line, "later %d", &x) == 1) { s_us += (int64_t)x * 1000000; run(1000); }
        else if (strncmp(line, "ask ", 4) == 0) { sim_ask(line + 4); run(300); }
        else if (sscanf(line, "lang %d", &x) == 1) ui_set_lang(x);
        else if (sscanf(line, "link %d", &x) == 1) s_link = x;
        else if (sscanf(line, "radio %d %d", &x, &y) == 2) { s_radio = x; s_joined = y; }
        else if (sscanf(line, "hot %d", &x) == 1) s_hot = x;
        else if (sscanf(line, "long %d", &x) == 1) s_long = x;
        else if (sscanf(line, "empty %d", &x) == 1) s_empty = x;
        else if (sscanf(line, "battery %d", &x) == 1) s_soc = x;
        else if (sscanf(line, "sleep %d", &x) == 1) s_sleep_s = x;
        else if (sscanf(line, "trouble %d", &x) == 1) s_trouble = (radio_trouble_t)x;
        else if (sscanf(line, "result %d %d", &x, &y) == 2) { s_res = (net_result_t){ x, y >= 200 && y < 300, y }; s_res_seq++; }
        else if (strncmp(line, "state", 5) == 0)
            printf("  state page=%d param=%d sel=%d/%d back=%d light=%d toast=%s\n", g_ui.page, g_ui.param, g_ui.sel, g_ui.item_count, g_ui.back_top, s_backlight, g_ui.toast);
        else if (sscanf(line, "say %199[^\n]", a) == 1) printf("%s\n", a);
    }
    printf("problems: %d\n", s_problems);
    return s_problems ? 1 : 0;
}
#endif
