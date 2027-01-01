#include "ui_core.h"
#include "ui_live_api.h"
#include "app_kb.h"
#include "bsp_display.h"
#include "hid_defs.h"
#include "hid_engine.h"
#include "mac_link.h"
#include "net_tools.h"
#include "radio_mgr.h"
#include "senses.h"
#include "store.h"

#include "cJSON.h"
#include <stdio.h>
#include <string.h>

// The assistant on the Mac may look up names, press saved buttons and change settings, but only while somebody waits for it on
// the talk page. Codes and passwords never leave the badge this way: it can only open their page.

static struct { int order; uint32_t seq, since; } s_net_job;     // an HTTP key or a wake packet under way

static void add_name(cJSON *list, int slot, const char *label) {
    char name[34];
    ui_utf8_copy(name, sizeof(name), label);
    cJSON *one = cJSON_CreateArray();
    cJSON_AddItemToArray(one, cJSON_CreateNumber(slot));
    cJSON_AddItemToArray(one, cJSON_CreateString(name));
    cJSON_AddItemToArray(list, one);
}

static cJSON *names_of(const char *kind) {
    static union { kb_totp_rec_t totp; kb_cred_rec_t vault; kb_macro_rec_t macro; kb_skey_rec_t http; } rec;
    cJSON *list = cJSON_CreateArray();
    if (strcmp(kind, "totp") == 0) { for (int i = 0; i < KB_MAX_TOTP; i++) if (store_totp_read(i, &rec.totp) > 0) add_name(list, i, rec.totp.label); }
    else if (strcmp(kind, "vault") == 0) { for (int i = 0; i < KB_MAX_VAULT; i++) if (store_vault_read(i, &rec.vault) > 0) add_name(list, i, rec.vault.label); }
    else if (strcmp(kind, "macro") == 0) { for (int i = 0; i < KB_MAX_MACRO; i++) if (store_macro_read(i, &rec.macro) > 0) add_name(list, i, rec.macro.label); }
    else if (strcmp(kind, "http") == 0) { for (int i = 0; i < KB_MAX_SKEY; i++) if (store_skey_read(i, &rec.http) > 0) add_name(list, i, rec.http.label); }
    else if (strcmp(kind, "wake") == 0) {
        char label[40];
        uint8_t mac[6];
        for (int i = 0; i < KB_MAX_WOL; i++) if (store_wol_read(i, label, sizeof(label), mac) > 0) add_name(list, i, label);
    }
    memset(&rec, 0, sizeof(rec));
    return list;
}

// The name card's own words are the only text in it.
static cJSON *state_of_badge(void) {
    senses_vitals_t v;
    senses_vitals(&v);
    char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    const struct { const char *key; int value; } facts[] = {
        { "bat", v.soc }, { "chg", v.charging }, { "left", v.minutes_left }, { "temp", v.chip_c }, { "rssi", v.rssi }, { "up", (int)v.up_s },
        { "alarm", alarm_get() }, { "due", (int)alarm_due_s() }, { "timer", lab_timer_left() }, { "bl", store_brightness() }, { "vol", store_volume() },
        { "say", store_say() }, { "alerts", store_alerts() }, { "dim", store_sleep_sec() }, { "hide", store_money_hidden() }, { "home", home_pages() }, { "ble", radio_kind() == KB_RADIO_BT },
    };
    cJSON *o = cJSON_CreateObject();
    for (unsigned i = 0; i < sizeof(facts) / sizeof(facts[0]); i++) cJSON_AddNumberToObject(o, facts[i].key, facts[i].value);
    cJSON_AddStringToObject(o, "fw", app_keybox_fw_version());
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddStringToObject(o, "line", line);
    cJSON_AddStringToObject(o, "link", link);
    return o;
}

static const char *name_card(const link_order_t *o) {
    char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    bool is_name = strcmp(o->kind, "name") == 0, is_line = strcmp(o->kind, "line") == 0;
    if (!is_name && !is_line && strcmp(o->kind, "link") != 0) return "unknown";
    if (strlen(o->words) > (is_name ? 40u : is_line ? 60u : 200u)) return "too long";
    store_set_pass(is_name ? o->words : name, is_line ? o->words : line, is_name || is_line ? link : o->words);
    ui_recount_items();
    return "";
}

static const char *add_shortcut(const link_order_t *o) {
    kb_macro_rec_t m = {0};
    if (!kb_spec_ok(o->words)) return "unknown keys";
    if (strlen(o->spec) >= sizeof(m.label) || strlen(o->words) >= sizeof(m.spec) || kb_macro_rec_make(&m, o->spec, o->words) != 0) return "too long";
    return store_macro_add(&m) >= 0 ? "" : "no free place";
}

static const char *press(const link_order_t *o, uint32_t now) {
    bool http = strcmp(o->kind, "http") == 0;
    if (http || strcmp(o->kind, "wake") == 0) {
        if (radio_kind() != KB_RADIO_WIFI || !radio_wifi_connected()) return "no Wi-Fi";
        net_result_t r;
        uint32_t seq = net_tools_result(&r);
        if ((http ? net_tools_fire_skey(o->i) : net_tools_fire_wol(o->i)) != 1) return "busy";
        s_net_job.order = o->n;
        s_net_job.seq = seq;
        s_net_job.since = now;
        return NULL;
    }
    kb_macro_rec_t m = {0};
    if (strcmp(o->kind, "macro") == 0) { if (store_macro_read(o->i, &m) <= 0) return "not found"; }
    else snprintf(m.spec, sizeof(m.spec), "%s", o->spec);
    if (!kb_spec_ok(m.spec)) return "unknown keys";
    return hid_engine_run_macro_spec(m.spec) > 0 ? "" : "no computer takes keys";
}

static void settings(const link_order_t *o) {
    if (o->bl >= 0) {
        store_set_brightness(o->bl);
        bsp_display_backlight((uint8_t)store_brightness());
    }
    if (o->vol >= 0) store_set_volume(o->vol);
    if (o->alerts >= 0 && o->alerts <= 2) store_set_alerts(o->alerts);
    if (o->say >= 0) store_set_say(o->say);
    if (o->dim >= 0) store_set_sleep_sec(o->dim);
    if (o->hide >= 0) store_set_money_hidden(o->hide);
    if (o->home > 0) home_set_pages(o->home);
    if (o->lang[0]) ui_set_lang(strcmp(o->lang, "zh") == 0 ? UI_LANG_ZH : UI_LANG_EN);
}

void assistant_tick(uint32_t now) {
    static uint32_t seen;
    if (s_net_job.order) {
        net_result_t r;
        bool done = net_tools_result(&r) != s_net_job.seq;
        if (done || now - s_net_job.since > 12000u) {
            char err[24] = "";
            if (!done) snprintf(err, sizeof(err), "no answer");
            else if (!r.ok) snprintf(err, sizeof(err), "HTTP status %d", r.http);
            (void)link_answer(s_net_job.order, done && r.ok, err, NULL);
            s_net_job.order = 0;
        }
    }
    uint32_t seq = link_order(NULL);
    if (seq == seen) return;
    static link_order_t o;
    seen = link_order(&o);
    if (!face_live_asking()) { (void)link_answer(o.n, false, "nobody waits", NULL); return; }
    const char *err = "";
    if (strcmp(o.what, "names") == 0) { (void)link_answer(o.n, true, "", names_of(o.kind)); return; }
    if (strcmp(o.what, "state") == 0) { (void)link_answer(o.n, true, "", state_of_badge()); return; }
    if (strcmp(o.what, "card") == 0) err = name_card(&o);
    else if (strcmp(o.what, "add") == 0) err = add_shortcut(&o);
    else if (strcmp(o.what, "press") == 0) err = press(&o, now);
    else if (strcmp(o.what, "set") == 0) settings(&o);
    else if (strcmp(o.what, "timer") == 0 && o.i > 0 && o.i < 86400) lab_timer_start(o.i);
    else if (strcmp(o.what, "alarm") == 0 && o.i >= 0) err = alarm_set(o.i) ? "" : "the badge does not know the time";
    else err = "unknown";
    if (err) (void)link_answer(o.n, !err[0], err, NULL);
}
