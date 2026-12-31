#include "ui_core.h"
#include "mac_link.h"
#include "ui_live_api.h"
#include "kb_input.h"
#include "store.h"
#include "hid_engine.h"
#include "radio_mgr.h"
#include "net_tools.h"
#include "kb_bt.h"

#include "bsp_display.h"
#include "audio_kit.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define ROWS        5
#define ROW_H       47
#define LIST_TOP    45
#define LIST_END    (LIST_TOP + ROWS * ROW_H)
#define DIMMED_BL   4

UiState g_ui = { .page = PG_HOME, .dirty = true };

static int s_lang = -1;
static volatile bool s_lang_changed;   // set from the serial task as well
static bool s_dimmed, s_dark;
static int s_top;                    // first visible row
static int s_bar, s_slid;            // where the white bar and the list are now, in pixels of the list
static bool s_fresh;                 // a new page: nothing glides
static uint32_t s_sel_since_ms;      // restarts the scrolling of a long label
static uint32_t s_last_draw_ms;
static uint32_t s_last_refill_ms;
static uint32_t s_last_wifi_scan_ms;
static uint32_t s_last_scan_policy_ms;
static uint32_t s_seen_result;

static uint32_t uim_now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

int ui_lang(void) {
    if (s_lang < 0) s_lang = store_lang();
    return s_lang;
}

void ui_set_lang(int lang) {
    s_lang = lang == UI_LANG_ZH ? UI_LANG_ZH : UI_LANG_EN;
    store_set_lang(s_lang);
    s_lang_changed = true;
}

static bool is_menu(int pg) { return pg >= PG_HOME && pg <= PG_MENU_LAST; }
static bool is_live(int pg) { return keys_live_owns(pg) || radio_live_owns(pg) || lab_live_owns(pg) || face_live_owns(pg) || tool_live_owns(pg) || ssh_live_owns(pg) || senses_live_owns(pg); }

static const char *menu_title(int pg) {
    switch (pg) {
        case PG_KEYS:       return T("Keys", "密钥");
        case PG_TOTP_MENU:  return T("2FA codes", "动态验证码");
        case PG_VAULT_MENU: return T("Passwords", "密码库");
        case PG_MACRO_MENU: return T("Shortcuts", "快捷键");
        case PG_HTTP_MENU:  return T("HTTP keys", "HTTP 按键");
        case PG_REMOTES:    return T("Remote", "遥控");
        case PG_WIFI_MENU:  return "Wi-Fi";
        case PG_WOL_MENU:   return T("Wake a PC", "唤醒电脑");
        case PG_BLE_MENU:   return T("Bluetooth", "蓝牙");
        case PG_LAB_MENU:   return T("Tools", "工具");
        case PG_GAMES_MENU: return T("Games", "游戏");
        case PG_SETTINGS:   return T("Settings", "设置");
        case PG_HOME_PAGES: return T("Home pages", "主屏页面");
        case PG_WIFI_SCAN:  return T("Networks", "附近网络");
        case PG_MAC_BRIDGE: return T("Mac keys", "Mac 按钮");
        case PG_AGENTS:     return T("Agents", "Agent");
        case PG_TODAY:      return T("Today", "今天");
        case PG_EXTRAS:     return T("Extras", "更多");
        default:            return "KeyBox";
    }
}

// ---------- list state ----------

void ui_recount_items(void) {
    uint32_t key = (g_ui.item_count > 0 && g_ui.sel >= 0 && g_ui.sel < g_ui.item_count) ? g_ui.items[g_ui.sel].key : 0;
    int n = 0;
    catalog_fill(g_ui.page, g_ui.items, &n);
    g_ui.item_count = n;
    if (key) {
        for (int i = 0; i < n; i++) if (g_ui.items[i].key == key) { g_ui.sel = i; break; }
    }
    if (g_ui.sel >= n) g_ui.sel = n - 1;
    if (g_ui.sel < 0) g_ui.sel = 0;
    g_ui.dirty = true;
}

static uint32_t refill_interval_ms(int page) {
    switch (page) {
        case PG_BLE_MENU: case PG_WIFI_SCAN: case PG_WIFI_MENU: case PG_REMOTES: case PG_MAC_BRIDGE: case PG_HTTP_MENU:
        case PG_HOME: case PG_AGENTS: case PG_TODAY:
            return 1000;
        default:
            return 0;
    }
}

static bool draw_row(const MItem *it, int y, bool sel, uint32_t now) {
    int right = 218;
    if (it->right[0]) {
        int rw = ui_text_width(it->right, F_S), most = 192 - ui_text_width(it->label, F_L);
        if (most < 104) most = 104;
        if (rw > most) rw = most;
        ui_text(it->right, right - rw, y + (ROW_H - ui_font(F_S)->line_height) / 2, rw, AL_LEFT, it->hot ? C_HOT : C_MUTED, F_S);
        right -= rw + 8;
    }
    int w = right - 18, ly = y + (ROW_H - ui_font(F_L)->line_height) / 2;
    uint32_t fg = it->hot ? C_HOT : C_TEXT;
    if (!sel) { ui_text(it->label, 18, ly, w, AL_LEFT, fg, F_L); return false; }
    ui_text_marquee(it->label, 18, ly, w, fg, F_L, s_sel_since_ms, now);
    return ui_text_width(it->label, F_L) > w;
}

static bool draw_list(uint32_t now) {
    if (!ui_begin_bare()) return false;
    int n = g_ui.item_count;
    int max_top = n > ROWS ? n - ROWS : 0;
    if (g_ui.sel < s_top) s_top = g_ui.sel;
    if (g_ui.sel >= s_top + ROWS) s_top = g_ui.sel - ROWS + 1;
    if (s_top > max_top) s_top = max_top;
    if (s_fresh) { s_bar = g_ui.sel * ROW_H; s_slid = s_top * ROW_H; }
    s_fresh = false;
    ui_glide(&s_bar, g_ui.sel * ROW_H);
    ui_glide(&s_slid, s_top * ROW_H);
    bool moving = s_bar != g_ui.sel * ROW_H || s_slid != s_top * ROW_H;
    for (int i = s_slid / ROW_H; i < n && i * ROW_H < s_slid + ROWS * ROW_H; i++)
        moving |= draw_row(&g_ui.items[i], LIST_TOP + i * ROW_H - s_slid, i == g_ui.sel, now);
    int y0 = LIST_TOP + s_bar - s_slid, y1 = y0 + ROW_H;
    if (y0 < LIST_TOP) y0 = LIST_TOP;
    if (y1 > LIST_END) y1 = LIST_END;
    if (n && y1 > y0) ui_select(0, y0, n > ROWS ? 226 : 240, y1 - y0, g_ui.items[g_ui.sel].hot ? C_HOT : C_TEXT);
    if (n && n <= 2) {                                      // hardly anything here yet: company
        ui_fx(LIST_TOP + n * ROW_H, 288);
        if (n == 1) fx_sprite(SP_HUSKY, now, 143);
        else fx_dog(SP_IDLE, now, 142, 0);
    }
    ui_rect(0, 0, 240, LIST_TOP, C_BG, 0);
    ui_rect(0, LIST_END, 240, 320 - LIST_END, C_BG, 0);
    ui_title(ui_caps(menu_title(g_ui.page)));
    if (n > ROWS) {
        int track = ROWS * ROW_H - 12, thumb = track * ROWS / n;
        ui_rect(231, LIST_TOP + 6, 4, track, C_PANEL2, 0);
        ui_rect(231, LIST_TOP + 6 + (track - thumb) * s_slid / (max_top * ROW_H), 4, thumb, C_TEXT, 0);
    }
    if (g_ui.page == PG_HOME_PAGES) ui_legend_row(T("Move", "选择"), T("On/off", "开关"));
    else ui_legend_list();
    ui_end();
    return moving;
}

static void draw_menu(uint32_t now) {
    static bool scrolling;
    static uint32_t awake_ms;                        // the pictures stand still while the screen is dimmed
    if (!s_dimmed) awake_ms = now;
    bool quick = scrolling || ui_moving();
    uint32_t due = s_dimmed ? 1000u : g_ui.page == PG_HOME ? (uint32_t)faces_every() : quick ? 30u : 250u;
    if (!g_ui.dirty && (uint32_t)(now - s_last_draw_ms) < due) return;
    s_last_draw_ms = now;
    g_ui.dirty = false;
    if (g_ui.page == PG_HOME) { scrolling = false; faces_draw_home(awake_ms); }
    else if (g_ui.page == PG_AGENTS && g_ui.item_count && g_ui.items[0].arg == PG_AGENT) {
        scrolling = faces_draw_agents(s_sel_since_ms, now, s_fresh);
        s_fresh = false;
    } else scrolling = draw_list(now);
}

bool ui_is_dimmed(void) { return s_dimmed; }

// ---------- navigation ----------

static void leave_current(void) {
    int pg = g_ui.page;
    if (keys_live_owns(pg)) { keys_live_leave(); hid_engine_abort_queue(); }
    else if (radio_live_owns(pg)) radio_live_leave();
    else if (lab_live_owns(pg)) lab_live_leave();
    else if (face_live_owns(pg)) face_live_leave();
    else if (tool_live_owns(pg)) tool_live_leave();
    else if (ssh_live_owns(pg)) ssh_live_leave();
    else if (senses_live_owns(pg)) senses_live_leave();
    else if (pg == PG_HOME) faces_leave_home();
    else if (pg == PG_AGENTS) link_detail_done();
}

static void go(int page, int param, int sel, bool push_history) {
    if (!is_live(page) && !is_menu(page)) { page = PG_HOME; param = 0; sel = 0; }
    leave_current();
    ui_dissolve();
    s_fresh = true;

    if (push_history) {
        if (g_ui.back_top >= 16) {
            memmove(&g_ui.back[0], &g_ui.back[1], 15 * sizeof(g_ui.back[0]));
            memmove(&g_ui.back_param[0], &g_ui.back_param[1], 15 * sizeof(g_ui.back_param[0]));
            memmove(&g_ui.back_sel[0], &g_ui.back_sel[1], 15 * sizeof(g_ui.back_sel[0]));
            g_ui.back_top = 15;
        }
        int t = g_ui.back_top++;
        g_ui.back[t] = g_ui.page;
        g_ui.back_param[t] = g_ui.param;
        g_ui.back_sel[t] = g_ui.sel;
    }

    uint32_t now = uim_now_ms();
    g_ui.page = page;
    g_ui.param = param;
    g_ui.sel = sel > 0 ? sel : 0;
    g_ui.item_count = 0;
    g_ui.dirty = true;
    g_ui.last_activity_ms = now;
    g_ui.wake_ignore_until_ms = now + 130u;
    s_top = 0;
    s_sel_since_ms = now;
    s_last_refill_ms = now;
    if (page == PG_WIFI_SCAN) s_last_wifi_scan_ms = 0;

    radio_live_scan_sync_policy(page);
    if (keys_live_owns(page)) keys_live_enter(page, param);
    else if (radio_live_owns(page)) radio_live_enter(page, param);
    else if (lab_live_owns(page)) lab_live_enter(page, param);
    else if (face_live_owns(page)) face_live_enter(page, param);
    else if (tool_live_owns(page)) tool_live_enter(page, param);
    else if (ssh_live_owns(page)) ssh_live_enter(page, param);
    else if (senses_live_owns(page)) senses_live_enter(page, param);
    else ui_recount_items();
}

void ui_open_page(int page, int param) { go(page, param, 0, false); }
void ui_open_from_item(int page, int param) { go(page, param, 0, true); }

void ui_go_home(void) {
    g_ui.back_top = 0;
    go(PG_HOME, 0, 0, false);
}

void ui_go_back(void) {
    if (g_ui.back_top <= 0) { ui_go_home(); return; }
    int t = --g_ui.back_top;
    go(g_ui.back[t], g_ui.back_param[t], g_ui.back_sel[t], false);
}

void ui_toast(const char *msg, bool is_warning, uint32_t now_ms) {
    (void)now_ms;
    size_t n = ui_utf8_copy(g_ui.toast, sizeof(g_ui.toast), msg);
    g_ui.toast_warn = is_warning;
    g_ui.toast_until = uim_now_ms() + 1700u + (uint32_t)n * 30u;
    g_ui.dirty = true;
}

// ---------- background ----------

void ui_wake(void) {
    g_ui.last_activity_ms = uim_now_ms();
    if (!s_dimmed) return;
    bsp_display_backlight((uint8_t)store_brightness());
    s_dimmed = s_dark = false;
}

void ui_start_dark(void) {
    bsp_display_backlight(0);
    s_dimmed = s_dark = true;
}

bool ui_is_dark(void) { return s_dark; }

static void check_auto_dim(uint32_t now) {
    if (s_dimmed) return;
    if (lab_live_keeps_screen_on()) { g_ui.last_activity_ms = now; return; }
    int limit = store_sleep_sec();
    if (limit > 0 && now - g_ui.last_activity_ms >= (uint32_t)limit * 1000u) {
        bsp_display_backlight(DIMMED_BL);
        s_dimmed = true;
    }
}

const char *ui_no_computer(void) {
    if (link_kind() != LINK_NONE && !link_can_type()) return T("The Mac does not allow keys yet. Run keybox hub-status", "Mac 还没有允许按键，请运行 keybox hub-status");
    return T("No computer connected. Pair Bluetooth or run keybox hub", "没有连接电脑，请配对蓝牙，或在 Mac 上运行 keybox hub");
}

static void announce_network_result(uint32_t now) {
    net_result_t r;
    uint32_t seq = net_tools_result(&r);
    if (seq == s_seen_result) return;
    s_seen_result = seq;
    char msg[96];
    const char *text = msg;
    if (r.kind == NET_RESULT_WOL) {
        text = r.ok ? T("Wake-up signal sent", "唤醒信号已发出") : T("Could not send the wake-up signal", "唤醒信号没有发出去");
    } else if (r.kind == NET_RESULT_CLOCK) {
        text = r.ok ? T("Clock is set", "时间已校准") : T("Time server did not answer", "时间服务器没有响应");
    } else {
        if (r.ok) snprintf(msg, sizeof(msg), T("Done (HTTP %d)", "请求成功（HTTP %d）"), r.http);
        else if (r.http) snprintf(msg, sizeof(msg), T("The server answered with error %d", "服务器返回错误 %d"), r.http);
        else text = T("No answer from the server", "服务器没有响应");
    }
    ui_toast(text, !r.ok, now);
}

static void announce_mac_result(uint32_t now) {
    static uint32_t seen;
    bool ok = false;
    uint32_t seq = link_did(&ok);
    if (seq == seen) return;
    seen = seq;
    ui_toast(ok ? T("Done on the Mac", "Mac 已执行") : T("Allow keys on the Mac first: keybox hub-status", "请先在 Mac 上允许按键：keybox hub-status"), !ok, now);
}

static void announce_wifi_trouble(uint32_t now) {
    switch (radio_wifi_take_trouble()) {
        case RADIO_TROUBLE_PASSWORD:
            ui_toast(T("Wi-Fi password looks wrong", "Wi-Fi 密码可能不对"), true, now);
            break;
        case RADIO_TROUBLE_NOT_FOUND:
            ui_toast(T("Saved Wi-Fi is not in range", "附近没有已保存的 Wi-Fi"), true, now);
            break;
        default:
            break;
    }
}

void ui_tick(uint32_t now_ms) {
    (void)now_ms;
    uint32_t now = uim_now_ms();
    check_auto_dim(now);
    lab_background_tick(now);
    senses_background_tick(now);
    market_rest(now);
    if (!s_dark) {
        ssh_background_tick(now);
        faces_background_tick(now);
    }
    announce_network_result(now);
    announce_mac_result(now);
    announce_wifi_trouble(now);

    if ((uint32_t)(now - s_last_scan_policy_ms) >= 300u) {
        s_last_scan_policy_ms = now;
        radio_live_scan_sync_policy(g_ui.page);
    }
    if (g_ui.page == PG_WIFI_SCAN && !s_dimmed && radio_kind() == KB_RADIO_WIFI &&
        (s_last_wifi_scan_ms == 0 || (uint32_t)(now - s_last_wifi_scan_ms) >= 6000u)) {
        // Refused while a connection is being set up; ask again shortly.
        s_last_wifi_scan_ms = radio_wifi_scan_start() == ESP_OK ? now : now - 5400u;
    }

    if (is_live(g_ui.page)) {
        if (keys_live_owns(g_ui.page)) keys_live_tick(now);
        else if (radio_live_owns(g_ui.page)) radio_live_tick(now);
        else if (face_live_owns(g_ui.page)) face_live_tick(now);
        else if (tool_live_owns(g_ui.page)) tool_live_tick(now);
        else if (ssh_live_owns(g_ui.page)) ssh_live_tick(now);
        else if (senses_live_owns(g_ui.page)) senses_live_tick(now);
        else lab_live_tick(now);
        return;
    }
    if (s_lang_changed) {
        s_lang_changed = false;
        ui_recount_items();
    }
    uint32_t every = refill_interval_ms(g_ui.page);
    if (every && (uint32_t)(now - s_last_refill_ms) >= every) {
        s_last_refill_ms = now;
        ui_recount_items();
    }
    draw_menu(now);
}

void ui_handle_action(int kind, int btn) {
    uint32_t now = uim_now_ms();
    if (kind == KB_ACT_RELEASE) {        // only talking cares when a held OK is let go
        if (g_ui.page == PG_TALK) face_live_key(kind, btn);
        return;
    }
    bool speak = kind == KB_ACT_LONG && btn == KB_BTN_OK && g_ui.page == PG_HOME;
    if (s_dimmed) {                      // the first press only wakes the screen, unless somebody starts to speak
        ui_wake();
        if (speak) { ui_open_from_item(PG_TALK, faces_talk_flags()); return; }
        g_ui.wake_ignore_until_ms = now + 120u;
        return;
    }
    if ((int32_t)(g_ui.wake_ignore_until_ms - now) > 0) return;
    g_ui.last_activity_ms = now;

    if (kind == KB_ACT_LONG && btn == KB_BTN_OK) {
        if (g_ui.page == PG_TALK && face_live_talk_on()) return;
        if (g_ui.page == PG_AGENT && (face_live_back() || face_live_reply())) return;
        if (g_ui.page == PG_MARKET && market_back()) return;
        if (speak) ui_open_from_item(PG_TALK, faces_talk_flags());
        else ui_go_back();
        return;
    }
    if (is_live(g_ui.page)) {
        if (keys_live_owns(g_ui.page)) keys_live_key(kind, btn);
        else if (radio_live_owns(g_ui.page)) radio_live_key(kind, btn);
        else if (face_live_owns(g_ui.page)) face_live_key(kind, btn);
        else if (tool_live_owns(g_ui.page)) tool_live_key(kind, btn);
        else if (ssh_live_owns(g_ui.page)) ssh_live_key(kind, btn);
        else if (senses_live_owns(g_ui.page)) senses_live_key(kind, btn);
        else lab_live_key(kind, btn);
        return;
    }

    int n = g_ui.item_count;
    if (n <= 0) return;
    if (btn == KB_BTN_UP || btn == KB_BTN_DOWN) {
        int dir = btn == KB_BTN_UP ? -1 : 1;
        if (kind == KB_ACT_TAP) {
            g_ui.sel = (g_ui.sel + dir + n) % n;
        } else if (g_ui.page == PG_HOME) {   // holding jumps between the first face and the menu
            g_ui.sel = g_ui.sel < home_faces() && dir > 0 ? home_faces() : 0;
        } else {                         // holding jumps a screenful
            g_ui.sel += dir * (g_ui.page == PG_AGENTS ? 4 : ROWS);
            if (g_ui.sel < 0) g_ui.sel = 0;
            if (g_ui.sel >= n) g_ui.sel = n - 1;
        }
        s_sel_since_ms = now;
        g_ui.dirty = true;
        draw_menu(now);
        return;
    }
    if (kind != KB_ACT_TAP) return;
    MItem chosen = g_ui.items[g_ui.sel];
    if (chosen.kind == IK_OPEN) {
        ui_open_from_item(chosen.arg, chosen.arg2);
    } else {
        int page = g_ui.page;
        menu_run_action(chosen.arg, chosen.arg2);
        if (g_ui.page == page) ui_recount_items();
    }
}
