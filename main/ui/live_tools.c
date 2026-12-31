// Pages that borrow the Mac or share something as a code: speed test, Wi-Fi code, copied text, Mac status.
#include "ui_core.h"
#include "ui_live_api.h"
#include "kb_input.h"
#include "mac_link.h"
#include "rec_fmt.h"
#include "store.h"

#include <stdio.h>
#include <string.h>

#define SPEED_MS   10000u
#define ANSWER_MS  6000u          // an older hub never answers
#define STATS_MS   3000u

enum { WAITING, READY, NO_MAC, NO_ANSWER };

static int s_page, s_state;
static uint32_t s_since, s_asked, s_seq, s_drawn;
static bool s_draw_now, s_testing;
static union { link_speed_t speed; link_clip_t clip; link_stats_t stats; } s_got;
enum { HISTORY = 40 };
static uint8_t s_was[HISTORY];       // percent of the processor, or how fast the line was
static float s_top_speed;
static uint32_t s_was_ms;

bool tool_live_owns(int page) { return (page >= PG_SPEED && page <= PG_MAC_STATS) || page == PG_MARKET; }

static const char *title(void) {
    switch (s_page) {
    case PG_SPEED: return T("Speed", "网速测试");
    case PG_CLIP:  return T("Copied", "剪贴板");
    default:       return T("My Mac", "Mac 状态");
    }
}

static void ask(const char *tool, uint32_t now) {
    s_asked = now;
    if (!link_tool(tool)) s_state = NO_MAC;
}

static void amount(float v, char *out, size_t cap) { snprintf(out, cap, v < 10 ? "%.1f" : "%.0f", (double)v); }

static void back_hint(void) {
    ui_text(T("Hold OK to go back", "长按确定键返回"), 40, 294, 160, AL_CENTER, C_MUTED, F_XS);
    ui_floor(284);
}

static void message(const char *head, const char *body) {
    ui_text(head, 18, 72 + (44 - ui_font(ui_head_font(head, 204))->line_height) / 2, 204, AL_LEFT, C_TEXT, ui_head_font(head, 204));
    ui_rect(18, 122, 204, 2, C_TEXT, 0);
    ui_text_wrap(body, 18, 136, 204, 6, AL_LEFT, C_TEXT, F_M);
}

static bool trouble(void) {
    if (s_state == NO_MAC) message(BIG("No Mac", "没连上 Mac"), T("This runs on your Mac. Start keybox hub there, by cable or on the same Wi-Fi.", "这个功能由 Mac 完成。请在 Mac 上运行 keybox hub，用数据线或同一个 Wi-Fi。"));
    else if (s_state == NO_ANSWER) message(BIG("No answer", "没有回应"), T("Quit keybox hub on the Mac and start it again, then come back.", "请在 Mac 上退出 keybox hub，重新运行后再试。"));
    else return false;
    return true;
}

// ---------- speed ----------

static void speed_row(const char *name, float v, bool known, int y, int font) {
    char n[12];
    amount(v, n, sizeof(n));
    if (!known) strcpy(n, "--");
    if (ui_text_width(n, font) > 122) font = F_XL;
    int w = ui_text_width(n, font), h = ui_font(font)->line_height;
    ui_text(name, 18, y - 19, 82, AL_LEFT, C_TEXT, F_M);
    ui_text("Mbps", 18, y + 1, 82, AL_LEFT, C_MUTED, F_S);
    ui_text(n, 224 - w, y - h / 2, w + 2, AL_LEFT, s_testing ? C_HOT : C_TEXT, font);
}

// Dots fly to the left; twice the speed is one step faster.
static void stream(int y, int h, float mbps, uint32_t now) {
    int pace = 12;
    for (float v = mbps; v > 1; v /= 2) pace += 11;
    for (int i = 0; i < 26; i++) {
        uint32_t k = fx_hash((uint32_t)i + 5u);
        int own = pace * (60 + (int)(k % 80u)) / 100, len = 1 + own / 28;
        int x = 119 - (int)((now * (uint32_t)own / 1000u + (k >> 9)) % 128u);
        for (int j = 0; j < len; j++) {
            if (x + j >= 9 && x + j < 111) fx_dot(x + j, y + (int)((k >> 20) % (uint32_t)h), j ? FX_GREY : FX_WHITE);
        }
    }
}

static void remember(int percent) {
    memmove(s_was, s_was + 1, HISTORY - 1);
    s_was[HISTORY - 1] = (uint8_t)(percent < 0 ? 0 : percent > 100 ? 100 : percent);
}

static void line(const char *name, const char *value, int y) {
    int w = ui_text_width(value, F_M);
    ui_text(name, 18, y, 196 - w, AL_LEFT, C_TEXT, F_M);
    ui_text(value, 222 - w, y, w, AL_LEFT, C_TEXT, F_M);
}

static void draw_speed(uint32_t now) {
    const link_speed_t *r = &s_got.speed;
    if (trouble()) { back_hint(); return; }
    bool known = s_testing ? r->state == SPEED_RUN : r->state == SPEED_DONE;
    char v[32];
    speed_row(T("Download", "下载"), r->down, known, 77, F_2XL);
    speed_row(T("Upload", "上传"), r->up, known, 125, F_XL);
    if (s_testing) {
        uint32_t gone = now - s_since;
        ui_fx(150, 260);
        if (r->state != SPEED_RUN) stream(76, 52, 1, now);
        else fx_area(9, 78, 102, 34, s_was, HISTORY, FX_RED);
        stream(114, 5, r->down, now);
        int on = (int)(gone >= SPEED_MS ? 34 : gone * 34u / SPEED_MS);
        for (int i = 0; i < 34; i++) fx_box(9 + i * 3, 122, 2, 4, i < on ? FX_WHITE : FX_GREY);
        ui_legend_tap("", T("Stop", "停止"), "");
    } else if (known) {
        ui_rect(18, 176, 204, 1, C_TEXT, 0);
        snprintf(v, sizeof(v), T("%d ms", "%d 毫秒"), r->ms);
        line(T("Response", "延迟"), v, 184);
        uint32_t s = (uint32_t)(8000.0f / r->down + 0.5f);
        if (s < 1) s = 1;
        if (s < 100) snprintf(v, sizeof(v), T("%u s", "%u 秒"), (unsigned)s);
        else if (s < 6000) snprintf(v, sizeof(v), T("%u min", "%u 分钟"), (unsigned)((s + 30) / 60));
        else snprintf(v, sizeof(v), T("%u h", "%u 小时"), (unsigned)((s + 1800) / 3600));
        line(T("1 GB takes", "下载 1 GB 约"), v, 209);
        snprintf(v, sizeof(v), "%d MB", r->mb);
        line(T("Data used", "本次用掉流量"), v, 234);
        ui_legend_tap("", T("Again", "再测"), "");
    } else {
        ui_rect(18, 176, 204, 1, C_TEXT, 0);
        ui_text_wrap(r->state == SPEED_FAIL ? T("The test failed. Is the Mac online?", "没测成。Mac 联网了吗？")
                                            : T("Takes 10 seconds. A fast line uses hundreds of MB.", "测 10 秒。网速快时会用掉几百 MB 流量。"),
                     18, 188, 204, 2, AL_LEFT, C_TEXT, F_M);
        ui_legend_tap("", T("Start", "开始"), "");
    }
    ui_legend_hold("", "");
}

// ---------- status ----------

static void draw_stats(void) {
    if (g_ui.page == PG_MAC_STATS) back_hint();
    if (trouble()) return;
    const link_stats_t *r = &s_got.stats;
    if (s_state == WAITING) ui_text(T("Asking the Mac...", "正在问 Mac…"), 18, 78, 204, AL_LEFT, C_TEXT, F_M);
    else {
        char v[16];
        uint32_t hot = r->cpu >= 90 ? C_HOT : C_TEXT;
        snprintf(v, sizeof(v), "%d%%", r->cpu);
        int w = ui_text_width(v, F_XL);
        ui_text(T("Processor", "处理器"), 18, 62, 196 - w, AL_LEFT, C_TEXT, F_M);
        ui_text(v, 224 - w, 49, w, AL_LEFT, hot, F_XL);
        ui_fx(94, 184);
        fx_area(9, 48, 102, 26, s_was, HISTORY, r->cpu >= 90 ? FX_RED : FX_WHITE);
        fx_box(9, 74, 102, 1, FX_GREY);
        snprintf(v, sizeof(v), "%d%%", r->mem);
        line(T("Memory", "内存"), v, 158);
        for (int i = 0; i < 34; i++) fx_box(9 + i * 3, 89, 2, 3, i * 100 >= r->mem * 34 ? FX_GREY : r->mem >= 90 ? FX_RED : FX_WHITE);
        snprintf(v, sizeof(v), "%d GB", r->disk);
        line(T("Free disk space", "磁盘剩余"), v, 190);
        ui_rect(18, 212, 204, 2, C_TEXT, 0);
        for (int i = 0; i < r->count; i++) {
            snprintf(v, sizeof(v), "%.1f%%", (double)r->top[i].cpu);
            line(r->top[i].name, v, 219 + i * 20);
        }
    }
}

// ---------- codes ----------

static void draw_code(const char *data, const char *text) {
    char note[100];
    ui_utf8_copy(note, sizeof(note), text);
    ui_text(note, 18, 266, 204, AL_CENTER, C_TEXT, F_S);
    back_hint();
    ui_qr_plate(24, 58, 192);
    ui_end();
    ui_qr_show(data, 24, 58, 192);
}

static bool draw_wifi(void) {
    char ssid[34], pass[66] = {0}, code[224], note[64];
    store_wifi_ssid(ssid, sizeof(ssid));
    store_wifi_pass(pass, sizeof(pass));
    bool ok = kb_wifi_qr(ssid, pass, code, sizeof(code));
    memset(pass, 0, sizeof(pass));
    if (!ui_begin(ui_caps(T("Wi-Fi", "分享 Wi-Fi")))) { memset(code, 0, sizeof(code)); return false; }
    snprintf(note, sizeof(note), T("Scan to join %s", "扫码加入 %s"), ssid);
    draw_code(ok ? code : "", note);
    memset(code, 0, sizeof(code));
    return true;
}

static bool draw_clip(void) {
    const link_clip_t *c = &s_got.clip;
    if (!ui_begin(ui_caps(title()))) return false;
    if (s_state == READY && c->ok) { draw_code(c->text, c->text); return true; }
    if (!trouble()) {
        if (s_state == WAITING) ui_text(T("Asking the Mac...", "正在问 Mac…"), 18, 78, 204, AL_LEFT, C_TEXT, F_M);
        else if (strcmp(c->err, "empty") == 0) message(BIG("Nothing copied", "还没复制文字"), T("Copy a link or some text on the Mac, then open this page again. A phone can scan it here.", "先在 Mac 上复制一个链接或一段文字，再打开这一页，就能用手机扫码拿走。"));
        else if (strcmp(c->err, "long") == 0) message(BIG("Too long", "文字太长"), T("A code here holds about 330 letters. Copy a shorter piece.", "这里的二维码最多放约 110 个汉字。请复制短一点的内容。"));
        else if (strcmp(c->err, "hidden") == 0) message(BIG("A password", "这是密码"), T("Your password manager marked it as secret, so it is not shown.", "密码管理器把它标成了机密，所以不会显示出来。"));
        else message(BIG("No answer", "没有回应"), T("The Mac could not read the copied text. Try again.", "Mac 没能读到复制的文字，请再试一次。"));
    }
    back_hint();
    ui_end();
    return true;
}

static void draw(uint32_t now) {
    s_drawn = now;
    s_draw_now = false;
    if (s_page == PG_WIFI_SHARE) s_draw_now = !draw_wifi();
    else if (s_page == PG_CLIP) s_draw_now = !draw_clip();
    else {
        if (!ui_begin(ui_caps(title()))) { s_draw_now = true; return; }
        if (s_page == PG_SPEED) draw_speed(now);
        else draw_stats();
        ui_end();
    }
}

// ---------- page ----------

static void lose_mac(int state) {
    s_state = state;
    s_testing = false;
    s_draw_now = true;
}

static void news(uint32_t now) {
    bool linked = link_kind() != LINK_NONE;
    if (!linked && s_state != NO_MAC && !(s_page == PG_CLIP && s_state == READY)) lose_mac(NO_MAC);
    if (linked && s_state == NO_MAC) {                    // it came back
        s_state = WAITING;
        s_draw_now = true;
        if (s_page != PG_SPEED) ask(s_page == PG_CLIP ? "clip" : "stats", now);
    }
    uint32_t seq = s_seq;
    if (s_page == PG_SPEED && s_testing) {
        g_ui.last_activity_ms = now;
        seq = link_speed(&s_got.speed);
        if (seq != s_seq) { s_state = READY; s_asked = now; }
        if (s_got.speed.state == SPEED_RUN && now - s_was_ms >= 250u) {
            s_was_ms = now;
            if (s_got.speed.down > s_top_speed) {
                for (int i = 0; i < HISTORY; i++) s_was[i] = (uint8_t)((float)s_was[i] * s_top_speed / s_got.speed.down);
                s_top_speed = s_got.speed.down;
            }
            remember(s_top_speed > 0 ? (int)(s_got.speed.down * 92.0f / s_top_speed) : 0);
        }
        if (seq != s_seq && s_got.speed.state != SPEED_RUN) { s_testing = false; s_state = WAITING; }
    } else if (s_page == PG_CLIP && s_state != READY) seq = link_clip(&s_got.clip);
    else if (s_page == PG_MAC_STATS) seq = link_stats(&s_got.stats);
    if (seq != s_seq) {
        s_seq = seq;
        s_draw_now = true;
        if (s_page != PG_SPEED) s_state = READY;
        if (s_page == PG_MAC_STATS) remember(s_got.stats.cpu);
    }
    bool waits = s_page == PG_SPEED ? s_testing : s_state == WAITING;
    if (waits && linked && now - s_asked > ANSWER_MS) lose_mac(NO_ANSWER);
    if (s_page == PG_MAC_STATS && s_state == READY && !ui_is_dimmed() && now - s_asked >= STATS_MS) ask("stats", now);
}

void stats_face(uint32_t now) {
    static uint32_t seen;
    if (s_page != PG_MAC_STATS || now - seen > 1500u) {
        s_page = PG_MAC_STATS;
        memset(s_was, 0, sizeof(s_was));
        memset(&s_got, 0, sizeof(s_got));
        s_state = link_kind() == LINK_NONE ? NO_MAC : WAITING;
        s_seq = link_stats(NULL);
        ask("stats", now);
    }
    seen = now;
    news(now);
    draw_stats();
}

void tool_live_enter(int page, int param) {
    uint32_t now = g_ui.last_activity_ms;
    s_page = page;
    if (page == PG_MARKET) { market_open(param, now); market_tick(now); return; }
    memset(s_was, 0, sizeof(s_was));
    s_state = link_kind() == LINK_NONE ? NO_MAC : WAITING;
    s_testing = false;
    s_since = now;
    memset(&s_got, 0, sizeof(s_got));
    if (page == PG_SPEED) {
        s_seq = link_speed(NULL);
    } else if (page == PG_CLIP) {
        s_seq = link_clip(NULL);
        ask("clip", now);
    } else if (page == PG_MAC_STATS) {
        s_seq = link_stats(NULL);
        ask("stats", now);
    }
    if (page == PG_SPEED && param) tool_live_key(KB_ACT_TAP, KB_BTN_OK);     // opened by voice: it starts by itself
    draw(now);
}

void tool_live_leave(void) {
    if (s_page == PG_SPEED && s_testing) (void)link_tool("stop");
    if (s_page == PG_WIFI_SHARE || s_page == PG_CLIP) ui_qr_hide();
    if (s_page == PG_CLIP) link_clip_forget();
    memset(&s_got, 0, sizeof(s_got));
    s_page = 0;
}

void tool_live_key(int kind, int btn) {
    uint32_t now = g_ui.last_activity_ms;
    if (s_page == PG_MARKET) { market_key(kind, btn, now); return; }
    if (s_page != PG_SPEED || kind != KB_ACT_TAP || btn != KB_BTN_OK || s_state >= NO_MAC) return;
    s_draw_now = true;
    s_testing = !s_testing;
    s_got.speed = (link_speed_t){0};
    memset(s_was, 0, sizeof(s_was));
    s_top_speed = 0;
    s_since = now;
    s_state = WAITING;
    s_seq = link_speed(NULL);
    ask(s_testing ? "speed" : "stop", now);
    if (s_state == NO_MAC) s_testing = false;
}

void tool_live_tick(uint32_t now) {
    if (s_page == PG_MARKET) { market_tick(now); return; }
    if (s_page != PG_WIFI_SHARE) news(now);
    if (s_draw_now || ui_moving() || (s_testing && now - s_drawn >= 45u)) draw(now);
}
