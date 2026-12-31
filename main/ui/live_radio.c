// Wi-Fi channel meter and Bluetooth device finder, plus the device list shared with the Bluetooth menu.
#include "ui_core.h"
#include "ui_live_api.h"
#include "kb_bt.h"
#include "kb_input.h"
#include "radio_mgr.h"
#include "audio_kit.h"
#include "app_kb.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#include <string.h>
#include <stdio.h>

#define SCAN_MAX     20
#define SCAN_AGE_MS  12000u
#define FRESH_MS     3500u
#define SAMPLE_MS    110u

typedef struct {
    char name[30];
    uint8_t addr[6];
    int rssi;
    uint32_t key;
    uint32_t seen_ms;
} Dev;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static Dev s_dev[SCAN_MAX];          // strongest first, guarded by s_mux
static int s_dev_n;
static bool s_scanning;

static struct {                      // guarded by s_mux
    uint32_t key;
    char name[30];
    uint8_t addr[6];
    int avg;
    uint32_t seen_ms;
} s_target;

static int s_page;
static bool s_draw_now;
static uint32_t s_draw_ms, s_enter_ms;

static bool s_sound;
static uint32_t s_beep_ms, s_glide_ms;

static bool s_paused, s_smooth, s_was_bt, s_meter_ok;
static uint32_t s_bar[13], s_peak[13];
static uint32_t s_sample_ms;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

static void toast(const char *msg, bool warn) {
    ui_toast(msg, warn, 0);
    s_draw_now = true;
}

static uint32_t addr_key(const uint8_t addr[6]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; i++) h = (h ^ addr[i]) * 16777619u;
    return h ? h : 1u;
}

// ---------- device list ----------

static void drop_locked(int i) {
    for (; i + 1 < s_dev_n; i++) s_dev[i] = s_dev[i + 1];
    s_dev_n--;
}

static void prune_locked(uint32_t now) {
    for (int i = s_dev_n - 1; i >= 0; i--)
        if ((int32_t)(now - s_dev[i].seen_ms) > (int32_t)SCAN_AGE_MS) drop_locked(i);
}

// Runs in the NimBLE task: no LVGL, flash or blocking calls.
static void on_advert(const uint8_t addr[6], uint8_t addr_type, int rssi, const char *name, void *user) {
    (void)addr_type;
    (void)user;
    if (!addr) return;
    Dev d = { .rssi = rssi, .key = addr_key(addr), .seen_ms = clock_ms() };
    memcpy(d.addr, addr, 6);
    size_t len = ui_utf8_copy(d.name, sizeof(d.name), name);
    while (len > 0 && d.name[len - 1] == ' ') d.name[--len] = '\0';

    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_dev_n; i++) {
        if (s_dev[i].key != d.key) continue;
        if (!d.name[0]) memcpy(d.name, s_dev[i].name, sizeof(d.name));
        d.rssi = (s_dev[i].rssi * 3 + rssi) / 4;
        drop_locked(i);
        break;
    }
    int at = s_dev_n;
    while (at > 0 && s_dev[at - 1].rssi < d.rssi) at--;
    if (at < SCAN_MAX) {
        for (int i = s_dev_n < SCAN_MAX ? s_dev_n : SCAN_MAX - 1; i > at; i--) s_dev[i] = s_dev[i - 1];
        s_dev[at] = d;
        if (s_dev_n < SCAN_MAX) s_dev_n++;
    }
    if (s_target.key == d.key) {
        s_target.avg = s_target.seen_ms ? (s_target.avg * 3 + rssi) / 4 : rssi;
        s_target.seen_ms = d.seen_ms;
        if (d.name[0]) memcpy(s_target.name, d.name, sizeof(d.name));
        memcpy(s_target.addr, addr, 6);
    }
    portEXIT_CRITICAL(&s_mux);
}

void radio_live_scan_sync_policy(int page) {
    bool want = page == PG_BLE_MENU || page == PG_BLE_TRACKER;
    if (!want) {
        if (s_scanning) kb_bt_scan_stop();
        s_scanning = false;
        return;
    }
    if (radio_kind() != KB_RADIO_BT || !kb_bt_is_on()) { s_scanning = false; return; }
    if (!s_scanning || !kb_bt_scan_running())
        s_scanning = kb_bt_scan_start(on_advert, NULL) == ESP_OK || kb_bt_scan_running();
}

int radio_live_scan_count(void) {
    portENTER_CRITICAL(&s_mux);
    prune_locked(clock_ms());
    int n = s_dev_n;
    portEXIT_CRITICAL(&s_mux);
    return n;
}

uint32_t radio_live_scan_item(int idx, char name_out[36], int *rssi_out) {
    Dev d = { .rssi = -100 };
    portENTER_CRITICAL(&s_mux);
    if (idx >= 0 && idx < s_dev_n) d = s_dev[idx];
    portEXIT_CRITICAL(&s_mux);
    if (name_out) ui_utf8_copy(name_out, 36, d.name);
    if (rssi_out) *rssi_out = d.rssi;
    return d.key;
}

// ---------- device finder ----------

static void follow(uint32_t key) {
    portENTER_CRITICAL(&s_mux);
    memset(&s_target, 0, sizeof(s_target));
    s_target.key = key;
    s_target.avg = -100;
    for (int i = 0; i < s_dev_n; i++) {
        if (s_dev[i].key != key) continue;
        memcpy(s_target.name, s_dev[i].name, sizeof(s_target.name));
        memcpy(s_target.addr, s_dev[i].addr, 6);
        s_target.avg = s_dev[i].rssi;
        s_target.seen_ms = s_dev[i].seen_ms;
    }
    portEXIT_CRITICAL(&s_mux);
    s_enter_ms = clock_ms();
    s_draw_now = true;
}

static bool follow_rank(int rank) {
    uint32_t key = radio_live_scan_item(rank, NULL, NULL);
    if (key) follow(key);
    return key != 0;
}

static void step_target(int dir) {
    int n = radio_live_scan_count();
    if (n == 0) { toast(T("No devices found yet", "还没有发现设备"), true); return; }
    int at = -1;
    for (int i = 0; i < n; i++) if (radio_live_scan_item(i, NULL, NULL) == s_target.key) at = i;
    (void)follow_rank(at < 0 ? 0 : (at + dir + n) % n);
}

static int strength(int dbm) {
    int v = (dbm + 95) * 100 / 57;
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

static void finder_sound(int dbm, bool fresh, uint32_t now) {
    if (!s_sound || !fresh) { s_beep_ms = now + 150u; return; }
    if ((int32_t)(now - s_beep_ms) < 0) return;
    int near = strength(dbm);                       // closer means higher and faster
    (void)audio_kit_beep(500 + near * 5, 40);
    s_beep_ms = now + 800u - (uint32_t)near * 6u;
}

static void draw_finder(uint32_t now) {
    char name[30], line[48];
    uint8_t mac[6];
    portENTER_CRITICAL(&s_mux);
    int dbm = s_target.avg;
    uint32_t seen = s_target.seen_ms, key = s_target.key;
    memcpy(name, s_target.name, sizeof(name));
    memcpy(mac, s_target.addr, 6);
    portEXIT_CRITICAL(&s_mux);
    bool fresh = seen && now - seen < FRESH_MS;

    ui_text_marquee(!key ? T("Searching", "正在寻找") : name[0] ? name : T("Unnamed device", "未命名设备"), 18, 48, 204, C_TEXT, F_L, s_enter_ms, now);
    const char *word = !fresh ? T("Signal lost", "信号丢失") : dbm >= -50 ? T("Right here", "就在旁边")
                     : dbm >= -68 ? T("Close", "很近") : dbm >= -82 ? T("Further away", "有点远") : T("Far away", "很远");
    // A radar: the rings leave the badge at the bottom, the device comes closer with the signal.
    ui_fx(78, 200);
    int near = strength(dbm), away = 14 + (100 - near) * 42 / 100;
    static int shown;
    if (now - s_enter_ms < 60u) shown = away;
    if (now - s_glide_ms >= 40u) { s_glide_ms = now; ui_glide(&shown, away); }
    for (int r = 14; r <= 56; r += 14) for (int a = -960; a <= 960; a += 16 * 14 / r + 12) fx_dot(60 + r * fx_sin(a) / 4096, 99 - r * fx_cos(a) / 4096, FX_GREY);
    int wave = 6 + (int)(now % 1600u) / 32;
    if (fresh || !key) for (int a = -960; a <= 960; a += 14) fx_shade(60 + wave * fx_sin(a) / 4096, 99 - wave * fx_cos(a) / 4096, 16 - wave / 4, FX_WHITE);
    fx_box(58, 95, 5, 5, FX_WHITE);
    int side = (int)(key % 801u) - 400, x = 60 + shown * fx_sin(side) / 4096, y = 99 - shown * fx_cos(side) / 4096;
    if (fresh) {
        fx_box(x - 3, y - 3, 7, 7, FX_NONE);
        fx_box(x - 2, y - 2, 5, 5, FX_RED);
        if (wave > shown && wave < shown + 14) fx_ping(x, y, 4 + (wave - shown) / 2, FX_RED);
    }
    if (!key) {
        ui_text_wrap(T("Bluetooth devices near you show up here.", "附近的蓝牙设备会显示在这里。"), 18, 212, 204, 2, AL_CENTER, C_TEXT, F_S);
        return;
    }
    ui_text(word, 18, 202, 172, AL_LEFT, fresh ? near >= 79 ? C_HOT : C_TEXT : C_MUTED, F_L);
    ui_icon(s_sound ? IC_SPEAKER : IC_MUTE, 208, 217, 22, s_sound ? C_TEXT : C_MUTED);
    if (fresh) snprintf(line, sizeof(line), "%d dBm   ID %02X:%02X:%02X", dbm, mac[3], mac[4], mac[5]);
    else snprintf(line, sizeof(line), "-- dBm   ID %02X:%02X:%02X", mac[3], mac[4], mac[5]);
    ui_text(line, 18, 230, 204, AL_LEFT, C_MUTED, F_XS);
    ui_text(T("Walk around: the dot comes closer", "走动看看，红点越近就离得越近"), 18, 246, 204, AL_LEFT, C_MUTED, F_XS);
}

// ---------- channel meter ----------

static void sample_channels(uint32_t now) {
    if (s_paused || !s_meter_ok || now - s_sample_ms < SAMPLE_MS) return;
    s_sample_ms = now;
    uint16_t bins[13];
    (void)radio_packet_meter_read(bins);
    for (int i = 0; i < 13; i++) {
        uint32_t v = bins[i];
        if (!s_smooth) s_bar[i] = v;
        else s_bar[i] = v >= s_bar[i] ? (s_bar[i] + v) / 2 : s_bar[i] * 7 / 8;
        s_peak[i] = s_bar[i] >= s_peak[i] ? s_bar[i] : s_peak[i] * 31 / 32;
    }
    s_draw_now = true;
}

static void draw_meter(void) {
    if (!s_meter_ok) {
        ui_icon(IC_WARN, 120, 116, 36, C_HOT);
        ui_text_mid(T("Wi-Fi did not start", "Wi-Fi 没有启动"), 120, 156, 208, C_TEXT, F_M);
        return;
    }
    uint32_t top = 50;
    int busy = 0;
    static const int USUAL[3] = { 0, 5, 10 };       // channels 1, 6 and 11 do not overlap
    int quiet = 0;
    for (int i = 0; i < 13; i++) {
        if (s_peak[i] > top) top = s_peak[i];
        if (s_bar[i] > s_bar[busy]) busy = i;
    }
    for (int i = 1; i < 3; i++) if (s_bar[USUAL[i]] < s_bar[USUAL[quiet]]) quiet = i;
    ui_fx(50, 188);
    fx_box(9, 93, 102, 1, FX_GREY);
    for (int i = 0; i < 13; i++) {
        int x = 9 + i * 8, h = 1 + (int)(s_bar[i] * 62u / top), c = i == busy && s_bar[i] ? FX_RED : i == USUAL[quiet] ? FX_WHITE : FX_GREY;
        for (int k = 0; k < h; k += 3) fx_box(x, 90 - k, 6, 2, c);
        if (s_peak[i] * 62u / top > (uint32_t)h) fx_box(x, 90 - (int)(s_peak[i] * 62u / top), 6, 1, c);
        char num[4];
        snprintf(num, sizeof(num), "%d", i + 1);
        ui_text_mid(num, 24 + i * 16, 196, 18, c == FX_GREY ? C_MUTED : C_TEXT, F_XS);
    }
    char line[48];
    snprintf(line, sizeof(line), T("Busiest: channel %d", "最繁忙：信道 %d"), busy + 1);
    ui_text(line, 18, 212, 204, AL_LEFT, C_HOT, F_S);
    snprintf(line, sizeof(line), T("Best for a router: %d", "路由器推荐用：信道 %d"), USUAL[quiet] + 1);
    ui_text(line, 18, 236, 204, AL_LEFT, C_TEXT, F_S);
    if (s_paused) ui_chip(T("Paused", "已暂停"), 158, 52, 64, 20, C_TEXT, C_INK, F_XS);
}

// ---------- page plumbing ----------

static void draw(uint32_t now) {
    bool meter = s_page == PG_RF_CHART;
    if (!ui_begin(ui_caps(meter ? T("Channels", "信道繁忙度") : T("Finder", "寻找设备")))) return;
    if (meter) {
        draw_meter();
        ui_legend_tap(s_smooth ? T("Raw", "原始") : T("Soft", "平滑"), s_paused ? T("Go on", "继续") : T("Pause", "暂停"),
                      T("Clear", "清零"));
        ui_legend_hold("", "");
    } else {
        draw_finder(now);
        ui_legend_tap(T("Prev", "上一个"), T("Sound", "声音"), T("Next", "下一个"));
        ui_legend_hold("", T("Near", "最近"));
    }
    ui_end();
    s_draw_ms = now;
    s_draw_now = false;
}

bool radio_live_owns(int page) { return page == PG_RF_CHART || page == PG_BLE_TRACKER; }

void radio_live_enter(int page, int param) {
    s_page = page;
    s_enter_ms = clock_ms();
    if (page == PG_RF_CHART) {
        s_paused = false;
        s_smooth = true;
        s_was_bt = radio_kind() != KB_RADIO_WIFI;
        s_sample_ms = s_enter_ms;
        memset(s_bar, 0, sizeof(s_bar));
        memset(s_peak, 0, sizeof(s_peak));
        s_meter_ok = radio_wifi_start_sta(false) == ESP_OK;
        if (s_meter_ok) radio_packet_meter_enable(true);
    } else {
        s_sound = false;
        if (radio_kind() != KB_RADIO_BT) app_keybox_post_request(KB_REQ_TO_BLE);
        follow((uint32_t)param);
        if (!param) (void)follow_rank(0);
    }
    draw(s_enter_ms);
}

void radio_live_leave(void) {
    if (s_page == PG_RF_CHART) {
        radio_packet_meter_enable(false);
        if (s_was_bt) app_keybox_post_request(KB_REQ_TO_BLE);
    }
    s_sound = false;
    portENTER_CRITICAL(&s_mux);
    s_target.key = 0;
    portEXIT_CRITICAL(&s_mux);
    s_page = 0;
}

void radio_live_key(int kind, int btn) {
    bool tap = kind == KB_ACT_TAP;
    if (s_page == PG_RF_CHART) {
        if (!tap) return;
        if (btn == KB_BTN_OK) s_paused = !s_paused;
        else if (btn == KB_BTN_UP) s_smooth = !s_smooth;
        else { memset(s_bar, 0, sizeof(s_bar)); memset(s_peak, 0, sizeof(s_peak)); }
    } else if (tap && btn == KB_BTN_OK) {
        s_sound = !s_sound;
        s_beep_ms = clock_ms();
    } else if (tap) {
        step_target(btn == KB_BTN_UP ? -1 : 1);
    } else if (btn == KB_BTN_DOWN && !follow_rank(0)) {
        toast(T("No devices found yet", "还没有发现设备"), true);
    }
    s_draw_now = true;
}

void radio_live_tick(uint32_t now) {
    if (s_page == PG_RF_CHART) {
        sample_channels(now);
    } else if (s_page == PG_BLE_TRACKER) {
        if (!s_target.key) (void)follow_rank(0);
        int dbm = s_target.avg;
        bool fresh = s_target.seen_ms && now - s_target.seen_ms < FRESH_MS;
        finder_sound(dbm, fresh, now);
    }
    if (s_draw_now || now - s_draw_ms >= (ui_is_dimmed() ? 1000u : 45u)) draw(now);
}
