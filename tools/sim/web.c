// The same badge UI for a web page: JavaScript presses the buttons and copies the picture. Built by web.sh.
#include <stdint.h>
static int64_t s_epoch;
#define EPOCH s_epoch
#define SIM_WEB
#include <emscripten.h>
#include "sim.c"
#include "wake_time.h"

static uint8_t s_rgba[SCREEN_W * SCREEN_H * 4];
static int s_talk_ms, s_wait_ms, s_job_ms, s_boot_ms, s_busy_ms, s_asleep, s_visit_ms, s_hand_ms, s_rush;

int audio_kit_beep(int f, int d) { printf("  beep %d %d\n", f, d); s_busy_ms = d; return 1; }
int audio_kit_chime(int k) { printf("  chime %d\n", k); s_busy_ms = 300; return 1; }
int audio_kit_morse_start(const char *t, int w) { printf("  morse %d %s\n", w, t); return 1; }
void audio_kit_morse_stop(void) { printf("  quiet\n"); }
bool audio_kit_is_busy(void) { return s_busy_ms > 0; }
int audio_kit_morse_progress(char *o, size_t n) { if (n) o[0] = 0; return 0; }
EMSCRIPTEN_KEEPALIVE uint8_t *web_init(int lang, double epoch, int tz_min) {
    s_epoch = (int64_t)epoch - s_us / 1000000;
    s_lang_v = lang;
    s_tz = tz_min;
    s_link = 1;
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(SCREEN_W, SCREEN_H);
    static uint8_t buf[SCREEN_W * 40 * 2];
    lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    ui_init_shell();
    ui_boot_screen();
    s_boot_ms = 1400;
    return s_rgba;
}

// Radios, network answers and restarts take a moment here, as they do on the badge.
static void world(int ms) {
    if (s_busy_ms > 0) s_busy_ms -= ms;
    if (g_ui.page != PG_GUARD) s_visit_ms = 0;
    if (s_visit_ms > 0) s_visit_ms -= ms;
    s_stir = s_visit_ms > 0 && s_visit_ms < 900 ? 70 : 0;            // somebody walks by
    s_hand_ms = g_ui.page == PG_AIR ? (s_hand_ms + ms) % 9000 : 0;
    s_hand = s_hand_ms > 3000 ? 300 - fx_sin((s_hand_ms - 3000) * 3 / 2) * 170 / 4096 : 0;                  // and a hand plays
    if (s_rush && g_ui.page == PG_WAKE && alarm_due_s()) s_us += (int64_t)ms * 14000;                         // five minutes of sunrise in 20 seconds
    if (s_last_request == KB_REQ_REBOOT || s_last_request == KB_REQ_BOOT_STOCK) { ui_boot_screen(); s_boot_ms = 1500; }
    if (s_last_request == KB_REQ_DEEP_SLEEP) s_asleep = 1;
    if (s_last_request == KB_REQ_TO_WIFI || s_last_request == KB_REQ_AP_WIZARD) s_link = 0;
    if (s_last_request == KB_REQ_TO_BLE) { s_link = 0; s_joined = 0; }
    if (s_last_request == KB_REQ_FORGET_BONDS) s_link = 0;
    if (s_last_request) { s_last_request = 0; s_wait_ms = 2200; }
    if (s_wait_ms > 0 && (s_wait_ms -= ms) <= 0) {
        if (s_radio == KB_RADIO_BT) s_link = 1;
        else if (!s_hot) s_joined = 1;
    }
    if (s_joined == 2 && s_wait_ms <= 0) s_wait_ms = 1500;
    if (s_ai && s_talk_on == 3) s_talk_end = 0;      // the page answers with web_ask
    if (!s_talk_end) s_talk_ms = 0;
    else if ((s_talk_ms += ms) > 1300) {
        s_talk_end = 0;
        sim_said(s_talk_on == 4 ? "check" : s_talk_on == 2 ? "note" : "typed");
        printf("  said %s %s\n", s_sim_said.how, s_sim_said.text);
    }
    if (s_spoken && (s_spoken += ms) > 900) { s_spoken = 0; s_scene = s_offer = 0; sim_said("sent"); printf("  said sent\n"); }
    static uint32_t answered;
    if (answered != s_replies) { answered = s_replies; s_scene = 0; }
    if (s_job && (s_job_ms += ms) > 800) {
        s_res = (net_result_t){ s_job, true, 200 };
        s_res_seq++;
        s_job = s_job_ms = 0;
    }
}

EMSCRIPTEN_KEEPALIVE int web_step(int ms) {
    if (ms > 200) ms = 200;
    world(ms);
    if (s_boot_ms > 0) {
        s_us += ms * 1000;
        lv_timer_handler();
        if ((s_boot_ms -= ms) <= 0) { ui_boot_done(); ui_go_home(); }
    } else run(ms);
    lv_refr_now(NULL);
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        uint16_t v = s_asleep ? 0 : s_fb[i];
        s_rgba[i * 4] = (uint8_t)((v >> 11) * 255 / 31);
        s_rgba[i * 4 + 1] = (uint8_t)((v >> 5 & 63) * 255 / 63);
        s_rgba[i * 4 + 2] = (uint8_t)((v & 31) * 255 / 31);
        s_rgba[i * 4 + 3] = 255;
    }
    return g_ui.page;
}

EMSCRIPTEN_KEEPALIVE void web_key(int kind, int btn) {
    if (s_asleep || kind == KB_ACT_EMERGENCY) { s_asleep = 0; s_last_request = KB_REQ_REBOOT; return; }
    if (s_boot_ms <= 0) ui_handle_action(kind, btn);
}
EMSCRIPTEN_KEEPALIVE void web_open(int page, int param) {
    ui_boot_done();
    s_visit_ms = s_rush = s_quiet = s_boot_ms = s_asleep = s_job = s_job_ms = s_scene = s_talk_end = s_offer = s_then = s_spoken = 0;
    g_ui.toast[0] = 0;
    ui_go_home();
    if (page == PG_HOME) g_ui.sel = param;
    if (page > 1) ui_open_from_item(page, param);
}
EMSCRIPTEN_KEEPALIVE void web_alert(int state) {
    web_open(PG_HOME, 0);
    s_scene = state == AGENT_ASK ? 1 : state == AGENT_LIMIT ? 2 : 3;
    if (state == AGENT_ASK) s_offer = 2;
    sim_alert(state, 754);
}
EMSCRIPTEN_KEEPALIVE void web_answer(int offer) {
    web_open(PG_HOME, 0);
    s_scene = 1;
    s_offer = offer;
    int c[AGENT_STATES];
    link_agent_t a[LINK_MAX_AGENTS];
    link_agents(a, c);
    ui_open_from_item(PG_AGENT, (int)agent_key(a[0].id));
}
EMSCRIPTEN_KEEPALIVE void web_sign(void) {
    web_open(PG_HOME, 0);
    s_has_ssh = 1;
    sim_sign(SSH_LOGIN, "git", "github.com", "git push, Claude Code");
}
EMSCRIPTEN_KEEPALIVE void web_guard(void) {
    web_open(PG_GUARD, 1);
    s_quiet = 1;
    for (int i = 0; i < 100; i++) run(200);                          // it has been watching for a while
    s_visit_ms = 3500;
}
EMSCRIPTEN_KEEPALIVE void web_sunrise(void) {
    web_open(PG_HOME, 0);
    alarm_set((int)((time(NULL) / 60 + s_tz + 5) % 1440) | WAKE_ONCE << 11 | 1 << 13);
    s_rush = 1;
    g_ui.last_activity_ms = (uint32_t)(s_us / 1000) - 61000u;          // it does not disturb anybody at work
}
EMSCRIPTEN_KEEPALIVE void web_lang(int lang) { ui_set_lang(lang); }
EMSCRIPTEN_KEEPALIVE void web_radio(int wifi) {
    s_radio = wifi ? KB_RADIO_WIFI : KB_RADIO_BT;
    s_joined = wifi;
    s_link = !wifi;
    s_hot = s_wait_ms = 0;
}
EMSCRIPTEN_KEEPALIVE int web_lang_now(void) { return s_lang_v; }
EMSCRIPTEN_KEEPALIVE void web_ai(int on) { s_ai = on; }
EMSCRIPTEN_KEEPALIVE void web_ask(char *line) { sim_ask(line); }
EMSCRIPTEN_KEEPALIVE void web_eye(int kind, int x, int y) { sim_eye(kind, x, y); }
EMSCRIPTEN_KEEPALIVE int web_sel(void) { return home_face(g_ui.sel) == FACE_NONE ? 3 : home_face(g_ui.sel); }
