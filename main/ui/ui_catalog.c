// Menu contents and the actions behind them. Opening a menu never changes the radio.
#include "ui_core.h"
#include "ui_live_api.h"
#include "app_kb.h"
#include "store.h"
#include "rec_fmt.h"
#include "hid_engine.h"
#include "kb_bt.h"
#include "radio_mgr.h"
#include "net_tools.h"
#include "audio_kit.h"
#include "mac_link.h"

#include "esp_err.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

// Action codes for IK_ACTION rows; the comment names what arg2 carries.
enum {
    CODE_FIRE_MACRO = 100,   // macro slot
    CODE_FIRE_SKEY,          // HTTP key slot
    CODE_FIRE_WOL,           // Wake-on-LAN slot
    CODE_RADIO,              // KB_RADIO_BT or KB_RADIO_WIFI
    CODE_JOIN_AP,            // scan result index
    CODE_JOIN_SAVED,
    CODE_ROUTE,
    CODE_VOLUME,
    CODE_SLEEP,
    CODE_SYNC_TIME,
    CODE_MAC_BUTTON,         // index into MAC_ACTIONS
    CODE_LANGUAGE,
    CODE_ALERTS,
    CODE_SAY,
    CODE_HOME_PAGE,          // FACE_
    CODE_EVENT,              // index into today's events
    CODE_WEATHER,
};

static const struct { const char *action, *icon; Tr name; } MAC_ACTIONS[] = {
    { "play_pause", IC_PLAY,        { "Play / Pause", "播放 / 暂停" } },
    { "next",       IC_NEXT,        { "Next track", "下一首" } },
    { "prev",       IC_PREV,        { "Previous track", "上一首" } },
    { "vol_up",     IC_SPEAKER,     { "Volume up", "音量加" } },
    { "vol_down",   IC_SPEAKER_LOW, { "Volume down", "音量减" } },
    { "mute",       IC_MUTE,        { "Mute", "静音" } },
    { "lock",       IC_LOCK,        { "Lock screen", "锁屏" } },
    { "mission",    IC_LAPTOP,      { "Mission Control", "调度中心" } },
};

// Names the badge gives its built-in shortcuts; anything the owner typed is shown as is.
static const Tr BUILTIN_MACROS[] = {
    { "Spotlight", "聚焦搜索" }, { "Lock Screen", "锁屏" }, { "App Switcher", "切换应用" },
    { "Emoji Panel", "表情面板" }, { "Mission Ctrl", "调度中心" }, { "Desktop Reveal", "应用窗口" },
    { "Area Capture", "区域截图" }, { "Copy", "复制" }, { "Paste", "粘贴" },
    { "Play / Pause", "播放 / 暂停" }, { "Mute Toggle", "静音" }, { "Next Track", "下一首" },
};

static uint32_t cat_now_ms(void) { return g_ui.last_activity_ms; }

typedef struct { MItem *out; int n; } List;

static MItem *add(List *l, const char *icon, const char *label, const char *right, int kind, int arg, int arg2) {
    static MItem overflow;
    MItem *it = l->n < UI_MAX_ITEMS ? &l->out[l->n++] : &overflow;
    memset(it, 0, sizeof(*it));
    ui_utf8_copy(it->label, sizeof(it->label), label);
    ui_utf8_copy(it->right, sizeof(it->right), right);
    it->icon = icon;
    it->kind = (uint8_t)kind;
    it->arg = arg;
    it->arg2 = arg2;
    return it;
}
static MItem *open_row(List *l, const char *icon, const char *label, int page, int param) {
    return add(l, icon, label, "", IK_OPEN, page, param);
}
static MItem *doc_row(List *l, const char *label, int doc) {
    return add(l, IC_BOOK, label, "", IK_OPEN, PG_INFO_CARD, doc);
}
static MItem *action_row(List *l, const char *icon, const char *label, const char *right, int code, int arg2) {
    return add(l, icon, label, right, IK_ACTION, code, arg2);
}

static const char *route_name(int route) {
    if (route == 1) return T("Bluetooth", "蓝牙");
    return route == 2 ? T("USB", "USB") : T("Auto", "自动");
}

static void sleep_name(int sec, char *out, size_t cap) {
    if (sec <= 0) snprintf(out, cap, "%s", T("Never", "从不"));
    else if (sec < 60) snprintf(out, cap, T("%d s", "%d 秒"), sec);
    else snprintf(out, cap, T("%d min", "%d 分钟"), sec / 60);
}

static void tz_name(int min, char *out, size_t cap) {
    int a = min < 0 ? -min : min;
    if (min == 0) snprintf(out, cap, "UTC");
    else if (a % 60) snprintf(out, cap, "UTC%c%d:%02d", min < 0 ? '-' : '+', a / 60, a % 60);
    else snprintf(out, cap, "UTC%c%d", min < 0 ? '-' : '+', a / 60);
}

static void wifi_state(char *out, size_t cap) {
    if (radio_kind() != KB_RADIO_WIFI) snprintf(out, cap, "%s", T("Off", "关闭"));
    else if (radio_wifi_connected()) radio_wifi_ip(out, cap);
    else if (radio_ap_netif()) snprintf(out, cap, "%s", T("Hotspot", "热点"));
    else if (radio_wifi_joining()) snprintf(out, cap, "%s", T("Joining", "连接中"));
    else snprintf(out, cap, "%s", T("Not joined", "未连接"));
}

static void radio_switch_row(List *l) {
    bool wifi = radio_kind() == KB_RADIO_WIFI;
    action_row(l, wifi ? IC_BT : IC_WIFI, wifi ? T("Use Bluetooth", "切换到蓝牙") : T("Turn on Wi-Fi", "打开 Wi-Fi"), "",
               CODE_RADIO, wifi ? KB_RADIO_BT : KB_RADIO_WIFI);
}

static void need_wifi_row(List *l) {
    if (radio_kind() == KB_RADIO_WIFI && radio_wifi_connected()) return;
    char st[24];
    wifi_state(st, sizeof(st));
    action_row(l, IC_WIFI, T("Join Wi-Fi", "连接 Wi-Fi"), st, CODE_JOIN_SAVED, 0);
}

static void fill_totp(List *l) {
    for (int i = 0; i < KB_MAX_TOTP; i++) {
        kb_totp_rec_t t;
        if (store_totp_read(i, &t) == 1) open_row(l, IC_SHIELD, t.label[0] ? t.label : T("Account", "账号"), PG_TOTP_LIVE, i);
        memset(&t, 0, sizeof(t));
    }
    add(l, IC_PLUS, T("Add a code", "添加验证码"), "", IK_OPEN, PG_INFO_CARD, DOC_VAULT_TOTP);
}

static void fill_vault(List *l) {
    for (int i = 0; i < KB_MAX_VAULT; i++) {
        kb_cred_rec_t c;
        if (store_vault_read(i, &c) == 1) open_row(l, IC_PASSWORD, c.label, PG_VAULT_LIVE, i);
        memset(&c, 0, sizeof(c));
    }
    add(l, IC_PLUS, T("Add a password", "添加密码"), "", IK_OPEN, PG_INFO_CARD, DOC_VAULT_TOTP);
}

static void fill_macros(List *l) {
    for (int i = 0; i < KB_MAX_MACRO; i++) {
        kb_macro_rec_t m;
        if (store_macro_read(i, &m) != 1 || !m.spec[0]) continue;
        const char *label = m.label[0] ? m.label : T("Shortcut", "快捷键");
        for (size_t k = 0; ui_lang() == UI_LANG_ZH && k < sizeof(BUILTIN_MACROS) / sizeof(BUILTIN_MACROS[0]); k++)
            if (strcmp(label, BUILTIN_MACROS[k].en) == 0) { label = BUILTIN_MACROS[k].zh; break; }
        const char *icon = strncmp(m.spec, "c:", 2) == 0 ? IC_PLAY : (strncmp(m.spec, "text:", 5) == 0 ? IC_CURSOR : IC_CMD);
        action_row(l, icon, label, "", CODE_FIRE_MACRO, i);
    }
    add(l, IC_PLUS, T("Add a shortcut", "添加快捷键"), "", IK_OPEN, PG_INFO_CARD, DOC_MACROS);
}

static void fill_http(List *l) {
    need_wifi_row(l);
    for (int i = 0; i < KB_MAX_SKEY; i++) {
        kb_skey_rec_t k;
        if (store_skey_read(i, &k) == 1 && k.url[0])
            action_row(l, IC_GLOBE, k.label[0] ? k.label : "HTTP", k.method ? "POST" : "GET", CODE_FIRE_SKEY, i);
        memset(&k, 0, sizeof(k));
    }
    add(l, IC_PLUS, T("Add an HTTP key", "添加 HTTP 按键"), "", IK_OPEN, PG_INFO_CARD, DOC_HTTP_WOL);
}

static void fill_wol(List *l) {
    for (int i = 0; i < KB_MAX_WOL; i++) {
        char label[40];
        uint8_t mac[6];
        if (store_wol_read(i, label, sizeof(label), mac) != 1) continue;
        char tail[12];
        snprintf(tail, sizeof(tail), "%02X:%02X", (unsigned)mac[4], (unsigned)mac[5]);
        action_row(l, IC_POWER, label[0] ? label : "PC", tail, CODE_FIRE_WOL, i);
    }
    add(l, IC_PLUS, T("Add a computer", "添加电脑"), "", IK_OPEN, PG_INFO_CARD, DOC_HTTP_WOL);
}

static void fill_wifi_scan(List *l) {
    if (radio_kind() != KB_RADIO_WIFI) {
        radio_switch_row(l);
        return;
    }
    char saved[34];
    store_wifi_ssid(saved, sizeof(saved));
    int n = radio_wifi_scan_refresh();
    for (int i = 0; i < n; i++) {
        const radio_ap_t *ap = radio_wifi_scan_get(i);
        bool mine = saved[0] && strcmp(ap->ssid, saved) == 0;
        char dbm[12];
        snprintf(dbm, sizeof(dbm), "%d", ap->rssi);
        MItem *it = action_row(l, ap->open ? IC_WIFI : IC_LOCK, ap->ssid, mine ? T("Saved", "已保存") : dbm, CODE_JOIN_AP, i);
        it->key = ap->key;
            }
    if (n == 0) add(l, IC_SEARCH, T("Searching...", "正在搜索…"), "", IK_ACTION, 0, 0);
    doc_row(l, T("Add a password", "怎么输入密码"), DOC_WIFI_SETUP);
}

static void fill_ble(List *l) {
    if (radio_kind() != KB_RADIO_BT || !kb_bt_is_on()) {
        action_row(l, IC_BT, T("Turn on Bluetooth", "打开蓝牙"), "", CODE_RADIO, KB_RADIO_BT);
    } else {
        const char *st = kb_bt_is_connected() ? T("Connected", "已连接") : T("Waiting", "等待连接");
        add(l, kb_bt_is_connected() ? IC_BT_ON : IC_BT, T("Pairing", "配对电脑"), st, IK_OPEN, PG_INFO_CARD, DOC_PAIRING);
    }
    open_row(l, IC_TRASH, T("Forget pairings", "清除配对"), PG_CONFIRM, CF_CLEAR_BONDS);
    int n = radio_live_scan_count();
    for (int i = 0; i < n && l->n < UI_MAX_ITEMS; i++) {
        char name[36], dbm[12];
        int rssi = -100;
        uint32_t key = radio_live_scan_item(i, name, &rssi);
        if (!key) continue;
        snprintf(dbm, sizeof(dbm), "%d", rssi);
        MItem *it = add(l, IC_CROSSHAIR, name[0] ? name : T("Unnamed device", "未命名设备"), dbm, IK_OPEN, PG_BLE_TRACKER, (int)key);
        it->key = key;
    }
}

static const char *alerts_name(void) {
    int a = store_alerts();
    return a == ALERTS_OFF ? T("Off", "关") : a == ALERTS_ASKS ? T("Questions", "只提醒提问") : T("All", "全部");
}

void agent_time_text(const link_agent_t *a, char *out, size_t cap);
const char *weather_word(int code);

static void fill_agents(List *l) {
    link_agent_t a[LINK_MAX_AGENTS];
    int c[AGENT_STATES], n = link_agents(a, c);
    for (int i = 0; i < n; i++) {
        char st[32];
        agent_time_text(&a[i], st, sizeof(st));
        MItem *it = add(l, IC_LAPTOP, a[i].name, st, IK_OPEN, PG_AGENT, (int)agent_key(a[i].id));
        it->key = agent_key(a[i].id);
        it->hot = a[i].state == AGENT_ASK;
    }
    action_row(l, IC_BELL, T("Alerts", "提醒"), alerts_name(), CODE_ALERTS, 0);
    doc_row(l, T("How this works", "这是什么"), DOC_HUB);
}

static void event_span(const link_event_t *e, char out[16]) {
    time_t t[2] = { (time_t)e->at + store_tz_min() * 60, (time_t)e->end + store_tz_min() * 60 };
    struct tm a, b;
    gmtime_r(&t[0], &a);
    gmtime_r(&t[1], &b);
    snprintf(out, 16, "%02d:%02d-%02d:%02d", a.tm_hour, a.tm_min, b.tm_hour, b.tm_min);
}

static void fill_today(List *l) {
    static link_today_t d;
    char v[24];
    bool linked = link_today(&d);
    for (int i = 0; linked && i < d.count; i++) {
        event_span(&d.event[i], v);
        v[5] = 0;
        action_row(l, IC_CLOCK, d.event[i].name, v, CODE_EVENT, i);
    }
    if (linked && d.weather) {
        snprintf(v, sizeof(v), "%d°", d.temp);
        action_row(l, IC_SUN, weather_word(d.code), v, CODE_WEATHER, 0);
    }
    open_row(l, IC_MIC, T("Speak a note", "语音笔记"), PG_TALK, TALK_NOTE);
    open_row(l, IC_TIMER, T("Timer", "计时器"), PG_TIMERS, 0);
    doc_row(l, T("Calendar and weather", "日历和天气"), DOC_HUB);
}

static void fill_pass(List *l) {
    char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    if (name[0] && link[0]) open_row(l, IC_QR, "", PG_PASS, 0);
    else open_row(l, IC_QR, "", PG_INFO_CARD, DOC_PASS);
}

static void wifi_share_row(List *l) {
    char ssid[34];
    store_wifi_ssid(ssid, sizeof(ssid));
    open_row(l, IC_QR, T("Share Wi-Fi", "分享 Wi-Fi"), ssid[0] ? PG_WIFI_SHARE : PG_INFO_CARD, ssid[0] ? 0 : DOC_WIFI_SETUP);
}

static int s_home = -1;                               // as store_home() keeps it

static int home_packed(void) {
    if (s_home < 0) s_home = store_home();
    return s_home > 0 ? s_home : 0x321;
}

int home_face(int row) {
    int id = row >= 0 && row < FACE_KINDS ? home_packed() >> (4 * row) & 15 : 0;
    return id > 0 && id <= FACE_KINDS ? id - 1 : FACE_NONE;
}

int home_faces(void) {
    int n = 0;
    while (home_face(n) != FACE_NONE) n++;
    return n;
}

int home_pages(void) { return home_packed(); }

void home_set_pages(int packed) {
    int before = home_faces();
    s_home = packed;
    store_set_home(packed);
    int more = home_faces() - before;
    for (int i = 0; i < g_ui.back_top; i++) if (g_ui.back[i] == PG_HOME && g_ui.back_sel[i] >= before) g_ui.back_sel[i] += more;   // the same row of the menu
}

static void home_toggle(int face, uint32_t now) {
    int packed = 0, n = 0, before = home_faces();
    for (int i = 0; i < before; i++) if (home_face(i) != face) packed |= (home_face(i) + 1) << (4 * n++);
    if (n == before) packed |= (face + 1) << (4 * n++);
    if (!n) { ui_toast(T("One page has to stay", "至少要留一页"), true, now); return; }
    home_set_pages(packed);
}

static void fill_home_pages(List *l) {
    static const struct { const char *icon; Tr name; } FACE[FACE_KINDS] = {
        { IC_LAPTOP, { "Agents", "Agent" } }, { IC_CLOCK, { "Today", "今天" } }, { IC_QR, { "Name card", "名片" } },
        { IC_COIN, { "Investments", "我的持仓" } }, { IC_CHART, { "Markets", "行情" } }, { IC_CHIP, { "Mac status", "Mac 状态" } },
    };
    for (int f = 0; f < FACE_KINDS; f++) {
        char v[24];
        strcpy(v, T("Off", "关"));
        for (int i = 0; i < FACE_KINDS; i++) if (home_face(i) == f) snprintf(v, sizeof(v), T("Page %d", "第 %d 页"), i + 1);
        action_row(l, FACE[f].icon, tr(FACE[f].name), v, CODE_HOME_PAGE, f);
    }
}

static void fill_home_face(List *l, int face) {
    switch (face) {
    case FACE_AGENTS:
        if (link_kind() == LINK_NONE) open_row(l, IC_BOOK, "", PG_INFO_CARD, DOC_HUB);
        else open_row(l, IC_LAPTOP, "", PG_AGENTS, 0);
        break;
    case FACE_TODAY:   open_row(l, IC_CLOCK, "", PG_TODAY, 0); break;
    case FACE_PASS:    fill_pass(l); break;
    case FACE_INVEST:  open_row(l, IC_COIN, "", PG_MARKET, 0); break;
    case FACE_MARKETS: open_row(l, IC_CHART, "", PG_MARKET, 1); break;
    default:           open_row(l, IC_CHIP, "", PG_MAC_STATS, 0); break;
    }
}

static void fill_settings(List *l) {
    char v[24];
    action_row(l, IC_LANG, "Language 语言", T("EN", "中文"), CODE_LANGUAGE, 0);
    open_row(l, IC_SLIDES, T("Home pages", "主屏页面"), PG_HOME_PAGES, 0);
    snprintf(v, sizeof(v), "%d%%", store_brightness());
    add(l, IC_SUN, T("Brightness", "屏幕亮度"), v, IK_OPEN, PG_BRIGHT_SLIDER, 0);
    snprintf(v, sizeof(v), "%d%%", store_volume());
    action_row(l, IC_SPEAKER, T("Volume", "音量"), v, CODE_VOLUME, 0);
    action_row(l, IC_MIC, T("Speak answers", "念出回答"), store_say() ? T("On", "开") : T("Off", "关"), CODE_SAY, 0);
    action_row(l, IC_BELL, T("Agent alerts", "Agent 提醒"), alerts_name(), CODE_ALERTS, 0);
    sleep_name(store_sleep_sec(), v, sizeof(v));
    action_row(l, IC_MOON, T("Dim after", "自动变暗"), v, CODE_SLEEP, 0);
    tz_name(store_tz_min(), v, sizeof(v));
    add(l, IC_GLOBE, T("Time zone", "时区"), v, IK_OPEN, PG_TIMEZONE, 0);
    action_row(l, IC_SYNC, T("Set clock", "校准时间"), "", CODE_SYNC_TIME, 0);
    action_row(l, IC_LINK, T("Send keys via", "按键通道"), route_name(store_route()), CODE_ROUTE, 0);
    doc_row(l, T("About this badge", "关于本机"), DOC_HARDWARE);
    doc_row(l, T("USB and recovery", "USB 与恢复"), DOC_USB_RECOVERY);
    char ssid[34];
    store_wifi_ssid(ssid, sizeof(ssid));
    if (ssid[0]) open_row(l, IC_WIFI_OFF, T("Forget Wi-Fi", "忘记 Wi-Fi"), PG_CONFIRM, CF_FORGET_WIFI);
    open_row(l, IC_SYNC, T("Restart", "重新启动"), PG_CONFIRM, CF_REBOOT_DEVICE);
    open_row(l, IC_MOON, T("Deep sleep", "深度睡眠"), PG_CONFIRM, CF_DEEP_SLEEP);
    open_row(l, IC_UNDO, T("Original firmware", "恢复原厂系统"), PG_CONFIRM, CF_BOOT_STOCK);
}

static const char *alarm_row(char v[24]) {
    if (alarm_due_s()) alarm_time_text(v);
    else v[0] = '\0';
    return v;
}

void catalog_fill(int page, MItem out[UI_MAX_ITEMS], int *out_count) {
    List l = { out, 0 };
    char v[24];
    switch (page) {
    case PG_HOME:
        for (int i = 0; i < home_faces(); i++) fill_home_face(&l, home_face(i));
        open_row(&l, IC_KEY, T("Keys", "密钥"), PG_KEYS, 0);
        open_row(&l, IC_REMOTE, T("Remote", "遥控"), PG_REMOTES, 0);
        wifi_state(v, sizeof(v));
        add(&l, IC_WIFI, "Wi-Fi", v, IK_OPEN, PG_WIFI_MENU, 0);
        add(&l, IC_BT, T("Bluetooth", "蓝牙"), radio_kind() != KB_RADIO_BT || !kb_bt_is_on() ? T("Off", "关闭")
            : kb_bt_is_connected() ? T("Connected", "已连接") : T("Waiting", "等待连接"), IK_OPEN, PG_BLE_MENU, 0);
        open_row(&l, IC_FLASK, T("Tools", "工具"), PG_LAB_MENU, 0);
        open_row(&l, IC_GEAR, T("Settings", "设置"), PG_SETTINGS, 0);
        break;
    case PG_KEYS:
        open_row(&l, IC_SHIELD, T("2FA codes", "动态验证码"), PG_TOTP_MENU, 0);
        open_row(&l, IC_PASSWORD, T("Passwords", "密码库"), PG_VAULT_MENU, 0);
        open_row(&l, IC_LOCK, T("SSH key", "SSH 密钥"), PG_SSH_KEY, 0);
        open_row(&l, IC_CMD, T("Shortcuts", "快捷键"), PG_MACRO_MENU, 0);
        open_row(&l, IC_GLOBE, T("HTTP keys", "HTTP 按键"), PG_HTTP_MENU, 0);
        open_row(&l, IC_POWER, T("Wake a PC", "唤醒电脑"), PG_WOL_MENU, 0);
        open_row(&l, IC_DICE, T("Generator", "随机生成"), PG_KEY_GEN, 0);
        doc_row(&l, T("How to add keys", "怎么添加密钥"), DOC_VAULT_TOTP);
        break;
    case PG_AGENTS: fill_agents(&l); break;
    case PG_TODAY:  fill_today(&l); break;
    case PG_TOTP_MENU:  fill_totp(&l); break;
    case PG_VAULT_MENU: fill_vault(&l); break;
    case PG_MACRO_MENU: fill_macros(&l); break;
    case PG_HTTP_MENU:  fill_http(&l); break;
    case PG_WOL_MENU:   fill_wol(&l); break;
    case PG_REMOTES:
        open_row(&l, IC_PLAY, T("Media", "媒体控制"), PG_MEDIA_REMOTE, 0);
        open_row(&l, IC_SLIDES, T("Slides", "演示翻页"), PG_PRES_REMOTE, 0);
        open_row(&l, IC_MOUSE, T("Mouse", "鼠标"), PG_MOUSE_REMOTE, 0);
        open_row(&l, IC_CMD, T("Shortcuts", "快捷键"), PG_MACRO_MENU, 0);
        open_row(&l, IC_LAPTOP, T("Mac buttons", "Mac 按钮"), PG_MAC_BRIDGE, 0);
        action_row(&l, IC_LINK, T("Send keys via", "按键通道"), route_name(store_route()), CODE_ROUTE, 0);
        doc_row(&l, T("Pair a computer", "怎么配对电脑"), DOC_PAIRING);
        break;
    case PG_WIFI_MENU: {
        wifi_state(v, sizeof(v));
        action_row(&l, IC_WIFI, radio_wifi_connected() ? T("Online", "已连接") : T("Connect", "连接"), v, CODE_JOIN_SAVED, 0);
        open_row(&l, IC_SEARCH, T("Nearby networks", "附近的网络"), PG_WIFI_SCAN, 0);
        wifi_share_row(&l);
        open_row(&l, IC_QR, T("Set up by phone", "用手机设置"), PG_PHONE_SETUP, 0);
        add(&l, IC_PHONE, T("Web page, PIN", "网页和 PIN"), net_web_running() ? T("On", "已开") : "", IK_OPEN, PG_INFO_CARD, DOC_PORTAL_LIVE);
        action_row(&l, IC_CLOCK, T("Set clock", "校准时间"), "", CODE_SYNC_TIME, 0);
        if (radio_kind() == KB_RADIO_WIFI) radio_switch_row(&l);
        doc_row(&l, T("Wi-Fi help", "Wi-Fi 帮助"), DOC_WIFI_SETUP);
        break;
    }
    case PG_WIFI_SCAN: fill_wifi_scan(&l); break;
    case PG_BLE_MENU:  fill_ble(&l); break;
    case PG_LAB_MENU:
        open_row(&l, IC_MIC, T("Speak to type", "说话打字"), PG_TALK, 0);
        open_row(&l, IC_BOOK, T("Speak a note", "语音笔记"), PG_TALK, TALK_NOTE);
        open_row(&l, IC_COIN, T("Investments", "投资行情"), PG_MARKET, 0);
        open_row(&l, IC_CHART, T("Speed test", "网速测试"), PG_SPEED, 0);
        wifi_share_row(&l);
        open_row(&l, IC_QR, T("Copied text", "剪贴板二维码"), PG_CLIP, 0);
        open_row(&l, IC_CHIP, T("Mac status", "Mac 状态"), PG_MAC_STATS, 0);
        add(&l, IC_BELL, T("Alarm", "闹钟"), alarm_row(v), IK_OPEN, PG_ALARM, 0);
        open_row(&l, IC_SHIELD, T("Guard dog", "看门狗"), PG_GUARD, 0);
        open_row(&l, IC_WAVE, T("Sonar", "声呐测距"), PG_SONAR, 0);
        open_row(&l, IC_TIMER, T("Timer", "计时器"), PG_TIMERS, 0);
        open_row(&l, IC_TORCH, T("Torch", "手电筒"), PG_TORCH, 0);
        open_row(&l, IC_BOLT, T("Vitals", "胸牌状态"), PG_VITALS, 0);
        open_row(&l, IC_GAME, T("Extras", "更多"), PG_EXTRAS, 0);
        break;
    case PG_EXTRAS:
        open_row(&l, IC_TROPHY, T("Scoreboard", "记分牌"), PG_SCOREBOARD, 0);
        open_row(&l, IC_DICE, T("Dice and coin", "骰子和硬币"), PG_KEY_GEN, 3);
        open_row(&l, IC_MIC, T("Sound spectrum", "声音频谱"), PG_MIC_VIEW, 0);
        open_row(&l, IC_PIANO, T("Synth", "电子琴"), PG_SYNTH, 0);
        open_row(&l, IC_WAVE, T("Air organ", "隔空琴"), PG_AIR, 0);
        open_row(&l, IC_WAVE, T("Morse code", "摩尔斯电码"), PG_MORSE_VIEW, 0);
        open_row(&l, IC_CHART, T("Channel meter", "信道繁忙度"), PG_RF_CHART, 0);
        open_row(&l, IC_GAME, T("Games", "游戏"), PG_GAMES_MENU, 0);
        break;
    case PG_GAMES_MENU:
        open_row(&l, IC_SNAKE, T("Snake", "贪吃蛇"), PG_SNAKE, 0);
        open_row(&l, IC_BIRD, T("Sky Runner", "飞鸟"), PG_FLAPPY, 0);
        break;
    case PG_SETTINGS: fill_settings(&l); break;
    case PG_HOME_PAGES: fill_home_pages(&l); break;
    case PG_MAC_BRIDGE:
        need_wifi_row(&l);
        for (size_t i = 0; i < sizeof(MAC_ACTIONS) / sizeof(MAC_ACTIONS[0]); i++)
            action_row(&l, MAC_ACTIONS[i].icon, tr(MAC_ACTIONS[i].name), "", CODE_MAC_BUTTON, (int)i);
        doc_row(&l, T("Set up the Mac", "在 Mac 上设置"), DOC_HUB);
        break;
    default:
        break;
    }
    *out_count = l.n;
}

static bool wifi_ready(void) {
    uint32_t now = cat_now_ms();
    if (radio_kind() == KB_RADIO_WIFI && radio_wifi_connected()) return true;
    if (radio_wifi_joining()) {
        ui_toast(T("Still joining Wi-Fi, try again in a moment", "正在连接 Wi-Fi，请稍后再按"), false, now);
        return false;
    }
    char ssid[34];
    store_wifi_ssid(ssid, sizeof(ssid));
    if (!ssid[0]) {
        ui_toast(T("No Wi-Fi saved yet. Open Wi-Fi, Set up by phone", "还没有保存 Wi-Fi，请到 Wi-Fi 里用手机设置"), true, now);
        return false;
    }
    app_keybox_post_request(KB_REQ_TO_WIFI);
    ui_toast(T("Joining Wi-Fi first, then press again", "先连接 Wi-Fi，连上后再按一次"), false, now);
    return false;
}

static void queued_toast(int queued) {
    ui_toast(queued ? T("Sending...", "正在发送…") : T("Busy, try again", "正忙，请再试一次"), !queued, cat_now_ms());
}

static void join_ap(int i) {
    uint32_t now = cat_now_ms();
    const radio_ap_t *ap = radio_wifi_scan_get(i);
    if (!ap) return;
    char saved[34], pass[66] = {0};
    store_wifi_ssid(saved, sizeof(saved));
    bool mine = saved[0] && strcmp(ap->ssid, saved) == 0;
    if (!mine && !ap->open) {
        ui_open_from_item(PG_INFO_CARD, DOC_WIFI_SETUP);
        ui_toast(T("This network needs a password", "这个网络需要密码"), true, now);
        return;
    }
    if (mine) store_wifi_pass(pass, sizeof(pass));
    esp_err_t e = radio_wifi_connect(ap->ssid, pass);
    memset(pass, 0, sizeof(pass));
    ui_toast(e == ESP_OK ? T("Joining...", "正在连接…") : T("Could not join", "连接失败"), e != ESP_OK, now);
}

void menu_run_action(int code, int arg2) {
    uint32_t now = cat_now_ms();
    switch (code) {
    case CODE_FIRE_MACRO: {
        kb_macro_rec_t m;
        if (store_macro_read(arg2, &m) != 1) return;
        if (hid_engine_link_state() == 0) {
            ui_toast(ui_no_computer(), true, now);
            return;
        }
        int n = hid_engine_run_macro_spec(m.spec);
        ui_toast(n > 0 ? T("Sent", "已发送") : T("This shortcut is not valid", "快捷键格式不正确"), n <= 0, now);
        return;
    }
    case CODE_FIRE_SKEY:
        if (wifi_ready()) queued_toast(net_tools_fire_skey(arg2));
        return;
    case CODE_FIRE_WOL:
        if (wifi_ready()) queued_toast(net_tools_fire_wol(arg2));
        return;
    case CODE_MAC_BUTTON: {
        if (link_mac_action(MAC_ACTIONS[arg2].action)) return;
        ui_toast(link_paired() ? T("The Mac is not connected. Run keybox hub there", "没有连上 Mac，请在 Mac 上运行 keybox hub")
                               : T("Set up the Mac first: see the last row", "请先设置 Mac：看最后一行"), true, now);
        return;
    }
    case CODE_RADIO:
        app_keybox_post_request(arg2 == KB_RADIO_WIFI ? KB_REQ_TO_WIFI : KB_REQ_TO_BLE);
        ui_toast(arg2 == KB_RADIO_WIFI ? T("Turning on Wi-Fi. Bluetooth pauses", "正在打开 Wi-Fi，蓝牙会暂停")
                                       : T("Turning on Bluetooth", "正在打开蓝牙"), false, now);
        return;
    case CODE_JOIN_AP:
        join_ap(arg2);
        return;
    case CODE_JOIN_SAVED:
        if (radio_kind() == KB_RADIO_WIFI && radio_wifi_connected()) {
            ui_open_from_item(PG_INFO_CARD, DOC_PORTAL_LIVE);
            return;
        }
        (void)wifi_ready();
        return;
    case CODE_SYNC_TIME:
        if (wifi_ready()) queued_toast(net_tools_sync_now(false));
        return;
    case CODE_ROUTE:
        store_set_route((store_route() + 1) % 3);
        return;
    case CODE_VOLUME: {
        int v = store_volume() / 10 * 10 + 10;
        store_set_volume(v > 100 ? 0 : v);
        (void)audio_kit_beep(880, 80);
        return;
    }
    case CODE_SLEEP: {
        static const int choices[] = { 0, 60, 120, 300, 900 };
        int cur = store_sleep_sec(), next = 0;
        for (int i = 0; i < 5; i++) if (choices[i] > cur) { next = choices[i]; break; }
        store_set_sleep_sec(next);
        return;
    }
    case CODE_HOME_PAGE: home_toggle(arg2, now); break;
    case CODE_SAY:
        store_set_say(!store_say());
        if (store_say() && !store_volume()) ui_toast(T("The volume is 0", "音量是 0，听不到"), true, now);
        return;
    case CODE_ALERTS:
        store_set_alerts((store_alerts() + 1) % 3);
        return;
    case CODE_EVENT: {
        static link_today_t d;
        if (!link_today(&d) || arg2 >= d.count) return;
        char when[16], msg[96];
        event_span(&d.event[arg2], when);
        snprintf(msg, sizeof(msg), "%s\n%s", when, d.event[arg2].where[0] ? d.event[arg2].where : d.event[arg2].name);
        ui_toast(msg, false, now);
        return;
    }
    case CODE_WEATHER: {
        static link_today_t d;
        if (!link_today(&d)) return;
        char msg[64];
        snprintf(msg, sizeof(msg), T("Today %d° to %d°", "今天 %d° 到 %d°"), d.low, d.high);
        ui_toast(msg, false, now);
        return;
    }
    case CODE_LANGUAGE:
        ui_set_lang(ui_lang() == UI_LANG_ZH ? UI_LANG_EN : UI_LANG_ZH);
        return;
    default:
        return;
    }
}

// ---------- live network card ----------

static const char *portal_doc(void) {
    static char doc[420];
    char ip[24];
    radio_wifi_ip(ip, sizeof(ip));
    if (!net_web_running()) {
        return T("The web page is off.\n"
                 "It starts by itself when the badge joins your Wi-Fi.\n"
                 "# No Wi-Fi yet?\n"
                 "Go back and choose Set up by phone.",
                 "网页还没有开启。\n"
                 "胸牌连上你的 Wi-Fi 后，网页会自动开启。\n"
                 "# 还没有连 Wi-Fi？\n"
                 "返回上一页，选择“用手机设置”。");
    }
    snprintf(doc, sizeof(doc),
             T("# Open on your phone\n$ http://%s\n# PIN\n$ %06u\nThe phone must be on the same Wi-Fi as the badge. The PIN changes each time Wi-Fi connects.",
               "# 用手机打开\n$ http://%s\n# PIN\n$ %06u\n手机要和胸牌连同一个 Wi-Fi。每次重新联网，PIN 都会更换。"),
             ip[0] ? ip : "192.168.4.1", (unsigned)(app_keybox_web_pin() % 1000000u));
    return doc;
}

extern const char *ui_help_doc(int doc_id);
const char *help_card_body(int doc_id) { return doc_id == DOC_PORTAL_LIVE ? portal_doc() : ui_help_doc(doc_id); }

const char *help_card_title(int doc_id) {
    switch (doc_id) {
        case DOC_PAIRING:      return T("Pairing", "配对电脑");
        case DOC_WIFI_SETUP:   return T("Wi-Fi", "设置 Wi-Fi");
        case DOC_VAULT_TOTP:   return T("Add keys", "添加密钥");
        case DOC_HTTP_WOL:     return T("HTTP keys", "HTTP 与唤醒");
        case DOC_HARDWARE:     return T("About", "关于本机");
        case DOC_USB_RECOVERY: return T("Recovery", "USB 与恢复");
        case DOC_MACROS:       return T("Shortcuts", "快捷键");
        case DOC_HUB:          return T("Link the Mac", "连接 Mac");
        case DOC_PASS:         return T("Your pass", "你的名片");
        default:               return T("Web page", "网页地址");
    }
}
