// The four home faces, and the pages behind them: agent detail, talking, alerts, the pass.
#include "ui_core.h"
#include "ui_live_api.h"
#include "art/menu_icons.h"
#include "kb_input.h"
#include "mac_link.h"
#include "store.h"
#include "audio_kit.h"
#include "radio_mgr.h"
#include "bsp_battery.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define ALERT_MS    30000u
#define NOTE_MS     300000u         // what the owner asked to be told stays until it is seen, and chimes three times
#define QUIET_MS    45000u           // the hub says something every 10 s while the assistant works
#define LONG_TURN_S 60u              // shorter turns finish without an interruption
#define SOON_S      300              // a calendar event is announced this long before it starts

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

// The order of the sessions when the first of them was opened: reading one moves it in the list, and "next" must not jump.
static struct { uint32_t key[LINK_MAX_AGENTS], last; int n; bool keep; } s_reel;      // last: the one just left, for the cursor of the list

static uint32_t s_face_ms, s_home_ms;     // since when this face is shown; when home was last drawn
static bool clock_ok(void) { return time(NULL) >= (time_t)1700000000; }

static void hhmm(uint32_t epoch, char out[8]) {
    time_t local = (time_t)epoch + store_tz_min() * 60;
    struct tm tm;
    gmtime_r(&local, &tm);
    snprintf(out, 8, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

static void clock_text(char out[8]) {
    if (clock_ok()) hhmm((uint32_t)time(NULL), out);
    else snprintf(out, 8, "--:--");
}

static void span(uint32_t secs, char *out, size_t cap) {
    if (secs < 60) snprintf(out, cap, T("%u s", "%u 秒"), (unsigned)secs);
    else if (secs < 3600) snprintf(out, cap, T("%u min", "%u 分钟"), (unsigned)(secs / 60));
    else if (secs < 86400) snprintf(out, cap, T("%u h", "%u 小时"), (unsigned)(secs / 3600));
    else snprintf(out, cap, T("%u d", "%u 天"), (unsigned)(secs / 86400));
}

void agent_state_text(const link_agent_t *a, char *out, size_t cap) {
    uint32_t now = (uint32_t)time(NULL);
    uint32_t age = now > a->at ? now - a->at : 0;
    char t[8];
    switch (a->state) {
    case AGENT_ASK:   snprintf(out, cap, "%s", T("asks you", "在等你")); break;
    case AGENT_LIMIT: hhmm(a->at, t); snprintf(out, cap, T("back %s", "%s 恢复"), t); break;
    case AGENT_DONE:  if (age < 60) { snprintf(out, cap, "%s", T("done", "刚做完")); break; } /* fall through */
    case AGENT_IDLE: {
        char s[20];
        span(age, s, sizeof(s));
        snprintf(out, cap, T("%s ago", "%s前"), s);
        break;
    }
    default:          span(age, out, cap); break;
    }
}

// For lists, where a mark or the order already says what the time counts.
void agent_time_text(const link_agent_t *a, char *out, size_t cap) {
    uint32_t now = (uint32_t)time(NULL);
    if (a->state == AGENT_ASK || a->state == AGENT_LIMIT) agent_state_text(a, out, cap);
    else span(now > a->at ? now - a->at : 0, out, cap);
}

static const char *state_word(int state) {
    switch (state) {
    case AGENT_ASK:   return T("asks you", "在等你");
    case AGENT_WORK:  return T("working", "在干活");
    case AGENT_LIMIT: return T("no quota", "没额度了");
    case AGENT_DONE:  return T("done", "做完了");
    default:          return T("quiet", "闲着");
    }
}

static void state_since(const link_agent_t *a, char *out, size_t cap) {
    uint32_t now = (uint32_t)time(NULL), age = now > a->at ? now - a->at : 0;
    char s[20];
    if (a->state == AGENT_LIMIT) { char t[8]; hhmm(a->at, t); snprintf(out, cap, T("back %s", "%s 恢复"), t); return; }
    span(age, s, sizeof(s));
    snprintf(out, cap, a->state == AGENT_ASK || a->state == AGENT_WORK ? "%s" : T("%s ago", "%s前"), s);
}

// ---------- home ----------

enum { ROWS_Y = 206, ROW_STEP = 27, DESK = 101 };     // DESK: the canvas row on which the pictures stand

static void marks(int active) {
    int n = home_faces() + 1;
    for (int i = 0; i < n; i++) ui_rect(124 - n * 12 + i * 24, 306, 16, 4, i == active ? C_TEXT : C_PANEL2, 0);
}

static void pager(const char *hint) {
    int active = g_ui.sel;
    ui_text(hint, 26, 285, 188, AL_CENTER, C_MUTED, F_XS);
    marks(active);
    ui_floor(284);
}

static void face_row(int i, const char *left, const char *right, uint32_t col) {
    int y = ROWS_Y + i * ROW_STEP, rw = right[0] ? ui_text_width(right, F_S) : 0;
    if (ui_text_width(left, F_S) <= 204 && ui_text_width(left, F_S) > 194 - rw) rw = 0;    // the name matters more
    ui_text(left, 18, y, 204 - (rw ? rw + 10 : 0), AL_LEFT, C_TEXT, F_S);
    if (rw) ui_text(right, 222 - rw, y, rw, AL_LEFT, col, F_S);
}

// How much was typed on the husky's screen: faster when the agents write more.
static uint32_t typed(const link_agent_t *a, int n, uint32_t now) {
    static uint32_t last, sum;
    uint32_t gone = now - last, busy = 0;
    for (int i = 0; i < n; i++) if (a[i].state == AGENT_WORK && a[i].busy > busy) busy = a[i].busy;
    last = now;
    if (gone < 1000u) sum += gone * (3u + busy);
    return sum / 250u;
}

static int wait_left(uint32_t until) {               // a quota comes back within 5 hours
    uint32_t now = (uint32_t)time(NULL), left = until > now ? until - now : 0;
    return left > 18000u ? 1000 : (int)(left / 18u);
}

static void agent_mark(int state, int x, int y) {
    if (state == AGENT_IDLE) { ui_rect(x + 2, y + 2, 4, 4, C_MUTED, 0); return; }
    ui_rect(x, y, 8, 8, state == AGENT_ASK || state == AGENT_LIMIT ? C_HOT : C_TEXT, 0);
    if (state == AGENT_DONE || state == AGENT_LIMIT) ui_rect(x + 2, y + 2, 4, 4, C_BG, 0);
}

static void agent_rows(const link_agent_t *a, int n) {
    char right[3][32];
    int wide = 0;
    if (n > 3) n = 3;
    for (int i = 0; i < n; i++) {
        agent_time_text(&a[i], right[i], sizeof(right[i]));
        int w = ui_text_width(right[i], F_S);
        if (w > wide) wide = w;
    }
    for (int i = 0; i < n; i++) {
        int y = ROWS_Y + 2 + i * ROW_STEP;
        bool live = a[i].state == AGENT_ASK || a[i].state == AGENT_WORK;
        agent_mark(a[i].state, 18, y + 5);
        ui_text(a[i].name, 34, y, 188 - wide - 10, AL_LEFT, live ? C_TEXT : C_MUTED, F_S);
        ui_text(right[i], 222 - wide, y, wide, AL_RIGHT, a[i].state == AGENT_ASK ? C_HOT : C_MUTED, F_S);
    }
}

static void face_agents(uint32_t now) {
    link_agent_t a[LINK_MAX_AGENTS];
    int c[AGENT_STATES], n = link_agents(a, c);
    char clock[8], head[32];
    clock_text(clock);
    ui_text(clock, 174, 14, 44, AL_RIGHT, C_MUTED, F_S);
    ui_fx(40, 284);
    if (link_kind() == LINK_NONE) {
        ui_head(ui_caps(BIG("No Mac", "没连上 Mac")), 18, 24, 142, C_TEXT);
        fx_dog(SP_OFFLINE, now, DESK, 0);
        ui_text_wrap(link_paired() ? T("Run keybox hub on the Mac, on the same Wi-Fi or by cable.", "在 Mac 上运行 keybox hub，用同一个 Wi-Fi 或数据线。")
                                   : T("See your coding agents here. Press OK to set it up.", "在这里看你的编程 Agent。按确定键开始设置。"),
                     18, ROWS_Y + 2, 204, 3, AL_LEFT, C_TEXT, F_M);
        pager(T("OK: how to set up", "确定键：怎么设置"));
        return;
    }
    int art = SP_IDLE, value = 0;
    uint32_t col = C_TEXT;
    if (c[AGENT_ASK]) {
        snprintf(head, sizeof(head), BIG("%d ask you", "%d 个在等你"), c[AGENT_ASK]);
        if (c[AGENT_ASK] == 1) snprintf(head, sizeof(head), "%s", BIG("Needs you", "1 个在等你"));
        art = SP_NEEDS;
        col = C_HOT;
    } else if (c[AGENT_WORK]) {
        snprintf(head, sizeof(head), BIG("%d working", "%d 个在干活"), c[AGENT_WORK]);
        art = SP_WORK;
        value = (int)(typed(a, n, now) % 48000u);
    } else if (c[AGENT_LIMIT]) {
        snprintf(head, sizeof(head), "%s", BIG("No quota", "额度用完"));
        art = SP_LIMIT;
        for (int i = n - 1; i >= 0; i--) if (a[i].state == AGENT_LIMIT) value = wait_left(a[i].at);
    } else if (c[AGENT_DONE]) {
        snprintf(head, sizeof(head), "%s", BIG("All done", "都做完了"));
        art = SP_DONE;
    } else {
        snprintf(head, sizeof(head), "%s", BIG("All quiet", "都闲着"));
    }
    if (now - s_face_ms < 500u) ui_head(ui_caps(head), 18, 24, 154, col);
    else {                                           // later news replaces it without being typed again
        int f = ui_head_font(ui_caps(head), 154);
        ui_text(ui_caps(head), 18, 24 - ui_font(f)->line_height / 2, 154, AL_LEFT, col, f);
    }
    fx_dog(art, now, DESK, value);
    agent_rows(a, n);
    if (!n) ui_text_wrap(T("No agent runs now. Start Claude Code or Codex and it shows up here.", "现在没有 Agent 在运行。启动 Claude Code 或 Codex 后会显示在这里。"),
                         18, ROWS_Y + 2, 204, 3, AL_LEFT, C_TEXT, F_M);
    pager(link_can_ask() ? T("Hold OK and say what to do", "按住确定键，说要做什么") : T("Hold OK and speak to type", "按住确定键说话，直接打字"));
}

const char *weather_word(int code) {
    if (code == 0) return T("Clear", "晴");
    if (code <= 3) return T("Cloudy", "多云");
    if (code <= 48) return T("Fog", "雾");
    if (code <= 67 || (code >= 80 && code <= 82)) return T("Rain", "雨");
    if (code <= 86) return T("Snow", "雪");
    return T("Storm", "雷雨");
}

static void event_when(const link_event_t *e, char *out, size_t cap) {
    uint32_t now = (uint32_t)time(NULL);
    if (e->at > now) { char s[20]; span(e->at - now + 59, s, sizeof(s)); snprintf(out, cap, T("%s", "%s后"), s); }
    else { char t[8]; hhmm(e->end, t); snprintf(out, cap, T("until %s", "到 %s"), t); }
}

// The world as the sun lights it now. It spins until the owner's city is in front, then sways a little.
static void world(const link_today_t *d, bool linked, uint32_t now) {
    bool placed = linked && d->placed;
    int home = placed ? d->lon : store_tz_min() / 4;
    uint32_t age = now - s_face_ms;
    int left = age < 1400u ? (int)(1400u - age) : 0;
    int lon = home + left * left / 6500 + (left ? 0 : 14 * fx_sin((int)((age - 1400u) / 6u)) / 4096);
    fx_globe(60, 63, 35, (lon % 360 + 540) % 360 - 180, clock_ok() ? (uint32_t)time(NULL) : 0, placed, placed ? d->lat : 0, home, now);
    if (!linked || !d->weather || d->code <= 48) return;
    fx_rain(4, 36, 112, 52, now, d->code >= 71 && d->code <= 86 && !(d->code >= 80 && d->code <= 82));
}

static void face_today(uint32_t now) {
    static link_today_t d;
    static const char *const EN_DAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const EN_MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    static const char *const ZH_DAY[] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };
    char big[8], left[80], right[32];
    int row = 0;
    clock_text(big);
    ui_text(big, 40, 4, 160, AL_CENTER, C_TEXT, F_2XL);
    bool linked = link_today(&d);
    ui_fx(50, 202);
    world(&d, linked, now);
    if (clock_ok()) {
        time_t local = time(NULL) + store_tz_min() * 60;
        struct tm tm;
        gmtime_r(&local, &tm);
        ui_text(T(EN_DAY[tm.tm_wday], ZH_DAY[tm.tm_wday]), 18, 56, 44, AL_LEFT, C_TEXT, F_S);
        if (ui_lang()) snprintf(right, sizeof(right), "%d/%d", tm.tm_mon + 1, tm.tm_mday);
        else snprintf(right, sizeof(right), "%d %s", tm.tm_mday, EN_MON[tm.tm_mon]);
        ui_text(right, 172, 56, 50, AL_RIGHT, C_TEXT, F_S);
    }
    if (linked && d.weather) {
        snprintf(right, sizeof(right), "%d°", d.temp);
        ui_text(right, 18, 180, 44, AL_LEFT, C_TEXT, F_S);
        ui_text(weather_word(d.code), 172, 180, 50, AL_RIGHT, C_TEXT, F_S);
    }
    if (!linked) face_row(row++, T("Calendar needs the Mac", "连上 Mac 后显示日程"), "", C_TEXT);
    else if (d.denied) face_row(row++, T("Mac blocks the calendar", "Mac 没有开放日历"), "", C_TEXT);
    else if (!d.calendar) face_row(row++, T("Calendar is off", "日历还没打开"), "", C_TEXT);
    else if (!d.count) face_row(row++, T("Nothing planned", "没有安排了"), "", C_TEXT);
    for (int i = 0; linked && i < d.count && row < 2; i++) {
        char t[8];
        hhmm(d.event[i].at, t);
        snprintf(left, sizeof(left), "%s %s", t, d.event[i].name);
        event_when(&d.event[i], right, sizeof(right));
        uint32_t t0 = (uint32_t)time(NULL);
        face_row(row++, left, right, d.event[i].at > t0 && d.event[i].at - t0 <= SOON_S ? C_HOT : C_MUTED);
    }
    if (linked && d.weather && d.rain && row < 3) {
        char t[8];
        hhmm(d.rain, t);
        snprintf(left, sizeof(left), T("Rain at %s", "%s 下雨"), t);
        face_row(row++, left, "", C_TEXT);
    }
    int soc = bsp_battery_soc();
    if (row < 3 && soc >= 0) {
        snprintf(right, sizeof(right), "%d%%", soc);
        face_row(row++, T("Battery", "电量"), right, soc <= 15 ? C_HOT : C_MUTED);
    }
    pager(link_can_ask() ? T("Hold OK and say what to do", "按住确定键，说要做什么") : T("Hold OK and speak a note", "按住确定键，说一条笔记"));
}

static bool face_pass(uint32_t now) {
    static char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    bool set = name[0] != 0;
    ui_head(set ? name : ui_caps(BIG("Your name", "你的名字")), 18, 26, 204, set ? C_TEXT : C_MUTED);
    ui_text_wrap(set ? line : T("A pass to wear or show", "可以戴，也可以给人扫"), 18, 52, 204, 2, AL_LEFT, set ? C_TEXT : C_MUTED, F_S);
    ui_fx(96, 280);
    fx_sprite(SP_HUSKY, now, 139);
    bool qr = set && link[0];
    if (qr) { fx_box(60, 90, 60, 50, FX_NONE); ui_qr_plate(132, 188, 84); }
    pager(set ? (link[0] ? T("OK: big code to scan", "确定键：放大二维码") : T("OK: how to change it", "确定键：怎么修改")) : T("OK: how to fill it in", "确定键：怎么填写"));
    if (qr && !g_ui.toast[0]) ui_qr_show(link, 132, 188, 84);
    return qr;
}

// A new picture turns in quickly, then rocks so that its thickness shows.
static void spin(const uint32_t *rows, int w, int h, int cx, int cy, int scale, uint32_t age) {
    int left = age < 700u ? (int)(700u - age) : 0;
    int angle = left ? left * left * 5 / 600 + 330 : 330 * fx_cos((int)((age - 700u) / 1u)) / 4096;
    fx_spin(rows, w, h, cx, cy, scale, angle);
}

void spin_icon(const char *icon, int cx, int cy, int scale, uint32_t age) {
    uint32_t rows[24];
    int w = 0, h = ui_icon_rows(icon, rows, &w);
    spin(rows, w, h, cx, cy, scale, age);
}

static void face_menu(uint32_t now) {
    enum { TOP = 106, STEP = 32 };
    static int bar, was;
    static uint32_t since;
    int faces = home_faces(), at = g_ui.sel - faces, n = g_ui.item_count - faces;
    if (at < 0 || at > 5) at = 0;
    if (at != was || now - s_face_ms < 60u) { if (now - s_face_ms < 60u) bar = at * STEP; was = at; since = now; }
    ui_fx(0, TOP);
    spin(MENU_ICONS[at], 32, 24, 60, 27, 2, now - since);
    for (int i = 0; i < n; i++) {
        const MItem *it = &g_ui.items[faces + i];
        int y = TOP + i * STEP, rw = it->right[0] ? ui_text_width(it->right, F_XS) : 0;
        if (rw > 60) rw = 60;
        ui_text(ui_caps(it->label), 18, y + 1, 196 - rw, AL_LEFT, C_TEXT, F_LB);
        if (rw) ui_text(it->right, 222 - rw, y + 8, rw, AL_LEFT, i == at ? C_TEXT : C_MUTED, F_XS);
    }
    ui_select(0, TOP + ui_glide(&bar, at * STEP), 240, STEP, C_TEXT);
    marks(faces);
    ui_floor(300);
}

static void face_head(const char *title) {
    char clock[8];
    clock_text(clock);
    ui_text(clock, 174, 14, 44, AL_RIGHT, C_MUTED, F_S);
    ui_text(ui_caps(title), 18, 22 - ui_font(F_LB)->line_height / 2, 150, AL_LEFT, C_TEXT, F_LB);
}

int faces_every(void) {
    int face = home_face(g_ui.sel);
    return face == FACE_TODAY || face >= FACE_INVEST ? 90 : 40;
}

void faces_draw_home(uint32_t now) {
    static int face = FACE_KINDS;
    bool qr = false;
    int shown = home_face(g_ui.sel);
    if (!ui_begin_bare()) return;
    if (shown != face || now - s_home_ms > 1500u) { face = shown; s_face_ms = now; }     // looked at anew
    s_home_ms = now;
    if (g_ui.toast[0] && (int32_t)(g_ui.toast_until - clock_ms()) <= 0) g_ui.toast[0] = 0;
    s_reel.last = 0;
    s_reel.keep = false;
    switch (shown) {
    case FACE_AGENTS: face_agents(now); break;
    case FACE_TODAY:  face_today(now); break;
    case FACE_PASS:   qr = face_pass(now); break;
    case FACE_INVEST: case FACE_MARKETS: {
        const char *hint = market_face(shown == FACE_MARKETS, now);
        face_head(shown == FACE_MARKETS ? T("Markets", "行情") : T("Invest", "我的持仓"));
        pager(hint);
        break;
    }
    case FACE_MAC:
        stats_face(now);
        face_head(T("My Mac", "Mac 状态"));
        pager(link_can_ask() ? T("Hold OK and say what to do", "按住确定键，说要做什么") : T("Hold OK and speak to type", "按住确定键说话，直接打字"));
        break;
    default: face_menu(now);
    }
    ui_end();
    if (!qr || g_ui.toast[0]) ui_qr_hide();
}

void faces_leave_home(void) { ui_qr_hide(); s_home_ms = 0; }

// ---------- pages ----------

static int s_page;
static bool s_draw_now;
static uint32_t s_draw_ms, s_enter_ms;

static link_detail_t s_detail;           // PG_AGENT
static link_agent_t s_who;
static uint32_t s_detail_seq;
static uint32_t s_detail_ms;
static int s_scroll, s_height, s_shown, s_reveal_y;     // s_shown follows s_scroll

static link_alert_t s_alert;             // PG_ALERT
static bool s_alert_event;
static uint32_t s_alert_seen, s_event_told;
static int s_slide;

static struct { int row, y[LINK_MAX_OPTIONS + 1], h[LINK_MAX_OPTIONS + 1]; bool placed; } s_pick;     // the last row leads back; row -1: not in sight yet
static struct { int n; bool may, yes, words; int act; uint32_t since, seen; } s_answer;                    // under way to the Mac; act: ACT_ + 1

enum { TALK_START, TALK_ON, TALK_WAIT, TALK_MAY, TALK_CHECK, TALK_DONE, TALK_FAIL };      // MAY: the assistant asks before it runs a command; CHECK: read it before it is sent
static struct { int state, reply; bool note, ask, held, more, sending, partly; uint32_t since, news_ms, done_ms, seq, eyes; link_said_t said; } s_talk;

uint32_t agent_key(const char *id) {
    uint32_t h = 2166136261u;
    while (*id) h = (h ^ (uint8_t)*id++) * 16777619u;
    return h ? h : 1;
}

static bool find_agent(uint32_t key, link_agent_t *out) {
    link_agent_t a[LINK_MAX_AGENTS];
    int c[AGENT_STATES], n = link_agents(a, c);
    for (int i = 0; i < n; i++) if (agent_key(a[i].id) == key) { *out = a[i]; return true; }
    return false;
}

enum { VOICE_H = 62 };                                  // the badge's own voice, over the legend
static int s_ceil = UI_BODY_TOP, s_floor = UI_BODY_BOT; // text stays between these rows

static int flow(const char *txt, int y, int font, uint32_t col) {
    int step = ui_font(font)->line_height + 3;
    while (*txt) {
        size_t len = ui_line_break(txt, font, 204);
        char buf[140];
        size_t vis = len;
        while (vis && txt[vis - 1] == ' ') vis--;
        ui_utf8_copy(buf, vis + 1 < sizeof(buf) ? vis + 1 : sizeof(buf), txt);
        if (y >= s_ceil - 2 && y + step <= s_floor + 2 && y <= s_reveal_y) ui_text(buf, 18, y, 206, AL_LEFT, col, font);
        txt += len;
        while (*txt == ' ' || *txt == '\n') txt++;
        y += step;
    }
    return y;
}

// Text comes in from the top, a line at a time.
static void reveal(uint32_t since, uint32_t now) { s_reveal_y = now - since < 400u ? s_ceil + (int)(now - since) * 3 / 4 : 10000; }

static bool scroll_bar(void) {
    int view = s_floor - s_ceil;
    if (s_height <= view) return false;
    int thumb = view * view / s_height;
    ui_rect(231, s_ceil, 4, view, C_PANEL2, 0);
    ui_rect(231, s_ceil + (view - thumb) * s_shown / (s_height - view), 4, thumb, C_TEXT, 0);
    return true;
}

static void scroll_legend(const char *ok) {
    if (!scroll_bar()) { ui_legend_tap("", ok, ""); return; }
    ui_legend_tap(T("Up", "向上"), ok, T("Down", "向下"));
}

static void draw_allow(void);
static void agent_scroll(int by);
static bool allow_fits(void);
static int lines_of(const char *txt, int font, int w);

enum { SCREEN_BOTTOM = 320, VOICE_WAIT_MS = 25000 };
static struct { uint32_t since; bool began; } s_aloud;                 // the words of a session, read out

static bool reads_aloud(void) { return s_aloud.since || audio_kit_saying(); }

static bool asks(int how) { return s_detail_seq && s_detail.reply == how && (how != REPLY_MAY || allow_fits()); }

static void draw_pick(uint32_t now) {
    if (!ui_begin(s_who.name)) { s_draw_now = true; return; }
    int top = UI_BODY_TOP + 4 - ui_glide(&s_shown, s_scroll), x = 18, w = 204;
    reveal(s_detail_ms, now);
    int y = flow(s_detail.text, top, F_M, C_TEXT) + 8, step = ui_font(F_M)->line_height + 3;
    for (int i = 0; i <= s_detail.options; i++) {
        const char *name = i < s_detail.options ? s_detail.option[i] : T("Decide later", "先不管");
        s_pick.y[i] = y - top;
        s_pick.h[i] = lines_of(name, F_M, w) * step + 7;
        if (i < s_detail.options) flow(name, y + 4, F_M, C_TEXT);
        else if (y + s_pick.h[i] <= UI_BODY_BOT && y >= UI_BODY_TOP) ui_text(name, x, y + 4, w, AL_LEFT, i == s_pick.row ? C_TEXT : C_MUTED, F_M);
        if (i == s_pick.row && y >= UI_BODY_TOP - 2 && y + s_pick.h[i] <= UI_BODY_BOT + 4) ui_select(0, y, 240, s_pick.h[i], C_TEXT);
        y += s_pick.h[i];
    }
    s_height = y + 4 - top;
    if (!s_pick.placed) { s_pick.placed = true; s_pick.row = s_pick.y[0] + s_pick.h[0] <= UI_BODY_BOT - UI_BODY_TOP ? 0 : -1; s_draw_now = true; }
    ui_legend_tap(T("Up", "向上"), s_pick.row < 0 ? "" : T("Choose", "选它"), T("Down", "向下"));
    ui_text(T("Hold OK to say it yourself", "按住确定键，自己说"), 14, 293, 212, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static void reel_start(void) {
    link_agent_t a[LINK_MAX_AGENTS];
    int c[AGENT_STATES];
    if (!s_reel.keep) {
        s_reel.n = link_agents(a, c);
        for (int i = 0; i < s_reel.n; i++) s_reel.key[i] = agent_key(a[i].id);
    }
    s_reel.keep = false;
}

static uint32_t reel_next(int by) {                                    // 0: there is no other
    int at = 0;
    link_agent_t a;
    while (at < s_reel.n && s_reel.key[at] != (uint32_t)g_ui.param) at++;
    for (int i = 1; i < s_reel.n; i++) {
        uint32_t key = s_reel.key[(at + by * i + s_reel.n * 2) % s_reel.n];
        if (key != (uint32_t)g_ui.param && find_agent(key, &a)) return key;
    }
    return 0;
}

static void agent_flip(int by) {
    uint32_t key = reel_next(by);
    if (!key) return;
    s_reel.keep = true;
    ui_open_page(PG_AGENT, (int)key);
}

static const char *step_text(const link_detail_t *d, char *out, size_t cap) {
    static const struct { char kind[6]; Tr say; } K[] = {
        { "run", { "%s", "%s" } }, { "edit", { "Edits %s", "在改 %s" } }, { "read", { "Reads %s", "在看 %s" } }, { "find", { "Searches for %s", "在找 %s" } },
        { "web", { "Looks up %s", "在查 %s" } }, { "help", { "A helper: %s", "派了帮手：%s" } }, { "use", { "Uses %s", "在用 %s" } } };
    if (!d->on[0]) return T("Thinking", "正在想");
    const char *say = "%s";
    for (size_t i = 0; i < sizeof(K) / sizeof(K[0]); i++) if (strcmp(K[i].kind, d->step) == 0) say = tr(K[i].say);
    snprintf(out, cap, say, d->on);
    return out;
}

enum { DO_YES, DO_YOURS, DO_ON, DO_AGAIN, DO_SPEAK, DO_READ, DO_SHOW, DO_TYPE, DO_STOP, DO_CLOSE, DO_COUNT };
static struct { bool open, sure; int row, n, y, bar; uint8_t what[DO_COUNT]; } s_menu;     // sure: OK was pressed on "stop" once
enum { MENU_STEP = 26 };

static const char *menu_text(int what) {
    static const Tr K[DO_COUNT] = { { "Yes, go ahead", "可以，就这么做" }, { "You decide", "你来定" }, { "Go on", "继续" }, { "Check it once more", "再检查一遍" },
        { "Speak to it", "对它说话" }, { "Read it to me", "念给我听" }, { "Show it on the Mac", "在 Mac 上打开" }, { "Type by voice", "语音打字" },
        { "Stop it", "停下它" }, { "Close", "收起" } };
    return what == DO_STOP && s_menu.sure ? T("Sure? OK stops it", "确定吗？再按一次") : tr(K[what]);
}

static void menu_fill(void) {
    bool talks = s_detail.n && !s_detail.too_long, asked = s_who.state == AGENT_ASK, on[DO_COUNT] = { false };
    on[DO_YES] = on[DO_YOURS] = talks && asked && link_can_act();
    on[DO_ON] = on[DO_AGAIN] = talks && !asked && link_can_act();
    on[DO_SPEAK] = s_detail.n;
    on[DO_READ] = s_detail.can_read && store_volume();
    on[DO_SHOW] = s_detail.can_show;
    on[DO_TYPE] = !s_detail.n;
    on[DO_STOP] = s_detail.can_stop;
    on[DO_CLOSE] = true;
    int was = s_menu.n ? s_menu.what[s_menu.row] : -1;
    s_menu.n = s_menu.row = 0;
    for (int i = 0; i < DO_COUNT; i++) if (on[i]) {
        if (i == was) s_menu.row = s_menu.n;
        s_menu.what[s_menu.n++] = (uint8_t)i;
    }
}

static void menu_open(void) {
    memset(&s_menu, 0, sizeof(s_menu));
    menu_fill();
    s_menu.open = true;
    s_menu.y = 90;
}

static int menu_top(void) { return UI_BODY_BOT - 2 - s_menu.n * MENU_STEP + s_menu.y; }

static void draw_menu_sheet(void) {
    int top = menu_top();
    ui_glide(&s_menu.y, 0);
    ui_glide(&s_menu.bar, s_menu.row * MENU_STEP);
    ui_rect(0, top - 6, 240, SCREEN_BOTTOM - top + 6, C_BG, 0);
    ui_rect(0, top - 6, 240, 2, C_TEXT, 0);
    for (int i = 0; i < s_menu.n; i++) {
        int y = top + i * MENU_STEP;
        if (y + MENU_STEP <= UI_BODY_BOT + 2)
            ui_text(menu_text(s_menu.what[i]), 18, y + (MENU_STEP - ui_font(F_M)->line_height) / 2, 204, AL_LEFT, C_TEXT, F_M);
    }
    if (!s_menu.y) ui_select(0, top + s_menu.bar, 240, MENU_STEP, s_menu.sure ? C_HOT : C_TEXT);
    ui_legend_tap(T("Up", "向上"), T("Choose", "选它"), T("Down", "向下"));
    ui_legend_held("", T("Close", "收起"), "", false);
}

enum { AGENT_BODY = 102 };

static void agent_header(void) {
    char when[32], where[64], at[28] = "";
    uint32_t col = s_who.state == AGENT_ASK || s_who.state == AGENT_LIMIT ? C_HOT : s_who.state == AGENT_IDLE ? C_MUTED : C_TEXT;
    ui_text(ui_caps(state_word(s_who.state)), 18, 48, 136, AL_LEFT, col, F_LB);
    state_since(&s_who, when, sizeof(when));
    ui_text(when, 150, 53, 72, AL_RIGHT, C_MUTED, F_XS);
    int i = 0, w = 0;
    while (i < s_reel.n && s_reel.key[i] != (uint32_t)g_ui.param) i++;
    if (i < s_reel.n && s_reel.n > 1) { snprintf(at, sizeof(at), "%d/%d", i + 1, s_reel.n); w = ui_text_width(at, F_XS); ui_text(at, 222 - w, 77, w, AL_LEFT, C_MUTED, F_XS); }
    snprintf(where, sizeof(where), s_detail_seq && s_detail.folder[0] ? "%s · %s" : "%s", s_who.codex ? "Codex" : "Claude", s_detail.folder);
    ui_text(where, 18, 77, 204 - w - 8, AL_LEFT, C_MUTED, F_XS);
    ui_rect(18, 96, 204, 1, C_PANEL2, 0);
}

static int part(const char *title, const char *body, int y, uint32_t col) {
    y = flow(title, y, F_XS, C_MUTED) + 1;
    return flow(body, y, F_M, col) + 9;
}

static bool can_speak(void) { return s_detail_seq && s_detail.n; }
static void draw_voice(int top, uint32_t now);

static void draw_agent(uint32_t now) {
    (void)find_agent((uint32_t)g_ui.param, &s_who);
    s_ceil = UI_BODY_TOP;
    s_floor = UI_BODY_BOT;
    if (asks(REPLY_MAY)) { draw_allow(); return; }
    if (asks(REPLY_PICK)) { draw_pick(now); return; }
    if (!ui_begin(s_who.name)) { s_draw_now = true; return; }
    bool aloud = reads_aloud();
    if (s_menu.open) menu_fill();                        // the session may have finished meanwhile
    s_ceil = AGENT_BODY;
    if (aloud) s_floor -= VOICE_H;
    else agent_scroll(0);
    int whole = s_floor;
    if (s_menu.open) s_floor = menu_top() - s_ceil > 80 ? menu_top() - 8 : s_ceil;      // whole lines above the menu, or none
    agent_header();
    int y = s_ceil + 2 - ui_glide(&s_shown, s_scroll);
    reveal(s_detail_ms, now);
    if (!s_detail_seq) {
        s_reveal_y = 10000;
        flow(T("Asking the Mac...", "正在问 Mac…"), y, F_M, C_MUTED);
        s_height = 0;
    } else {
        char step[100], title[40];
        if (s_detail.too_long || s_detail.reply == REPLY_MAY)
            y = flow(T("Too long for this screen. Say yes on the Mac, or hold OK and say what to do instead.", "太长，这里放不下。请在 Mac 上允许，或者按住确定键说该怎么做。"), y, F_XS, C_HOT) + 8;
        if (s_who.state == AGENT_WORK && s_detail.step[0]) {
            snprintf(title, sizeof(title), T("Now, step %d", "正在做，第 %d 步"), s_detail.steps % 10000);
            y = part(title, step_text(&s_detail, step, sizeof(step)), y, C_TEXT);
        }
        if (s_detail.text[0]) y = part(s_who.state == AGENT_ASK ? T("It asks", "它问你") : T("It says", "它说"), s_detail.text, y, C_TEXT);
        if (s_detail.ask[0]) y = part(T("You asked", "你说的"), s_detail.ask, y, C_MUTED);
        s_height = y - 7 + s_shown - s_ceil;
    }
    s_floor = whole;
    if (aloud) {
        if (audio_kit_saying()) draw_voice(s_floor, now);
        else { ui_fx(s_floor, UI_BODY_BOT); fx_wave(s_floor + VOICE_H / 2, VOICE_H / 2, now, NULL, FX_THINKS); }
    }
    if (s_menu.open) { draw_menu_sheet(); ui_end(); return; }
    bool more = scroll_bar(), others = reel_next(1);
    int room = s_height - (s_floor - s_ceil);
    ui_legend_tap(more && s_scroll > 0 ? T("Up", "向上") : T("Back", "返回"), aloud ? T("Quiet", "别念了") : T("Menu", "菜单"),
                  more && s_scroll < room ? T("Down", "向下") : others ? T("Next", "下一个") : "");
    ui_legend_held(others ? T("Prev", "上一个") : "", can_speak() ? T("Speak", "说话") : T("Back", "返回"), others ? T("Next", "下一个") : "", can_speak());
    ui_end();
}

// ---------- the list of sessions ----------

enum { LIST_ROWS = 4, LIST_STEP = 40, LIST_Y = 45, LIST_FLOOR = LIST_Y + LIST_ROWS * LIST_STEP };

static void draw_preview(const MItem *it, bool settled) {
    static link_detail_t d;
    static uint32_t of, asked;
    if (!settled) asked = 0;
    link_agent_t a;
    int y = LIST_FLOOR + 8;
    if (it->arg != PG_AGENT) {
        const char *about = it->arg == PG_INFO_CARD ? T("How the badge follows your agents, and how to answer them from here.", "工牌怎么跟踪你的 Agent，怎么在这里回答它们。")
                                                    : T("Which sessions may light up the badge and ring. OK changes it.", "哪些会话可以亮屏响铃提醒你。按确定键切换。");
        ui_text_wrap(about, 18, y, 204, 3, AL_LEFT, C_MUTED, F_XS);
        return;
    }
    if (!find_agent((uint32_t)it->arg2, &a)) return;
    if (!link_can_act()) { ui_text_wrap(T("OK opens it. Restart keybox hub on the Mac to see its last words here.", "按确定键打开。在 Mac 上重新运行 keybox hub，这里就会显示它最后说的话。"), 18, y, 204, 3, AL_LEFT, C_MUTED, F_XS); return; }
    if (settled && asked != it->key) { asked = it->key; (void)link_ask_detail(a.id, true); }
    if (link_detail(a.id, &d)) of = it->key;
    if (of != it->key) return;
    const char *words = d.text[0] ? d.text : d.ask, *p = words;
    while (*p && (unsigned char)*p < 0xE3) p++;
    int lines = *p ? 3 : 4;                              // Chinese lines are higher
    if (a.state == AGENT_WORK && d.step[0]) {
        char step[100];
        ui_text(step_text(&d, step, sizeof(step)), 18, y, 204, AL_LEFT, C_TEXT, F_XS);
        y += ui_font(F_XS)->line_height + (ui_lang() ? 4 : 2);
        lines--;
    }
    for (int skip = a.state == AGENT_ASK ? lines_of(words, F_XS, 204) - lines : 0; skip > 0; skip--) {      // a question stands at the end
        words += ui_line_break(words, F_XS, 204);
        while (*words == ' ' || *words == '\n') words++;
    }
    ui_text_wrap(words, 18, y, 204, lines, AL_LEFT, a.state == AGENT_WORK ? C_MUTED : C_TEXT, F_XS);
}

static bool draw_session_row(const MItem *it, int y, bool sel, uint32_t since, uint32_t now) {
    link_agent_t a;
    int name_y = y + 5, low = y + 22;
    if (it->arg != PG_AGENT || !find_agent((uint32_t)it->arg2, &a)) {
        int rw = it->right[0] ? ui_text_width(it->right, F_XS) : 0, mid = y + (LIST_STEP - ui_font(F_M)->line_height) / 2;
        ui_text(it->label, 18, mid, 196 - rw, AL_LEFT, C_TEXT, F_M);
        if (rw) ui_text(it->right, 222 - rw, mid, rw, AL_LEFT, C_MUTED, F_XS);
        return false;
    }
    char when[32], line[64];
    const char *app = a.codex ? "Codex" : "Claude";
    int aw = ui_text_width(app, F_XS);
    agent_mark(a.state, 18, name_y + 4);
    if (sel) ui_text_marquee(a.name, 34, name_y, 188, C_TEXT, F_M, since, now);
    else ui_text(a.name, 34, name_y, 188, AL_LEFT, a.state == AGENT_IDLE ? C_MUTED : C_TEXT, F_M);
    state_since(&a, when, sizeof(when));
    snprintf(line, sizeof(line), "%s · %s", state_word(a.state), when);
    ui_text(line, 34, low, 188 - aw - 8, AL_LEFT, a.state == AGENT_ASK || a.state == AGENT_LIMIT ? C_HOT : C_MUTED, F_XS);
    ui_text(app, 222 - aw, low, aw, AL_LEFT, C_MUTED, F_XS);
    return sel && ui_text_width(a.name, F_M) > 188;
}

bool faces_draw_agents(uint32_t since, uint32_t now, bool fresh) {
    static int top, slid, bar;
    int n = g_ui.item_count;
    if (!ui_begin_bare()) return true;
    if (fresh) for (int i = 0; i < n; i++) if (s_reel.last && g_ui.items[i].key == s_reel.last) g_ui.sel = i;
    s_reel.keep = false;
    s_reel.last = 0;
    int sel = g_ui.sel;
    if (fresh) top = 0;
    if (sel < top) top = sel;
    if (sel >= top + LIST_ROWS) top = sel - LIST_ROWS + 1;
    if (top > n - LIST_ROWS) top = n > LIST_ROWS ? n - LIST_ROWS : 0;
    if (fresh) { slid = top * LIST_STEP; bar = sel * LIST_STEP; }
    ui_glide(&slid, top * LIST_STEP);
    ui_glide(&bar, sel * LIST_STEP);
    bool moving = slid != top * LIST_STEP || bar != sel * LIST_STEP;
    for (int i = slid / LIST_STEP; i < n && i * LIST_STEP < slid + LIST_ROWS * LIST_STEP; i++)
        moving |= draw_session_row(&g_ui.items[i], LIST_Y + i * LIST_STEP - slid, i == sel, since, now);
    int y0 = LIST_Y + bar - slid, y1 = y0 + LIST_STEP;
    if (y0 < LIST_Y) y0 = LIST_Y;
    if (y1 > LIST_FLOOR) y1 = LIST_FLOOR;
    if (y1 > y0) ui_select(0, y0, n > LIST_ROWS ? 226 : 240, y1 - y0, g_ui.items[sel].hot ? C_HOT : C_TEXT);
    ui_rect(0, 0, 240, LIST_Y, C_BG, 0);
    ui_rect(0, LIST_FLOOR, 240, SCREEN_BOTTOM - LIST_FLOOR, C_BG, 0);
    ui_title(ui_caps(T("Agents", "Agent")));
    if (n > LIST_ROWS) {
        int track = LIST_ROWS * LIST_STEP - 12, thumb = track * LIST_ROWS / n;
        ui_rect(231, LIST_Y + 6, 4, track, C_PANEL2, 0);
        ui_rect(231, LIST_Y + 6 + (track - thumb) * slid / ((n - LIST_ROWS) * LIST_STEP), 4, thumb, C_TEXT, 0);
    }
    ui_rect(18, LIST_FLOOR + 2, 204, 1, C_PANEL2, 0);
    draw_preview(&g_ui.items[sel], now - since > 250u);
    ui_legend_list();
    ui_end();
    return moving || now - since < 400u;
}

static void agent_scroll(int by) {
    int room = s_height - (s_floor - s_ceil);
    s_scroll += by;
    if (s_scroll > room) s_scroll = room;
    if (s_scroll < 0) s_scroll = 0;
}

static void pick_move(int by) {
    int view = UI_BODY_BOT - UI_BODY_TOP, next = s_pick.row + by;
    if (next < 0) {
        agent_scroll(-72);
        if (s_pick.y[0] + s_pick.h[0] - s_scroll > view) s_pick.row = -1;
        return;
    }
    if (next > s_detail.options) return;
    int below = s_pick.y[next] + s_pick.h[next] + 4 - view - s_scroll, above = s_scroll - s_pick.y[next];
    if (below > 72) { agent_scroll(72); return; }
    if (below > 0) agent_scroll(below);
    else if (above > 0) agent_scroll(-above);
    s_pick.row = next;
}

static bool alert_opens(void) {                            // a note that is here in full leads nowhere else
    size_t n = strlen(s_alert.text);
    return !s_alert_event && (!s_alert.note || (n > 3 && strcmp(s_alert.text + n - 3, "…") == 0));
}

static void draw_alert(uint32_t now) {
    if (!ui_begin_bare()) { s_draw_now = true; return; }
    int st = s_alert.who.state;
    uint32_t band = st == AGENT_ASK || s_alert_event || s_alert.note ? C_HOT : C_TEXT;
    int top = 168 + ui_glide(&s_slide, 0);                       // the band comes up from below
    ui_fx(0, 168);
    fx_dog(st == AGENT_ASK || s_alert_event || s_alert.note ? SP_NEEDS : st == AGENT_LIMIT ? SP_LIMIT : SP_DONE, now - s_enter_ms, 84, wait_left(s_alert.who.at));
    ui_rect(0, top, 240, 320 - top, band, 0);
    int f = ui_head_font(s_alert.who.name, 204), y = top + 6;
    y += ui_text_wrap(s_alert.who.name, 18, y, 204, f == F_M ? 2 : 1, AL_LEFT, C_INK, f);
    char sub[48], s[24];
    span(s_alert.secs, s, sizeof(s));
    if (s_alert_event) snprintf(sub, sizeof(sub), T("starts in %s", "%s后开始"), s);
    else if (st == AGENT_LIMIT) { char t[8]; hhmm(s_alert.who.at, t); snprintf(sub, sizeof(sub), T("no quota until %s", "额度用完，%s 恢复"), t); }
    else snprintf(sub, sizeof(sub), T("done after %s", "做完了，用了 %s"), s);
    if ((st != AGENT_ASK && !s_alert.note) || s_alert_event) {              // red and the exclamation mark say it, the question needs the room
        ui_text(sub, 18, y, 204, AL_LEFT, C_INK, F_M);
        y += 24;
    }
    int step = ui_font(F_M)->line_height + (ui_lang() ? 4 : 2), room = (top + 124 - y) / step;
    if (room > 0) ui_text_wrap(s_alert.text, 18, y, 204, room, AL_LEFT, C_INK, F_M);
    ui_text(!alert_opens() ? T("Any button closes this", "按任意键关闭") : T("OK: open, UP or DOWN: close", "确定键：打开，上下键：关闭"),
            24, top + 128, 192, AL_CENTER, C_INK, F_XS);
    ui_end();
}

// What the assistant sees of the Mac: a new picture is scanned in from the top, the cross glides to where it clicks.
static struct { int w, h, scan, x, y, tx, ty; uint32_t seq, picture, since, hit; uint8_t bits[LINK_EYE_BYTES]; } s_eye;

static bool eye_open(void) {
    link_eye_t e;
    return link_eye(&e) && e.w > 0;
}

static void draw_eye(uint32_t now) {
    link_eye_t e;
    uint32_t seq = link_eye(&e);
    int wide = (e.w + 7) / 8;
    if (e.w != s_eye.w || e.h != s_eye.h) {
        memset(&s_eye, 0, sizeof(s_eye));
        s_eye.w = e.w;
        s_eye.h = e.h;
        s_eye.x = e.w * 8;
        s_eye.y = e.h * 8;
        s_eye.tx = s_eye.ty = -1;
    }
    if (e.picture != s_eye.picture) { s_eye.picture = e.picture; s_eye.scan = 0; s_eye.since = now; }
    if (seq != s_eye.seq) { s_eye.seq = seq; s_eye.tx = e.x; s_eye.ty = e.y; s_eye.hit = 0; }
    int until = (int)(now - s_eye.since) * e.h / 380 + 1;
    for (; s_eye.scan < e.h && s_eye.scan < until; s_eye.scan++) {
        uint8_t row[15];
        if (link_eye_row(s_eye.scan, row)) memcpy(s_eye.bits + s_eye.scan * wide, row, (size_t)wide);
    }
    int x0 = (FX_W - e.w) / 2, y0 = 12 + (60 - e.h) / 2;
    ui_fx(0, 156);
    fx_box(x0 - 2, y0 - 2, e.w + 4, e.h + 4, FX_WHITE);
    fx_box(x0 - 1, y0 - 1, e.w + 2, e.h + 2, FX_NONE);
    for (int y = 0; y < e.h; y++) for (int x = 0; x < e.w; x++)
        if (s_eye.bits[y * wide + (x >> 3)] >> (7 - (x & 7)) & 1) fx_dot(x0 + x, y0 + y, FX_WHITE);
    if (s_eye.scan < e.h) { fx_box(x0, y0 + s_eye.scan, e.w, 2, FX_NONE); fx_box(x0, y0 + s_eye.scan, e.w, 1, FX_RED); }
    fx_box(56, y0 + e.h + 2, 8, 3, FX_WHITE);                                 // the foot of the screen
    fx_box(48, y0 + e.h + 5, 24, 1, FX_WHITE);
    if (s_eye.tx < 0) return;
    int gx = ui_glide(&s_eye.x, s_eye.tx * 16 + 8), gy = ui_glide(&s_eye.y, s_eye.ty * 16 + 8);
    int px = x0 + gx / 16, py = y0 + gy / 16;
    for (int k = -7; k <= 7; k++) {
        if (k > -3 && k < 3) continue;
        int hx = px + k, vy = py + k;
        if (hx >= x0 && hx < x0 + e.w) { fx_dot(hx, py - 1, FX_NONE); fx_dot(hx, py + 1, FX_NONE); fx_dot(hx, py, FX_RED); }
        if (vy >= y0 && vy < y0 + e.h) { fx_dot(px - 1, vy, FX_NONE); fx_dot(px + 1, vy, FX_NONE); fx_dot(px, vy, FX_RED); }
    }
    fx_dot(px, py, FX_RED);
    if (gx != s_eye.tx * 16 + 8 || gy != s_eye.ty * 16 + 8) return;
    if (!s_eye.hit) s_eye.hit = now | 1u;
    if (now - s_eye.hit < 420u) { fx_ping(px, py, 3 + (int)(now - s_eye.hit) / 38, FX_RED); fx_ping(px, py, 4 + (int)(now - s_eye.hit) / 38, FX_NONE); }
}

static void draw_working(uint32_t now) {
    if (!ui_begin_bare()) { s_draw_now = true; return; }
    int y = 160;
    if (eye_open()) draw_eye(now);
    else {
        ui_fx(0, 156);
        fx_wave(80, 66, now, NULL, FX_THINKS);
    }
    bool told = s_talk.said.heard[0];
    if (told) {
        int w = 204;
        if (s_talk.said.steps > 0) {
            char n[16];
            snprintf(n, sizeof(n), T("step %d", "第 %d 步"), s_talk.said.steps % 1000);
            int nw = ui_text_width(n, F_XS);
            ui_text(n, 222 - nw, y, nw, AL_LEFT, C_HOT, F_XS);
            w -= nw + 10;
        }
        ui_text(s_talk.said.heard, 18, y, w, AL_LEFT, C_MUTED, F_XS);
        y += 24;
    }
    const char *how = s_talk.said.how;
    const char *step = !told ? T("Working out what you said", "正在听懂你说的") : strcmp(how, "step") == 0 ? s_talk.said.text : T("Thinking", "正在想");
    ui_text_wrap(step, 18, y, 204, 4, AL_LEFT, C_TEXT, F_M);
    ui_text(T("UP or DOWN stops it", "按上下键停止"), 16, 278, 208, AL_CENTER, C_MUTED, F_XS);
    ui_text(T("Hold OK to say more", "按住确定键接着说"), 16, 295, 208, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static int lines_of(const char *txt, int font, int w) {
    int n = 0;
    for (const char *p = txt; *p; n++) {
        p += ui_line_break(p, font, w);
        while (*p == ' ' || *p == '\n') p++;
    }
    return n;
}

// The whole command is shown, or it is not asked about.
typedef struct { const char *name, *why, *cmd; int floor; } command_t;     // name: the session that asks, or NULL

static int may_band(const command_t *c) { return (c->name ? 72 : 52) + (lines_of(c->why, F_M, 204) > 1 ? 2 : 1) * (ui_font(F_M)->line_height + 4); }

static bool command_font(const command_t *c, int *font) {
    for (*font = F_S; ; *font = F_XS) {
        if (lines_of(c->cmd, *font, 200) * (ui_font(*font)->line_height + 2) <= c->floor - 7 - may_band(c)) return true;
        if (*font == F_XS) return false;
    }
}

static void draw_command(const command_t *c) {
    int font, y = may_band(c) + 8;
    (void)command_font(c, &font);
    int step = ui_font(font)->line_height + 2;
    ui_text_wrap(c->why, 18, c->name ? 68 : 48, 204, 2, AL_LEFT, C_INK, F_M);
    for (const char *p = c->cmd; *p; y += step) {
        size_t len = ui_line_break(p, font, 200);
        char buf[140];
        ui_utf8_copy(buf, len + 1 < sizeof(buf) ? len + 1 : sizeof(buf), p);
        for (char *q = buf; *q; q++) if (*q == '\n') *q = ' ';
        ui_text(buf, 18, y, 206, AL_LEFT, C_TEXT, font);
        p += len;
        while (*p == ' ' || *p == '\n') p++;
    }
    ui_rect(18, c->floor, 204, 1, C_PANEL2, 0);
}

static command_t assistant_command(void) { return (command_t){ NULL, s_talk.said.text, s_talk.said.cmd, 283 }; }
static command_t agent_command(void) { return (command_t){ s_who.name, s_detail.ask, s_detail.text, 264 }; }

static bool allow_fits(void) {
    int font;
    command_t c = agent_command();
    return command_font(&c, &font);
}

static void draw_allow(void) {
    command_t c = agent_command();
    if (!ui_begin_bare()) { s_draw_now = true; return; }
    ui_rect(0, 0, 240, may_band(&c), C_HOT, 0);
    ui_text(c.name, 18, 6, 204, AL_LEFT, C_INK, F_XS);
    ui_head(ui_caps(BIG("Allow this?", "允许吗")), 18, 45, 204, C_INK);
    draw_command(&c);
    ui_text(T("OK: allow", "确定键：允许"), 22, 271, 94, AL_LEFT, C_TEXT, F_XS);
    ui_text(T("DOWN: refuse", "下键：拒绝"), 114, 271, 104, AL_RIGHT, C_TEXT, F_XS);
    ui_text(T("UP: later", "上键：先不管"), 22, 292, 80, AL_LEFT, C_MUTED, F_XS);
    ui_text(T("Hold OK: speak", "按住确定键：说话"), 98, 292, 120, AL_RIGHT, C_MUTED, F_XS);
    ui_end();
}

static void draw_may(uint32_t now) {
    command_t c = assistant_command();
    if (!ui_begin_bare()) { s_draw_now = true; return; }
    int band = may_band(&c);
    ui_rect(0, 0, 240, band, C_HOT, 0);
    ui_head(ui_caps(BIG("Run this?", "要运行吗")), 18, 26, 160, C_INK);
    char left[8];
    uint32_t gone = (now - s_talk.since) / 1000u;
    snprintf(left, sizeof(left), "%u", (unsigned)(gone < 60u ? 60u - gone : 0u));
    ui_text(left, 178, 26 - ui_font(F_LB)->line_height / 2, 44, AL_RIGHT, C_INK, F_LB);
    draw_command(&c);
    ui_text(T("OK: run it", "确定键：运行"), 22, 290, 94, AL_LEFT, C_TEXT, F_XS);
    ui_text(T("UP or DOWN: no", "上下键：不运行"), 114, 290, 104, AL_RIGHT, C_TEXT, F_XS);
    ui_end();
}

// The badge speaks: its voice moves in the room between the text and the legend.
static void draw_voice(int top, uint32_t now) {
    uint8_t level[SPEC_BANDS];
    int high = (UI_BODY_BOT - top) / 2;
    audio_kit_spectrum(level);
    ui_fx(top, UI_BODY_BOT);
    fx_wave(top + high, high > 80 ? 80 : high, now, level, FX_HEARS);
}

static void draw_answer(uint32_t now) {
    if (!ui_begin(ui_caps(T("Answer", "回答")))) { s_draw_now = true; return; }
    bool aloud = audio_kit_saying();
    s_floor = aloud ? UI_BODY_BOT - VOICE_H : UI_BODY_BOT;
    if (!aloud) agent_scroll(0);                        // the page has just become longer
    int y = UI_BODY_TOP + 2 - ui_glide(&s_shown, s_scroll);
    reveal(s_talk.done_ms, now);
    if (s_talk.said.heard[0]) y = flow(s_talk.said.heard, y, F_XS, C_MUTED) + 8;
    y = flow(s_talk.said.text, y, F_M, C_TEXT);
    s_height = y + s_shown - UI_BODY_TOP;
    if (aloud) {
        draw_voice(y < s_floor ? y : s_floor, now);
    }
    scroll_legend(aloud ? T("Quiet", "别念了") : s_talk.said.page >= 0 ? T("Open", "打开") : T("Close", "关闭"));
    ui_text(T("Hold OK to say more", "按住确定键接着说"), 18, 293, 204, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static void draw_check(uint32_t now) {
    if (!ui_begin(ui_caps(T("Send this?", "这样回答？")))) { s_draw_now = true; return; }
    reveal(s_talk.done_ms, now);
    int y = flow(s_talk.said.text, UI_BODY_TOP + 6 - ui_glide(&s_shown, s_scroll), F_M, C_TEXT);
    s_height = y + s_shown - UI_BODY_TOP;
    scroll_legend(T("Send", "发送"));
    ui_text(T("Hold OK to say it again", "按住确定键重说"), 14, 293, 212, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static void draw_written(uint32_t now) {
    if (!ui_begin_bare()) { s_draw_now = true; return; }
    bool copied = strcmp(s_talk.said.how, "copied") == 0, later = strcmp(s_talk.said.how, "later") == 0;
    if (later) snprintf(s_talk.said.text, sizeof(s_talk.said.text), "%s", T("That session is closed. Codex reads it when you open it again.", "这个会话没有打开。下次打开时，Codex 会读到。"));
    bool few = lines_of(s_talk.said.text, F_M, 204) <= 3;
    int y = few ? 172 : 14;
    if (few) { ui_fx(0, 166); fx_dog(SP_DONE, now - s_talk.done_ms, 82, 0); }
    ui_text(later ? T("Kept for later", "先存着") : s_talk.reply ? T("Sent", "已发送") : s_talk.note ? T("Saved as a note", "已记下") : copied ? T("Copied: cmd+v", "已复制 cmd+v") : T("Typed", "已输入"),
            18, y, 204, AL_LEFT, C_TEXT, F_LB);
    ui_text_wrap(s_talk.said.text, 18, y + 38, 204, few ? 3 : 11, AL_LEFT, C_TEXT, F_M);
    ui_text(T("Any button closes this", "按任意键关闭"), 30, 296, 180, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static const char *what_failed(const char *how, const char **why) {
    if (strcmp(how, "silence") == 0) { *why = T("Hold OK while you speak, about a hand away.", "说话时一直按住确定键，离嘴一掌远。"); return BIG("Heard nothing", "没听清"); }
    if (strcmp(how, "model") == 0) { *why = T("Run keybox hub on the Mac: it says how to get it.", "在 Mac 上看 keybox hub 的提示，按提示下载。"); return BIG("No model", "缺语音模型"); }
    if (strcmp(how, "link") == 0) { *why = T("Run keybox hub on the Mac, on the same Wi-Fi or by cable.", "在 Mac 上运行 keybox hub，用同一个 Wi-Fi 或数据线。"); return BIG("No Mac", "没连上 Mac"); }
    if (strcmp(how, "key") == 0) { *why = T("The assistant's API key does not work. On the Mac run: keybox ai", "语音助手的 API 密钥用不了。在 Mac 上运行：keybox ai"); return BIG("Key refused", "密钥无效"); }
    if (strcmp(how, "credit") == 0) { *why = T("Add credit to the account of your API key and try again.", "给 API 密钥所属的账户充值后再试。"); return BIG("No credit", "余额不足"); }
    if (strcmp(how, "busy") == 0) { *why = T("Try again in a minute.", "过一分钟再试。"); return BIG("Model busy", "模型正忙"); }
    if (strcmp(how, "net") == 0) { *why = T("The Mac could not reach the model. Try again.", "Mac 连不上模型服务，请再试一次。"); return BIG("No internet", "Mac 没有网络"); }
    if (strcmp(how, "gone") == 0) { *why = T("It was answered on the Mac, or the session has ended.", "已经在 Mac 上回答了，或者会话已经结束。"); return BIG("Too late", "晚了一步"); }
    *why = s_talk.sending ? T("Your answer did not get through. Try again.", "回答没有送到，请再试一次。") : s_talk.ask ? T("The assistant got stuck. Try again.", "助手没能完成，请再试一次。") : T("The Mac could not write it down. Try again.", "Mac 没能转成文字，请再试一次。");
    return BIG("Did not work", "没有成功");
}

static void draw_talk(uint32_t now) {
    if (s_talk.ask && s_talk.state == TALK_WAIT) { draw_working(now); return; }
    if (s_talk.state == TALK_MAY) { draw_may(now); return; }
    if (s_talk.state == TALK_CHECK) { draw_check(now); return; }
    if (s_talk.state == TALK_DONE && (s_talk.partly || strcmp(s_talk.said.how, "done") == 0)) { draw_answer(now); return; }
    if (s_talk.state == TALK_DONE) { draw_written(now); return; }

    const char *why = "", *head = s_talk.state == TALK_ON ? BIG("Listening", "在听") : s_talk.sending ? BIG("Sending", "正在发送") : s_talk.state == TALK_WAIT ? BIG("Writing", "转成文字") : BIG("Wait", "稍等");
    bool failed = s_talk.state == TALK_FAIL, silent = failed && strcmp(s_talk.said.how, "silence") == 0;
    if (failed) head = what_failed(s_talk.said.how, &why);
    bool listens = s_talk.state <= TALK_ON;

    if (!ui_begin_bare()) { s_draw_now = true; return; }
    ui_fx(0, 200);
    if (listens) {
        uint8_t level[SPEC_BANDS];
        audio_kit_spectrum(level);
        fx_wave(112, 84, now, level, FX_HEARS);
    } else if (failed && !silent) fx_dog(SP_OFFLINE, now, 88, 0);
    else fx_wave(112, 84, now, NULL, silent ? FX_RESTS : FX_THINKS);
    int cy = failed ? 203 : 218;
    if (!failed) {                                       // for whom these words are
        char whom[100];
        snprintf(whom, sizeof(whom), T("To %s", "对 %s 说"), s_who.name);
        ui_text(s_talk.reply ? whom : s_talk.ask ? T("To the assistant", "对助手说") : s_talk.note ? T("A note", "记一条笔记") : T("Typed on the Mac", "在 Mac 上打字"),
                30, 12, 180, AL_CENTER, C_MUTED, F_XS);
    }
    ui_head_mid(ui_caps(head), cy, 208, failed ? C_HOT : C_TEXT);
    if (failed) ui_text_wrap(why, 18, 227, 204, 3, AL_CENTER, C_TEXT, F_M);
    else if (s_talk.state == TALK_ON) {
        char t[12];
        uint32_t s = (now - s_talk.since) / 1000u;
        snprintf(t, sizeof(t), "%u:%02u", (unsigned)(s / 60u), (unsigned)(s % 60u));
        ui_text(t, 60, 244, 120, AL_CENTER, C_TEXT, F_LB);
    }
    const char *foot = failed ? T("Any button closes this", "按任意键关闭") : s_talk.state == TALK_WAIT ? T("UP or DOWN cancels", "上下键取消")
                     : s_talk.held ? T("Let go when you are done", "说完松开") : T("OK: done, UP or DOWN: cancel", "说完按确定键，上下键取消");
    ui_text(foot, 20, 292, 200, AL_CENTER, C_MUTED, F_XS);
    ui_end();
}

static void draw_pass_page(void) {
    static char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    if (!ui_begin(name)) { s_draw_now = true; return; }
    const char *shown = strncmp(link, "https://", 8) == 0 ? link + 8 : link;
    ui_qr_plate(24, 61, 192);
    ui_text(shown, 18, 269, 204, AL_CENTER, C_TEXT, F_S);
    ui_text(T("Hold OK to go back", "长按确定键返回"), 40, 294, 160, AL_CENTER, C_MUTED, F_XS);
    ui_floor(284);
    ui_end();
    ui_qr_show(link, 24, 61, 192);
}

static void draw(uint32_t now) {
    s_draw_now = false;
    s_draw_ms = now;
    if (s_page == PG_AGENT) draw_agent(now);
    else if (s_page == PG_ALERT) draw_alert(now);
    else if (s_page == PG_TALK) draw_talk(now);
    else if (s_page == PG_PASS) draw_pass_page();
}

static void talk_fail(const char *how) {
    s_talk.state = TALK_FAIL;
    s_talk.partly = false;
    snprintf(s_talk.said.how, sizeof(s_talk.said.how), "%s", how);
    s_talk.since = clock_ms();
    s_draw_now = true;
}

static void talk_finish(bool drop) {
    bool heard = s_talk.state == TALK_ON;
    audio_kit_mic_close();                  // first, so that the last word is sent too
    bool sent = link_talk_stop(drop || !heard);
    if (drop) return;
    if (!heard && s_talk.more) { s_talk.state = TALK_WAIT; s_talk.news_ms = clock_ms(); s_draw_now = true; return; }
    if (!heard) { talk_fail("silence"); return; }
    if (!sent) { talk_fail("link"); return; }
    s_talk.state = TALK_WAIT;
    s_talk.since = s_talk.news_ms = clock_ms();
    link_said_t last;                       // said about the request before this one, except for a question which still waits
    uint32_t seq = link_said(&last);
    if (strcmp(last.how, "may") != 0) s_talk.seq = seq;
    s_draw_now = true;
}

static void talk_open_page(void) {
    int page = s_talk.said.page, param = s_talk.said.param;
    s_talk.state = TALK_DONE;
    ui_go_back();
    if (page > 0) ui_open_from_item(page, param);
    else ui_go_home();
}

static void talk_hears(uint32_t now) {
    const char *how = s_talk.said.how;
    bool goes_on = s_talk.partly && strcmp(how, "done") == 0;
    s_talk.partly = strcmp(how, "part") == 0;
    s_talk.since = s_talk.news_ms = now;
    if (!goes_on && !(s_talk.partly && s_talk.state == TALK_DONE)) { s_talk.done_ms = now; s_scroll = s_shown = 0; }
    s_draw_now = true;
    if (!s_talk.said.ok) s_talk.state = TALK_FAIL;
    else if (strcmp(how, "go") == 0) talk_open_page();
    else if (strcmp(how, "heard") == 0 || strcmp(how, "step") == 0) s_talk.state = TALK_WAIT;
    else if (strcmp(how, "may") == 0) {
        int font;
        command_t c = assistant_command();
        if (s_talk.said.n && command_font(&c, &font)) { s_talk.state = TALK_MAY; (void)audio_kit_chime(1); }
        else (void)link_may(s_talk.said.n, false, false);
    } else if (strcmp(how, "check") == 0) {
        s_talk.state = TALK_CHECK;
        s_scroll = s_shown = 0;
    } else s_talk.state = TALK_DONE;
    if (s_talk.state >= TALK_DONE) link_eye_forget();
}

bool face_live_owns(int page) { return page >= PG_AGENT && page <= PG_PASS; }
bool face_live_talking(void) { return s_page == PG_TALK; }
bool face_live_asking(void) { return s_page == PG_TALK && s_talk.ask && (s_talk.state == TALK_WAIT || s_talk.state == TALK_MAY); }
int faces_talk_flags(void) { return TALK_HELD | (link_can_ask() ? TALK_ASK : home_face(g_ui.sel) == FACE_TODAY ? TALK_NOTE : 0); }

bool face_live_reply(void) {
    if (s_page != PG_AGENT || !s_detail_seq || !s_detail.n) return false;
    ui_open_from_item(PG_TALK, TALK_HELD | TALK_REPLY);
    return true;
}

bool face_live_talk_on(void) {
    if (s_talk.reply && !s_talk.sending && s_talk.state >= TALK_CHECK) { face_live_enter(PG_TALK, TALK_HELD | TALK_REPLY); return true; }
    if (!s_talk.ask || s_talk.state < TALK_WAIT) return false;
    if (s_talk.state == TALK_MAY) (void)link_may(s_talk.said.n, false, true);     // it is told something else instead
    face_live_enter(PG_TALK, TALK_HELD | TALK_ASK | (s_talk.state < TALK_DONE ? TALK_MORE : 0));
    return true;
}

void face_live_enter(int page, int param) {
    uint32_t now = clock_ms();
    s_page = page;
    s_enter_ms = now;
    s_ceil = UI_BODY_TOP;
    if (page == PG_AGENT) {
        s_scroll = s_height = s_shown = 0;
        s_detail_seq = 0;
        s_answer.n = 0;
        s_menu.open = false;
        s_aloud.since = 0;
        reel_start();
        memset(&s_pick, 0, sizeof(s_pick));
        memset(&s_who, 0, sizeof(s_who));
        if (!find_agent((uint32_t)param, &s_who) && agent_key(s_alert.who.id) == (uint32_t)param) s_who = s_alert.who;
        if (link_detail(s_who.id, &s_detail)) s_detail_seq = link_details();        // known from the list already
        (void)link_ask_detail(s_who.id, false);
    } else if (page == PG_TALK) {
        link_said_t before = s_talk.said;
        memset(&s_talk, 0, sizeof(s_talk));
        s_talk.more = param & TALK_MORE;
        if (s_talk.more) memcpy(s_talk.said.heard, before.heard, sizeof(before.heard));
        s_talk.note = param & TALK_NOTE;
        s_talk.ask = param & TALK_ASK;
        s_talk.held = param & TALK_HELD;
        s_talk.reply = param & TALK_REPLY ? s_detail.n : 0;
        s_talk.said.page = -1;
        s_scroll = s_height = s_shown = 0;
        s_talk.since = now;
        fx_wave_start();
        s_floor = UI_BODY_BOT;
        s_reel.keep = true;
        if (!(param & TALK_MORE)) link_eye_forget();
        s_talk.eyes = link_eye(NULL);
        s_talk.seq = link_said(NULL);
        if (link_kind() == LINK_NONE || !link_talk_start(s_talk.reply ? TALK_TO_REPLY : s_talk.ask ? TALK_TO_ASK : s_talk.note ? TALK_TO_NOTE : TALK_TO_TYPE, s_talk.reply,
                                                              s_talk.ask && store_say() && store_volume())) talk_fail("link");
        else audio_kit_mic_open();
    } else if (page == PG_ALERT) s_slide = 150;
    draw(now);
}

void face_live_leave(void) {
    int page = s_page;
    s_page = 0;
    if (page == PG_TALK && s_talk.state <= TALK_ON) talk_finish(true);
    else if (page == PG_TALK && s_talk.state <= TALK_MAY) (void)link_talk_stop(true);
    if (page == PG_TALK) { link_eye_forget(); link_voice_stop(); s_floor = UI_BODY_BOT; }
    if (page == PG_PASS) ui_qr_hide();
    if (page == PG_AGENT) { if (reads_aloud()) link_voice_stop(); s_aloud.since = 0; link_detail_done(); s_reel.last = (uint32_t)g_ui.param; s_ceil = UI_BODY_TOP; s_floor = UI_BODY_BOT; }
}

static void answer_goes(bool sent) {
    s_answer.since = clock_ms();
    if (sent) return;
    s_answer.n = s_answer.act = 0;
    ui_toast(T("No Mac", "没连上 Mac"), true, clock_ms());
}

static void agent_answers(int choice) {
    if (clock_ms() - s_detail_ms < 600u) return;                        // a press meant for the screen before
    memset(&s_answer, 0, sizeof(s_answer));
    s_answer.seen = link_replied(NULL);
    s_answer.n = s_detail.n;
    s_answer.may = s_detail.reply == REPLY_MAY;
    s_answer.yes = choice > 0;
    answer_goes(link_reply(s_detail.n, choice));
}

static void agent_told(int what) {
    static const Tr K[] = { { "Yes, go ahead.", "可以，就这么做。" }, { "You decide, then go on.", "你来定，然后继续。" }, { "Go on.", "继续。" },
                            { "Check once more that all of it works, and fix what does not.", "再检查一遍是不是都好用，不对的就修好。" } };
    memset(&s_answer, 0, sizeof(s_answer));
    s_answer.seen = link_replied(NULL);
    s_answer.n = s_detail.n;
    s_answer.words = true;
    ui_toast(T("Sending", "正在发送"), false, clock_ms());
    answer_goes(link_reply_words(s_detail.n, tr(K[what])));
}

static void agent_act(int act) {
    memset(&s_answer, 0, sizeof(s_answer));
    s_answer.seen = link_replied(NULL);
    s_answer.act = act + 1;
    if (act == ACT_READ) { s_aloud.since = clock_ms(); s_aloud.began = false; fx_wave_start(); }
    answer_goes(link_act(s_who.id, act));
}

static void menu_key(int kind, int btn) {
    if (kind != KB_ACT_TAP) return;
    if (btn != KB_BTN_OK) {
        s_menu.row = (s_menu.row + (btn == KB_BTN_UP ? s_menu.n - 1 : 1)) % s_menu.n;
        s_menu.sure = false;
        return;
    }
    int what = s_menu.what[s_menu.row];
    if (what == DO_STOP && !s_menu.sure) { s_menu.sure = true; return; }
    s_menu.open = false;
    if (what <= DO_AGAIN) agent_told(what);
    else if (what == DO_SPEAK) ui_open_from_item(PG_TALK, TALK_REPLY);
    else if (what == DO_TYPE) ui_open_from_item(PG_TALK, 0);
    else if (what != DO_CLOSE) agent_act(what == DO_READ ? ACT_READ : what == DO_SHOW ? ACT_SHOW : ACT_STOP);
}

bool face_live_back(void) {
    if (s_page != PG_AGENT || !s_menu.open) return false;
    s_menu.open = false;
    s_draw_now = true;
    return true;
}

static bool agent_answer_key(int kind, int btn) {
    bool may = asks(REPLY_MAY);
    if (!may && !asks(REPLY_PICK)) return false;
    if (s_answer.n || kind != KB_ACT_TAP) return true;
    if (!may && btn != KB_BTN_OK) pick_move(btn == KB_BTN_UP ? -1 : 1);
    else if (may ? btn == KB_BTN_UP : s_pick.row == s_detail.options) ui_go_back();
    else if (may) agent_answers(btn == KB_BTN_OK);
    else if (s_pick.row >= 0) agent_answers(s_pick.row);
    return true;
}

static void agent_answered(uint32_t now) {
    bool ok = false;
    int act = s_answer.act - 1;
    if (link_replied(&ok) == s_answer.seen) {
        if (now - s_answer.since < (s_answer.words || act == ACT_STOP ? 15000u : 6000u)) return;
        s_aloud.since = 0;
        ui_toast(T("The Mac did not answer", "Mac 没有回应"), true, now);
    } else if (act >= 0) {
        if (!ok) { s_aloud.since = 0; ui_toast(T("That did not work", "没有成功"), true, now); }
        else if (act == ACT_SHOW) ui_toast(T("It is on the Mac's screen", "已在 Mac 上打开"), false, now);
        else if (act == ACT_STOP) ui_toast(T("Stopped", "已停下"), false, now);
        s_answer.act = 0;
        if (ok && act == ACT_STOP) ui_go_back();
        return;
    } else if (ok && s_answer.words) {
        ui_toast(T("Sent", "已发送"), false, now);
    } else if (!ok) ui_toast(T("Too late, it was answered already", "晚了一步，已经回答过了"), true, now);
    else {
        bool more = s_detail.reply == REPLY_PICK && s_detail.n != s_answer.n;
        if (!more) ui_toast(!s_answer.may ? T("Sent", "已发送") : s_answer.yes ? T("Allowed", "已允许") : T("Refused", "已拒绝"), false, now);
        s_answer.n = 0;
        if (!more) ui_go_back();
        return;
    }
    s_answer.n = s_answer.act = 0;
}

void face_live_key(int kind, int btn) {
    s_draw_now = true;
    if (s_page == PG_AGENT) {
        static uint32_t scrolled;                        // quick presses end at the end of the text, not in another session
        uint32_t now = clock_ms();
        if (s_menu.open) { menu_key(kind, btn); return; }
        if (kind == KB_ACT_LONG && btn != KB_BTN_OK && !s_answer.n) { agent_flip(btn == KB_BTN_UP ? -1 : 1); return; }
        if (agent_answer_key(kind, btn)) return;
        if (kind != KB_ACT_TAP) return;
        if (btn == KB_BTN_OK) {
            if (reads_aloud()) { link_voice_stop(); s_aloud.since = 0; }
            else if (s_detail_seq && !s_answer.n && !s_answer.act) menu_open();
            return;
        }
        int before = s_scroll;
        agent_scroll(btn == KB_BTN_UP ? -72 : 72);
        if (s_scroll != before) scrolled = now;
        else if (now - scrolled < 500u) return;
        else if (btn == KB_BTN_UP) ui_go_back();
        else agent_flip(1);
    } else if (s_page == PG_ALERT) {
        if (kind != KB_ACT_TAP) return;
        uint32_t key = agent_key(s_alert.who.id);
        bool read = btn == KB_BTN_OK && alert_opens();
        ui_go_back();
        if (read) ui_open_from_item(PG_AGENT, (int)key);
    } else if (s_page == PG_TALK) {
        if (s_talk.state <= TALK_ON) {
            if (kind == KB_ACT_RELEASE ? s_talk.held : (kind == KB_ACT_TAP && btn == KB_BTN_OK)) talk_finish(false);
            else if (kind == KB_ACT_TAP) ui_go_back();
        } else if (kind != KB_ACT_TAP) {
            return;
        } else if (s_talk.state == TALK_MAY) {
            if (clock_ms() - s_talk.since < 500u) return;               // a press meant for the screen before
            (void)link_may(s_talk.said.n, btn == KB_BTN_OK, true);
            s_talk.state = TALK_WAIT;
            s_talk.said.how[0] = 0;
            s_talk.since = s_talk.news_ms = clock_ms();
        } else if (s_talk.state == TALK_CHECK && btn == KB_BTN_OK) {
            if (clock_ms() - s_talk.since < 500u) return;
            s_talk.sending = true;
            s_talk.state = TALK_WAIT;
            s_talk.since = s_talk.news_ms = clock_ms();
            if (!link_reply_spoken(s_talk.reply)) talk_fail("link");
        } else if ((s_talk.state == TALK_DONE || s_talk.state == TALK_CHECK) && btn != KB_BTN_OK && s_height > s_floor - UI_BODY_TOP) {
            agent_scroll(btn == KB_BTN_UP ? -72 : 72);
            s_talk.since = clock_ms();
        } else if (s_talk.state == TALK_DONE && btn == KB_BTN_OK && audio_kit_saying()) {
            link_voice_stop();
            s_talk.since = clock_ms();
        } else if (s_talk.state == TALK_DONE && btn == KB_BTN_OK && s_talk.said.page >= 0) {
            talk_open_page();
        } else if (s_talk.state != TALK_WAIT || btn != KB_BTN_OK) ui_go_back();
    }
}

static void take_new_detail(uint32_t seq, uint32_t now) {
    int n = s_detail.n;
    if (!link_detail(s_who.id, &s_detail)) return;
    if (!s_detail_seq || s_detail.n != n) {
        s_scroll = s_shown = 0;
        memset(&s_pick, 0, sizeof(s_pick));
        s_detail_ms = now;
    }
    s_detail_seq = seq;
    s_draw_now = true;
}

void face_live_tick(uint32_t now) {
    if (s_page == PG_AGENT) {
        uint32_t seq = link_details();
        if (seq != s_detail_seq) take_new_detail(seq, now);
        if (s_answer.n || s_answer.act) { agent_answered(now); if (s_page != PG_AGENT) return; }
        if (audio_kit_saying()) { s_aloud.began = true; g_ui.last_activity_ms = now; }
        else if (s_aloud.since && (s_aloud.began || now - s_aloud.since > VOICE_WAIT_MS)) {
            if (!s_aloud.began) { link_voice_stop(); ui_toast(T("The voice did not come", "没能念出来"), true, now); }
            s_aloud.since = 0;
        }
    } else if (s_page == PG_ALERT) {
        static uint8_t told;
        uint32_t here = now - s_enter_ms;
        if (here > (s_alert.note ? NOTE_MS : ALERT_MS)) { ui_go_back(); return; }
        int due = here > 75000u ? 2 : here > 25000u ? 1 : 0;
        if (due > told && s_alert.note) { ui_wake(); (void)audio_kit_chime(3); }
        told = (uint8_t)due;
    } else if (s_page == PG_TALK) {
        g_ui.last_activity_ms = now;
        if (s_talk.state == TALK_START && audio_kit_mic_running()) { s_talk.state = TALK_ON; s_talk.since = now; }
        else if (s_talk.state <= TALK_ON && link_kind() == LINK_NONE) { audio_kit_mic_close(); talk_fail("link"); }
        else if (s_talk.state == TALK_START && now - s_talk.since > 2500u) { audio_kit_mic_close(); talk_fail("failed"); }
        else if (s_talk.state == TALK_ON && now - s_talk.since > 118000u) talk_finish(false);
        else if (s_talk.state == TALK_WAIT || s_talk.state == TALK_MAY || s_talk.partly) {
            uint32_t seq = link_said(&s_talk.said), eyes = link_eye(NULL);
            if (eyes != s_talk.eyes) { s_talk.eyes = eyes; s_talk.news_ms = now; }
            if (seq != s_talk.seq) {
                s_talk.seq = seq;
                talk_hears(now);
                if (s_page != PG_TALK) return;
            } else if (now - s_talk.news_ms > (!s_talk.ask ? 60000u : s_talk.state == TALK_MAY ? 80000u : QUIET_MS)) {
                (void)link_talk_stop(true);
                talk_fail("failed");
            }
        } else if (s_talk.state == TALK_CHECK && now - s_talk.since > 120000u) { ui_go_back(); return;
        } else if (audio_kit_saying()) s_talk.since = now;
        else if (s_talk.state >= TALK_DONE && now - s_talk.since > (s_talk.ask && s_talk.state == TALK_DONE ? 60000u : 9000u)) { ui_go_back(); return; }
    }
    int y0, y1;
    uint32_t every = ui_is_dimmed() ? 1000u : fx_wave_rows(&y0, &y1) ? 28u : 40u;
    if (s_page && s_page != PG_PASS && (s_draw_now || now - s_draw_ms >= every)) draw(now);
}

// ---------- interruptions ----------

bool ui_is_busy(void) {
    int pg = g_ui.page;
    return keys_live_owns(pg) || pg == PG_SSH_ASK || senses_live_busy() || pg == PG_TALK || pg == PG_PHONE_SETUP || pg == PG_CONFIRM || (pg != PG_ALERT && lab_live_owns(pg) && lab_live_keeps_screen_on());
}

static void interrupt(uint32_t now) {
    ui_wake();
    (void)audio_kit_chime(s_alert.who.state == AGENT_ASK || s_alert_event || s_alert.note ? 3 : 1);
    if (ui_is_busy()) {
        char msg[96], name[52];
        ui_utf8_copy(name, sizeof(name), s_alert.who.name);
        snprintf(msg, sizeof(msg), s_alert_event ? T("Soon: %s", "快开始了：%s") : s_alert.who.state == AGENT_ASK ? T("%s asks you", "%s 在等你")
                 : s_alert.who.state == AGENT_LIMIT ? T("%s is out of quota", "%s 额度用完") : T("%s is done", "%s 做完了"), name);
        ui_toast(s_alert.note ? s_alert.text : msg, s_alert.who.state == AGENT_ASK, now);
        return;
    }
    if (g_ui.page == PG_ALERT) { s_enter_ms = now; s_slide = 150; s_draw_now = true; return; }
    ui_open_from_item(PG_ALERT, 0);
}

void faces_background_tick(uint32_t now) {
    assistant_tick(now);
    static uint32_t looked;
    uint32_t seq = link_alert(NULL);
    int want = store_alerts();
    if (seq != s_alert_seen) {
        static link_alert_t a;
        s_alert_seen = link_alert(&a);
        bool ask = a.who.state == AGENT_ASK;
        if (a.note || (want != ALERTS_OFF && (ask || (want == ALERTS_ALL && a.secs >= LONG_TURN_S)))) {
            s_alert = a;
            s_alert_event = false;
            interrupt(now);
        }
    }
    if (now - looked < 1000u || !clock_ok()) return;
    looked = now;
    static link_today_t d;
    if (want == ALERTS_OFF || !link_today(&d) || !d.count) return;
    uint32_t t = (uint32_t)time(NULL);
    for (int i = 0; i < d.count; i++) {
        if (d.event[i].at <= t || d.event[i].at - t > SOON_S || d.event[i].at <= s_event_told) continue;
        s_event_told = d.event[i].at;
        memset(&s_alert, 0, sizeof(s_alert));
        snprintf(s_alert.who.name, sizeof(s_alert.who.name), "%s", d.event[i].name);
        snprintf(s_alert.text, sizeof(s_alert.text), "%s", d.event[i].where);
        s_alert.who.state = AGENT_DONE;
        s_alert.secs = d.event[i].at - t + 59u;
        s_alert_event = true;
        interrupt(now);
        return;
    }
}
