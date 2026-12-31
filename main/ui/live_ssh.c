// The SSH key that lives in the badge: its page, and the question whether to use it now.
#include "ui_core.h"
#include "ui_live_api.h"
#include "audio_kit.h"
#include "crypto_hash.h"
#include "kb_input.h"
#include "mac_link.h"
#include "ssh_key.h"
#include "store.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define ASK_MS     30000u
#define LISTEN_MS  2200u
#define SHOW_MS    900u
#define STEP_MS    14u              // one step of the walk that draws the key

static int s_page;
static bool s_draw_now;
static uint32_t s_draw_ms;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

bool ssh_live_owns(int page) { return page == PG_SSH_KEY || page == PG_SSH_ASK; }

// ---------- the key ----------

enum { KEY_NONE, KEY_LISTENS, KEY_READY };
static struct { int state; uint32_t since; uint8_t hash[32]; char print[44]; } s_key;
static struct { char host[48]; uint32_t at; } s_used;             // since the badge was started

static void key_load(uint32_t now) {
    uint8_t point[SSH_POINT], blob[SSH_BLOB];
    s_key.state = ssh_key_point(point) ? KEY_READY : KEY_NONE;
    s_key.since = now;
    if (s_key.state != KEY_READY) return;
    ssh_key_blob(point, blob);
    kb_sha256_bytes(blob, sizeof(blob), s_key.hash);
    ssh_fingerprint(s_key.hash, s_key.print);
}

static void key_make(void) {
    uint32_t noise[8];
    audio_kit_noise(noise);
    audio_kit_mic_close();
    bool ok = ssh_key_make(noise);
    memset(noise, 0, sizeof(noise));
    key_load(clock_ms());
    if (!ok) { ui_toast(T("The key could not be made", "密钥没有生成"), true, 0); return; }
    (void)audio_kit_chime(3);
    (void)link_tell_key();
}

enum { CELL = 6, ART_X = (FX_W - SSH_ART_W * CELL) / 2, ART_Y = 28 };

static void draw_art(uint32_t now) {
    if (s_key.state == KEY_LISTENS) {                             // the noise itself
        uint32_t noise[8];
        audio_kit_noise(noise);
        for (int y = 0; y < SSH_ART_H; y++) for (int x = 0; x < SSH_ART_W; x++)
            fx_shade_box(ART_X + x * CELL, ART_Y + y * CELL, CELL - 1, CELL - 1, (int)(fx_hash(noise[(x + y) & 7] + (uint32_t)(y * SSH_ART_W + x)) % 17u), FX_WHITE);
        return;
    }
    ssh_art_t art;
    uint32_t steps = (now - s_key.since) / STEP_MS;
    ssh_art(s_key.hash, (int)(steps > SSH_ART_STEPS ? SSH_ART_STEPS : steps), &art);
    for (int y = 0; y < SSH_ART_H; y++) for (int x = 0; x < SSH_ART_W; x++) {
        int px = ART_X + x * CELL, py = ART_Y + y * CELL, seen = art.cell[y][x];
        if (x == art.x && y == art.y) fx_box(px, py, CELL - 1, CELL - 1, FX_RED);
        else if (seen) fx_shade_box(px, py, CELL - 1, CELL - 1, seen > 4 ? 16 : 1 + seen * 3, FX_WHITE);
        else fx_dot(px + 2, py + 2, FX_GREY);
    }
}

static void draw_key(uint32_t now) {
    char line[96], t[8];
    if (s_key.state == KEY_NONE) {
        ui_fx(46, 150);
        spin_icon(IC_KEY, 60, 49, 2, now - s_key.since);
        int y = 158;
        y += ui_text_wrap(T("A key for SSH that never leaves the badge", "一把不会离开胸牌的 SSH 密钥"), 18, y, 204, 2, AL_LEFT, C_TEXT, F_M);
        ui_text_wrap(T("ssh and git push then wait until you press OK here.", "以后 ssh 和 git push 都要等你在这里按下确定键。"), 18, y + 6, 204, 3, AL_LEFT, C_MUTED, F_S);
        ui_legend_tap("", T("Make", "生成"), "");
        ui_legend_hold("", "");
        return;
    }
    ui_fx(ART_Y * 2 - 4, (ART_Y + SSH_ART_H * CELL) * 2 + 4);
    draw_art(now);
    if (s_key.state == KEY_LISTENS) {
        ui_text_mid(T("Listening to the room", "正在听房间里的噪声"), 120, 192, 208, C_TEXT, F_M);
        ui_text_wrap(T("Its noise makes the key impossible to guess.", "用噪声生成密钥，谁也猜不到。"), 18, 210, 204, 2, AL_CENTER, C_MUTED, F_S);
        ui_legend_tap("", "", "");
        ui_legend_hold("", "");
        return;
    }
    snprintf(line, sizeof(line), "%.22s", s_key.print);
    ui_text("SHA256", 18, 172, 100, AL_LEFT, C_MUTED, F_XS);
    ui_text(line, 18, 187, 204, AL_LEFT, C_TEXT, F_XS);
    ui_text(s_key.print + 22, 18, 202, 204, AL_LEFT, C_TEXT, F_XS);
    if (s_used.at) {
        time_t local = (time_t)s_used.at + store_tz_min() * 60;
        struct tm tm;
        gmtime_r(&local, &tm);
        snprintf(t, sizeof(t), "%02d:%02d", tm.tm_hour, tm.tm_min);
        snprintf(line, sizeof(line), T("Last used %s, %s", "上次使用 %s，%s"), t, s_used.host);
        ui_text_wrap(line, 18, 224, 204, 2, AL_LEFT, C_TEXT, F_S);
    } else ui_text_wrap(T("To use it, run on the Mac: keybox ssh on", "在 Mac 上运行 keybox ssh on 就能用"), 18, 224, 204, 2, AL_LEFT, C_MUTED, F_S);
    ui_legend_tap("", T("Draw", "重画"), "");
    ui_legend_hold("", T("Delete", "删除"));
}

static void key_key(int kind, int btn) {
    uint32_t now = clock_ms();
    if (s_key.state == KEY_READY && kind == KB_ACT_LONG && btn == KB_BTN_DOWN) { ui_open_from_item(PG_CONFIRM, CF_FORGET_SSH); return; }
    if (kind != KB_ACT_TAP || btn != KB_BTN_OK) return;
    if (s_key.state == KEY_READY) s_key.since = now;
    else if (s_key.state == KEY_NONE) {
        s_key.state = KEY_LISTENS;
        s_key.since = now;
        audio_kit_mic_open();
    }
}

// ---------- the question ----------

enum { ASK_OPEN, ASK_SIGNS, ASK_DONE };
static struct { int state; uint32_t since, shown; link_sign_t what; } s_ask;
static struct { uint32_t seq, since; int n; bool told; } s_wait;    // asked, but not shown yet

static const char *ask_head(void) {
    if (s_ask.what.ask.kind == SSH_LOGIN) return s_ask.what.host[0] ? s_ask.what.host : T("Unknown host", "未知主机");
    if (strcmp(s_ask.what.ask.name, "git") == 0) return T("A Git commit", "Git 提交");
    if (strcmp(s_ask.what.ask.name, "file") == 0) return T("A file", "一个文件");
    return s_ask.what.ask.name;
}

static void draw_ask(uint32_t now) {
    const link_sign_t *w = &s_ask.what;
    char line[96];
    bool login = w->ask.kind == SSH_LOGIN;
    uint32_t gone = now - s_ask.since;
    int left = gone >= ASK_MS ? 0 : (int)((ASK_MS - gone + 999u) / 1000u);
    ui_fx(46, 158);
    if (s_ask.state == ASK_OPEN) {
        fx_ring(60, 51, 24, left, left > 8 ? FX_WHITE : FX_RED);
        spin_icon(IC_KEY, 60, 51, 1, gone);
    } else {
        fx_ring(60, 51, 24, 30, FX_WHITE);
        spin_icon(s_ask.state == ASK_DONE ? IC_CHECK : IC_KEY, 60, 51, 1, gone);
    }
    const char *head = ask_head();
    uint32_t col = login && !w->host[0] ? C_HOT : C_TEXT;
    int font = ui_text_width(head, F_XL) <= 204 ? F_XL : F_LB, y = 202;
    if (ui_text_width(head, font) <= 204) ui_text(head, 18, 180 - ui_font(font)->line_height / 2, 204, AL_LEFT, col, font);
    else y = 164 + ui_text_wrap(head, 18, 162, 204, 3, AL_LEFT, col, F_M);      // the end of a host name matters most
    if (login) {
        snprintf(line, sizeof(line), T("as %s", "用户 %s"), w->ask.name);
        ui_text(line, 18, y, 204, AL_LEFT, C_TEXT, F_M);
        y += 22;
    }
    if (w->by[0]) {
        snprintf(line, sizeof(line), T("asked by %s", "来自 %s"), w->by);
        ui_text_wrap(line, 18, y, 204, y < 240 ? 2 : 1, AL_LEFT, C_MUTED, F_S);
    }
    if (s_ask.state == ASK_OPEN) ui_legend_tap(T("No", "拒绝"), T("Allow", "允许"), T("No", "拒绝"));
    if (s_ask.state == ASK_OPEN) ui_legend_hold("", "");
}

static void draw(uint32_t now) {
    const char *title = s_page == PG_SSH_KEY ? T("SSH key", "SSH 密钥") : s_ask.state == ASK_SIGNS ? T("Signing", "正在签名") : s_ask.state == ASK_DONE ? T("Signed", "已签名") : s_ask.what.ask.kind == SSH_LOGIN ? T("Log in?", "允许登录？") : T("Sign?", "允许签名？");
    if (!ui_begin(ui_caps(title))) { s_draw_now = true; return; }
    if (s_page == PG_SSH_KEY) draw_key(now);
    else draw_ask(now);
    ui_end();
    s_draw_ms = now;
    s_draw_now = false;
}

static void ask_sign(void) {
    uint8_t sig[64];
    s_ask.state = ASK_SIGNS;
    draw(clock_ms());
    bool ok = ssh_key_sign(s_ask.what.hash, sig);
    (void)link_signed(s_ask.what.n, ok ? sig : NULL);
    s_ask.what.n = 0;
    s_ask.since = clock_ms();
    if (!ok) { ui_go_back(); ui_toast(T("The key could not sign", "密钥没能签名"), true, 0); return; }
    snprintf(s_used.host, sizeof(s_used.host), "%s", ask_head());
    s_used.at = (uint32_t)time(NULL);
    s_ask.state = ASK_DONE;
    (void)audio_kit_chime(1);
}

static void ask_key(int kind, int btn) {
    if (kind != KB_ACT_TAP || s_ask.state != ASK_OPEN || clock_ms() - s_ask.shown < 500u) return;      // a press meant for the screen before
    if (btn == KB_BTN_OK) ask_sign();
    else ui_go_back();
}

void ssh_background_tick(uint32_t now) {
    static link_sign_t w;
    uint32_t seq = link_sign(NULL);
    if (seq != s_wait.seq) {
        s_wait.seq = link_sign(&w);
        s_wait.n = w.n;
        s_wait.since = now;
        s_wait.told = false;
        if (s_page == PG_SSH_ASK && s_ask.state == ASK_OPEN && s_ask.what.n != w.n) { s_ask.what.n = 0; ui_go_back(); }
    }
    if (!s_wait.n) return;
    if (now - s_wait.since >= ASK_MS) { (void)link_signed(s_wait.n, NULL); s_wait.n = 0; return; }
    if (ui_is_busy()) {
        if (!s_wait.told) ui_toast(T("SSH asks for the key. Leave this page to answer", "SSH 请求使用密钥，退出本页后回答"), true, now);
        s_wait.told = true;
        return;
    }
    s_ask.what = w;
    s_ask.since = s_wait.since;
    s_ask.shown = now;
    s_ask.state = ASK_OPEN;
    s_wait.n = 0;
    ui_wake();
    (void)audio_kit_chime(3);
    ui_open_from_item(PG_SSH_ASK, 0);
}

// ---------- for ui_main ----------

void ssh_live_enter(int page, int param) {
    (void)param;
    s_page = page;
    uint32_t now = clock_ms();
    if (page == PG_SSH_KEY) key_load(now);
    draw(now);
}

void ssh_live_leave(void) {
    if (s_page == PG_SSH_KEY && s_key.state == KEY_LISTENS) audio_kit_mic_close();
    if (s_page == PG_SSH_ASK && s_ask.what.n) { (void)link_signed(s_ask.what.n, NULL); s_ask.what.n = 0; }
    s_page = 0;
}

void ssh_live_key(int kind, int btn) {
    if (s_page == PG_SSH_KEY) key_key(kind, btn);
    else ask_key(kind, btn);
    s_draw_now = true;
}

void ssh_live_tick(uint32_t now) {
    if (s_page == PG_SSH_ASK) {
        g_ui.last_activity_ms = now;
        uint32_t gone = now - s_ask.since;
        if (s_ask.state == ASK_OPEN ? !s_ask.what.n || gone >= ASK_MS : s_ask.state == ASK_DONE && gone >= SHOW_MS) { ui_go_back(); return; }
    } else if (s_page == PG_SSH_KEY && s_key.state == KEY_LISTENS && now - s_key.since >= LISTEN_MS) key_make();
    bool still = s_page == PG_SSH_KEY && s_key.state == KEY_READY && now - s_key.since > SSH_ART_STEPS * STEP_MS + 200u;
    uint32_t every = ui_is_dimmed() ? 1000u : still && !ui_moving() ? 250u : 40u;
    if (s_page && (s_draw_now || now - s_draw_ms >= every)) draw(now);
}
