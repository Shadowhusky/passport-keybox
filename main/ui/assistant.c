#include "ui_core.h"
#include "ui_live_api.h"
#include "bsp_display.h"
#include "hid_defs.h"
#include "hid_engine.h"
#include "mac_link.h"
#include "net_tools.h"
#include "radio_mgr.h"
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
    link_order_t o;
    seen = link_order(&o);
    if (!face_live_asking()) { (void)link_answer(o.n, false, "nobody waits", NULL); return; }
    const char *err = "";
    if (strcmp(o.what, "names") == 0) { (void)link_answer(o.n, true, "", names_of(o.kind)); return; }
    if (strcmp(o.what, "press") == 0) err = press(&o, now);
    else if (strcmp(o.what, "set") == 0) settings(&o);
    else if (strcmp(o.what, "timer") == 0 && o.i > 0 && o.i < 86400) lab_timer_start(o.i);
    else if (strcmp(o.what, "alarm") == 0 && o.i >= 0) err = alarm_set(o.i) ? "" : "the badge does not know the time";
    else err = "unknown";
    if (err) (void)link_answer(o.n, !err[0], err, NULL);
}
