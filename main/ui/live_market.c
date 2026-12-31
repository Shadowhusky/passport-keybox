// Money at a glance: the holdings at Trading 212 and the prices of a watchlist. The hub on the Mac asks for them.
#include "ui_core.h"
#include "ui_live_api.h"
#include "kb_input.h"
#include "mac_link.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EVERY_MS = 2000, DIMMED_MS = 15000, REST_MS = 1500, ANSWER_MS = 12000, MOVED_MS = 900 };
enum { HELD, WATCHED };
enum { TOP = 44, FLOOR = 284, STEP = 40, TOTAL_H = 80, WORDS_H = 176 };
enum { GO_ON, NO_MAC, NO_ANSWER };

typedef struct {
    link_market_t m;
    link_quote_t row;
    link_quote1_t one;
    int tab, sel, trouble;
    uint32_t key, open;                     // of the selected row, and of the one that fills the screen; 0 = none
    int slid, bar;
    uint32_t asked, since, seq, used;
    bool waits, fresh, hidden, draw_now;
} market_t;
static market_t *s_mk;

static bool ready(void) { return s_mk->m.tab == s_mk->tab && s_mk->m.state != MARKET_UNKNOWN; }
static int quotes(void) { return ready() && s_mk->m.has ? s_mk->m.count : 0; }
static int rows(void) { return !ready() ? 0 : quotes() + (s_mk->tab == HELD && s_mk->m.has ? 2 : 1); }      // and the way to the other list, and the cover
static int head_h(void) { return !ready() || !s_mk->m.has ? WORDS_H : s_mk->tab == HELD ? TOTAL_H : 0; }

static void ask(uint32_t now) {
    s_mk->asked = now;
    if (!s_mk->waits) { s_mk->waits = true; s_mk->since = now; }
    s_mk->trouble = link_market_ask(s_mk->tab, s_mk->open) ? s_mk->trouble : NO_MAC;
}

static void show_tab(int tab, uint32_t now) {
    s_mk->tab = tab;
    s_mk->sel = 0;
    s_mk->key = s_mk->open = 0;
    s_mk->fresh = s_mk->draw_now = true;
    s_mk->waits = false;
    link_market_open();
    s_mk->m = (link_market_t){0};
    ask(now);
}

static bool start(int tab, uint32_t now) {
    bool there = s_mk && s_mk->tab == tab;
    if (!s_mk && !(s_mk = calloc(1, sizeof(*s_mk)))) return false;
    s_mk->used = now;
    s_mk->hidden = store_money_hidden();
    if (!there) { s_mk->trouble = GO_ON; show_tab(tab, now); }
    return true;
}

static void finish(void) {
    link_market_close();
    if (s_mk) memset(s_mk, 0, sizeof(*s_mk));
    free(s_mk);
    s_mk = NULL;
}

void market_rest(uint32_t now) { if (s_mk && now - s_mk->used > REST_MS) finish(); }

static void select_row(int sel) {
    int n = rows();
    s_mk->sel = sel >= n ? n - 1 : sel;
    if (s_mk->sel < 0) s_mk->sel = 0;
    s_mk->key = link_quote(s_mk->sel, &s_mk->row) && s_mk->sel < quotes() ? s_mk->row.key : 0;
    s_mk->draw_now = true;
}

void market_open(int tab, uint32_t now) {               // from the face of the home screen everything is there already
    if (!start(tab == WATCHED ? WATCHED : HELD, now)) return;
    s_mk->open = 0;
    s_mk->fresh = s_mk->draw_now = true;
    s_mk->since = now;
    select_row(0);
}

bool market_back(void) {
    if (!s_mk || !s_mk->open) return false;
    s_mk->open = 0;
    s_mk->fresh = s_mk->draw_now = true;
    return true;
}

static void open_quote(uint32_t now) {
    if (!s_mk->key) return;
    s_mk->open = s_mk->key;
    s_mk->since = now;
    s_mk->waits = false;
    s_mk->draw_now = true;
    ask(now);
}

void market_key(int kind, int btn, uint32_t now) {
    if (!s_mk || s_mk->trouble || !ready()) return;
    if (btn != KB_BTN_OK) {
        int last = s_mk->open ? quotes() - 1 : rows() - 1, by = btn == KB_BTN_UP ? -1 : 1;
        int to = kind == KB_ACT_LONG ? (by < 0 ? 0 : last) : s_mk->sel + by;
        if (to < 0 || to > last) return;
        select_row(to);
        if (s_mk->open) open_quote(now);
    } else if (kind != KB_ACT_TAP) return;
    else if (s_mk->open) (void)market_back();
    else if (s_mk->sel < quotes()) open_quote(now);
    else if (s_mk->sel == quotes()) show_tab(!s_mk->tab, now);
    else {
        s_mk->hidden = !s_mk->hidden;
        store_set_money_hidden(s_mk->hidden);
        s_mk->draw_now = true;
    }
}

// ---------- drawing ----------

static uint32_t tone(int change) { return change < 0 ? C_HOT : C_TEXT; }

static void change_text(int change, char *out, size_t cap) {
    int v = abs(change);
    snprintf(out, cap, "%s%d.%02d%%", change > 0 ? "▲ " : change < 0 ? "▼ " : "", v / 100, v % 100);
}

static void covered(int x, int y) { for (int i = 0; i < 5; i++) ui_rect(x + i * 14, y, 8, 8, C_MUTED, 0); }

// The number as large as it fits, its currency smaller beside it. Returns the height.
static int draw_price(const char *text, int x, int y, int w, bool hidden) {
    char sign[8] = "", figures[20] = "";
    size_t n = strcspn(text, "0123456789"), f = strspn(text + n, "0123456789.,");
    if (n < sizeof(sign)) snprintf(sign, sizeof(sign), "%.*s", (int)n, text);
    snprintf(figures, sizeof(figures), "%.*s", (int)f, text + n);
    const char *unit = text + n + f;
    int small = F_L, side = ui_text_width(sign, F_L), after = ui_text_width(unit, F_L);
    int font = side + after + 4 + ui_text_width(figures, F_2XL) <= w ? F_2XL : side + after + 4 + ui_text_width(figures, F_XL) <= w ? F_XL : F_LB;
    if (side + after + 8 + ui_text_width(figures, font) > w) { small = F_M; side = ui_text_width(sign, F_M); after = ui_text_width(unit, F_M); }
    int h = ui_font(F_2XL)->line_height, low = y + (h - ui_font(small)->line_height) / 2;
    ui_text(sign, x, low, side + 2, AL_LEFT, C_TEXT, small);
    if (hidden) { covered(x + side + 4, y + h / 2 - 4); return h; }
    ui_text(figures, x + side + (side ? 2 : 0), y + (h - ui_font(font)->line_height) / 2, w, AL_LEFT, C_TEXT, font);
    ui_text(unit, x + side + 6 + ui_text_width(figures, font), low, after + 2, AL_LEFT, C_TEXT, small);
    return h;
}

static void draw_words(void) {
    const char *head, *body;
    if (!ready()) {
        ui_text(s_mk->tab == HELD ? T("Asking Trading 212...", "正在问 Trading 212…") : T("Asking for prices...", "正在取行情…"), 18, 62, 204, AL_LEFT, C_TEXT, F_M);
        return;
    }
    switch (s_mk->m.state) {
    case MARKET_NO_KEY:
        head = BIG("Connect it", "还没连接");
        body = T("On the Mac, run keybox hub-set --t212-key and paste your Trading 212 API key. It stays on the Mac.", "在 Mac 上运行 keybox hub-set --t212-key，粘贴 Trading 212 的 API 密钥。密钥只留在 Mac 上。");
        break;
    case MARKET_REFUSED:
        head = BIG("Key refused", "密钥被拒绝");
        body = T("Trading 212 does not accept the API key. Make a new one in its app, then run keybox hub-set --t212-key.", "Trading 212 不接受这个 API 密钥。请在它的 App 里新建一个，再运行 keybox hub-set --t212-key。");
        break;
    case MARKET_EMPTY:
        head = BIG("Nothing here", "还没有内容");
        body = T("Choose what to watch on the Mac: keybox hub-set --watch gold,us100,btc", "在 Mac 上选要看的品种：keybox hub-set --watch gold,us100,btc");
        break;
    default:
        head = BIG("No answer", "没有回应");
        body = T("Is the Mac online? It tries again by itself.", "Mac 联网了吗？它会自动重试。");
    }
    ui_text(head, 18, 56, 204, AL_LEFT, C_TEXT, ui_head_font(head, 204));
    ui_rect(18, 98, 204, 2, C_TEXT, 0);
    ui_text_wrap(body, 18, 108, 204, 6, AL_LEFT, C_TEXT, F_M);
}

// How far it moved, how much that is, and since when if there is room left to say it.
static void draw_gain(const char *pc, const char *gain, int change, const char *since, int y) {
    int w = ui_text_width(pc, F_M), gw = s_mk->hidden || !gain[0] ? 0 : ui_text_width(gain, F_M) + 12, sw = ui_text_width(since, F_XS);
    ui_text(pc, 18, y, w + 2, AL_LEFT, tone(change), F_M);
    if (18 + w + gw + 8 + sw <= 222) {
        if (gw) ui_text(gain, 30 + w, y, gw, AL_LEFT, tone(change), F_M);
        ui_text(since, 222 - sw, y + 2, sw + 1, AL_LEFT, C_MUTED, F_XS);
    } else ui_text(gain, 26 + w, y, 196 - w, AL_RIGHT, tone(change), F_M);
}

static void draw_total(void) {
    char pc[16];
    const link_market_t *m = &s_mk->m;
    draw_price(m->sum, 18, 50, 204, s_mk->hidden);
    change_text(m->change, pc, sizeof(pc));
    draw_gain(pc, m->gain, m->change, T("all time", "累计盈亏"), 95);
    ui_rect(18, TOP + TOTAL_H - 3, 204, 1, C_TEXT, 0);
}

static void draw_spark(const link_quote_t *q, int y) {
    for (int i = 1; i < q->points; i++)
        fx_line(51 + i, y / 2 + 16 - q->spark[i - 1] * 12 / 100, 52 + i, y / 2 + 16 - q->spark[i] * 12 / 100, q->change < 0 ? FX_RED : FX_WHITE);
}

static bool draw_row(int i, int y, bool sel, uint32_t now) {
    link_quote_t *q = &s_mk->row;
    int mid = y + (STEP - ui_font(F_M)->line_height) / 2, extra = i - quotes();
    if (extra >= 0) {
        ui_icon(extra ? IC_LOCK : s_mk->tab == HELD ? IC_CHART : IC_COIN, 26, y + STEP / 2, 14, C_TEXT);
        ui_text(extra ? (s_mk->hidden ? T("Show amounts", "显示金额") : T("Hide amounts", "隐藏金额")) : s_mk->tab == HELD ? T("Markets", "看行情") : T("My holdings", "看持仓"),
                40, mid, 170, AL_LEFT, C_TEXT, F_M);
        return false;
    }
    if (!link_quote(i, q)) return false;
    char pc[16];
    change_text(q->change, pc, sizeof(pc));
    int pw = ui_text_width(q->price, F_M), cw = ui_text_width(pc, F_S);
    char note[28] = "";
    if (q->closed) strcpy(note, T("closed", "休市"));
    else if (s_mk->tab == WATCHED) strcpy(note, q->note[0] ? T("delayed", "有延迟") : "");
    else if (q->note[0] && !s_mk->hidden) snprintf(note, sizeof(note), T("%s shares", "%s 股"), q->note);
    bool spark = q->points && pw <= 78;
    int nw = spark ? 82 : 192 - pw, name_y = note[0] ? y + 3 : mid;
    if (sel) ui_text_marquee(q->name, 18, name_y, nw, C_TEXT, F_M, s_mk->since, now);
    else ui_text(q->name, 18, name_y, nw, AL_LEFT, C_TEXT, F_M);
    if (note[0]) ui_text(note, 18, y + 22, 190 - cw, AL_LEFT, C_MUTED, F_XS);
    ui_text(q->price, 222 - pw, y + 3, pw + 1, AL_LEFT, C_TEXT, F_M);
    ui_text(pc, 222 - cw, y + 20, cw + 1, AL_LEFT, q->change < 0 ? C_HOT : C_MUTED, F_S);
    if (spark) draw_spark(q, y);
    uint32_t age = now - q->moved_ms;
    if (q->moved && age < MOVED_MS) {                     // the price has just changed: a line under it that runs out
        int w = pw * (int)(MOVED_MS - age) / MOVED_MS;
        ui_rect(222 - w, y + 19, w, 2, q->moved < 0 ? C_HOT : C_TEXT, 0);
        return true;
    }
    return sel && ui_text_width(q->name, F_M) > nw;
}

static void legend(void) {
    if (s_mk->m.state == MARKET_OLD && s_mk->m.at[0]) {
        char t[48];
        snprintf(t, sizeof(t), T("Offline. Prices of %s", "已断网，价格停在 %s"), s_mk->m.at);
        ui_text(t, 18, 293, 204, AL_CENTER, C_HOT, F_XS);
        ui_floor(FLOOR);
    } else if (s_mk->open) ui_legend_row(T("Next", "切换"), T("List", "列表"));
    else ui_legend_list();
}

static bool draw_list(uint32_t now) {
    int n = rows(), top = TOP + head_h(), room = FLOOR - top, most = n * STEP - room;
    if (!ui_begin_bare()) return true;
    if (most < 0) most = 0;
    int want = s_mk->fresh ? 0 : s_mk->slid, at = s_mk->sel * STEP;
    if (at < want) want = at;
    if (at + STEP > want + room) want = at + STEP - room;
    if (want > most) want = most;
    if (s_mk->fresh) { s_mk->slid = want; s_mk->bar = at; s_mk->fresh = false; }
    ui_glide(&s_mk->slid, want);
    ui_glide(&s_mk->bar, at);
    bool moving = s_mk->slid != want || s_mk->bar != at;
    int slid = s_mk->slid;
    ui_fx(top, FLOOR);
    for (int i = slid / STEP; i < n && i * STEP < slid + room; i++) moving |= draw_row(i, top + i * STEP - slid, i == s_mk->sel, now);
    int y0 = top + s_mk->bar - slid, y1 = y0 + STEP;
    if (y0 < top) y0 = top;
    if (y1 > FLOOR) y1 = FLOOR;
    if (n && y1 > y0) ui_select(0, y0, most ? 228 : 240, y1 - y0, C_TEXT);
    ui_rect(0, 0, 240, top, C_BG, 0);
    ui_rect(0, FLOOR, 240, 320 - FLOOR, C_BG, 0);
    ui_title(ui_caps(s_mk->tab == HELD ? T("Invest", "我的持仓") : T("Markets", "行情")));
    if (most) {
        int track = room - 12, thumb = track * room / (n * STEP);
        ui_rect(232, top + 6, 3, track, C_PANEL2, 0);
        ui_rect(232, top + 6 + (track - thumb) * slid / most, 3, thumb, C_TEXT, 0);
    }
    if (!ready() || !s_mk->m.has) draw_words();
    else if (s_mk->tab == HELD) draw_total();
    legend();
    ui_end();
    return moving;
}

static void fact(int i, const char *name, const char *value, bool hidden) {
    int y = 228 + i * 18, w = ui_text_width(value, F_M);
    ui_text(name, 18, y, 196 - w, AL_LEFT, C_MUTED, F_M);
    if (hidden) covered(158, y + 5);
    else ui_text(value[0] ? value : "--", 222 - (value[0] ? w : 16), y, w + 16, AL_LEFT, C_TEXT, F_M);
}

static bool draw_quote(void) {
    link_quote1_t *q = &s_mk->one;
    char pc[16];
    bool known = link_quote1(q) && q->key == s_mk->open, held = s_mk->tab == HELD;
    if (!known) {                                            // the row knows the price already
        if (!link_quote(s_mk->sel, &s_mk->row)) return true;
        memset(q, 0, sizeof(*q));
        q->change = s_mk->row.change;
        strcpy(q->name, s_mk->row.name);
        strcpy(q->price, s_mk->row.price);
        q->mark = -1;
    }
    if (!ui_begin(q->name)) return true;
    draw_price(q->price, 18, 48, 204, false);
    change_text(q->change, pc, sizeof(pc));
    draw_gain(pc, held ? q->gain : "", q->change, held ? T("all time", "累计盈亏") : q->closed ? T("closed", "休市") : T("since yesterday", "较昨收"), 94);
    if (q->points) {
        ui_fx(116, 206);
        fx_area(9, 59, 102, 42, q->line, q->points, q->change < 0 ? FX_RED : FX_WHITE);
        if (q->mark >= 0) for (int x = 9; x < 111; x++) if (x % 5 < 3) fx_dot(x, 59 + 41 - q->mark * 41 / 100, FX_GREY);
        ui_text(q->from, 18, 207, 60, AL_LEFT, C_MUTED, F_XS);
        ui_text(q->to, 162, 207, 60, AL_RIGHT, C_MUTED, F_XS);
    } else if (known) ui_text_wrap(held ? T("The line of the day starts when the price moves.", "价格一有变化，就开始画今天的走势。") : T("The line of the day comes back when the market opens.", "开市后会显示当天走势。"),
                                   18, 136, 204, 3, AL_LEFT, C_MUTED, F_S);
    ui_rect(18, 223, 204, 1, C_TEXT, 0);
    fact(0, held ? T("Shares", "数量") : T("Low today", "今日最低"), q->fact[0], held && s_mk->hidden);
    fact(1, held ? T("Worth", "市值") : T("High today", "今日最高"), q->fact[1], held && s_mk->hidden);
    fact(2, held ? T("Paid per share", "买入均价") : T("Yesterday", "昨收"), q->fact[2], false);
    legend();
    ui_end();
    return false;
}

static void draw_trouble(void) {
    const char *head = s_mk->trouble == NO_MAC ? BIG("No Mac", "没连上 Mac") : BIG("No answer", "没有回应");
    ui_text(head, 18, 72, 204, AL_LEFT, C_TEXT, ui_head_font(head, 204));
    ui_rect(18, 122, 204, 2, C_TEXT, 0);
    ui_text_wrap(s_mk->trouble == NO_MAC ? T("Prices come from your Mac. Start keybox hub there, by cable or on the same Wi-Fi.", "行情由 Mac 获取。请在 Mac 上运行 keybox hub，用数据线或同一个 Wi-Fi。")
                                         : T("Quit keybox hub on the Mac and start it again, then come back.", "请在 Mac 上退出 keybox hub，重新运行后再试。"), 18, 136, 204, 6, AL_LEFT, C_TEXT, F_M);
}

static void draw(uint32_t now) {
    s_mk->draw_now = false;
    if (s_mk->trouble) {
        if (!ui_begin(ui_caps(s_mk->tab == HELD ? T("Invest", "我的持仓") : T("Markets", "行情")))) { s_mk->draw_now = true; return; }
        draw_trouble();
        ui_text(T("Hold OK to go back", "长按确定键返回"), 40, 294, 160, AL_CENTER, C_MUTED, F_XS);
        ui_floor(FLOOR);
        ui_end();
    } else if (s_mk->open ? draw_quote() : draw_list(now)) s_mk->draw_now = true;
}

static void news(uint32_t now) {
    s_mk->used = now;
    bool linked = link_kind() != LINK_NONE;
    if (!linked && s_mk->trouble != NO_MAC) { s_mk->trouble = NO_MAC; s_mk->draw_now = true; }
    if (linked && s_mk->trouble == NO_MAC) { s_mk->trouble = GO_ON; show_tab(s_mk->tab, now); }
    uint32_t seq = link_market(&s_mk->m);
    if (seq != s_mk->seq) {
        s_mk->seq = seq;
        s_mk->draw_now = true;
        if (ready()) {
            bool first = s_mk->waits && !s_mk->key && !s_mk->sel;
            s_mk->waits = false;
            s_mk->trouble = GO_ON;
            int at = s_mk->key ? link_quote_row(s_mk->key) : -1;
            select_row(at >= 0 ? at : s_mk->sel);
            if (s_mk->open && at < 0) (void)market_back();             // it was sold
            if (first) s_mk->since = now;
        }
    }
    if (s_mk->waits && linked && now - s_mk->since > ANSWER_MS && !s_mk->trouble) { s_mk->trouble = NO_ANSWER; s_mk->draw_now = true; }
    if (linked && now - s_mk->asked >= (ui_is_dimmed() ? DIMMED_MS : EVERY_MS)) ask(now);
}

const char *market_face(int tab, uint32_t now) {
    static char hint[48];
    if (!start(tab, now)) {
        ui_text_wrap(T("Not enough memory right now", "现在内存不够"), 18, 72, 204, 2, AL_LEFT, C_TEXT, F_M);
        return "";
    }
    news(now);
    if (s_mk->trouble) { draw_trouble(); return ""; }
    if (!ready() || !s_mk->m.has) draw_words();
    else {
        int top = TOP + head_h(), n = quotes(), most = (FLOOR - top) / STEP;
        ui_fx(top, FLOOR);
        for (int i = 0; i < n && i < most; i++) (void)draw_row(i, top + i * STEP, false, now);
        if (tab == HELD) draw_total();
    }
    if (s_mk->m.state == MARKET_OLD && s_mk->m.at[0]) snprintf(hint, sizeof(hint), T("Offline. Prices of %s", "已断网，价格停在 %s"), s_mk->m.at);
    else snprintf(hint, sizeof(hint), "%s", T("OK: charts and details", "确定键：走势和详情"));
    return hint;
}

void market_tick(uint32_t now) {
    if (!s_mk) {
        if (!ui_begin(ui_caps(T("Invest", "我的持仓")))) return;
        ui_text_wrap(T("Not enough memory right now", "现在内存不够"), 18, 72, 204, 2, AL_LEFT, C_TEXT, F_M);
        ui_end();
        return;
    }
    news(now);
    if (s_mk->draw_now || ui_moving()) draw(now);
}
