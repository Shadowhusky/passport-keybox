#include "serial_proto.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "screen_snap.h"
#include "app_kb.h"
#include "ui_core.h"
#include "hid_defs.h"
#include "rec_fmt.h"
#include "store.h"
#include "hid_engine.h"
#include "kb_input.h"
#include "mac_link.h"
#include "radio_mgr.h"
#include "kb_bt.h"
#include "bsp_battery.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "cJSON.h"
#include "esp_ota_ops.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/time.h>

#define SP_LINE_CAP       1300
#define SP_READ_CHUNK     256
#define SP_TASK_STACK     6144
#define SP_TASK_PRIO      (tskIDLE_PRIORITY + 5)     // above the drawing: what waits too long is lost
#define SP_ID_MAX_BYTES   64

static SemaphoreHandle_t s_out_mtx = NULL;
static TaskHandle_t s_task_hdl = NULL;
static char s_line[SP_LINE_CAP];
static char s_chunk[SP_READ_CHUNK];
static size_t s_line_len = 0;
static bool s_line_drop = false;
static bool s_started = false;


void serial_proto_line(const char *prefix, const char *body, size_t len)
{
    char out[512];                                  // one write per piece keeps other lines out of short ones
    size_t n = strlen(prefix);
    memcpy(out, prefix, n);
    if (s_out_mtx) xSemaphoreTake(s_out_mtx, portMAX_DELAY);
    for (size_t at = 0; at <= len;) {
        size_t part = len - at < sizeof(out) - n - 1 ? len - at : sizeof(out) - n - 1;
        memcpy(out + n, body + at, part);
        n += part;
        at += part;
        if (at == len) { out[n++] = '\n'; at++; }
        (void)usb_serial_jtag_write_bytes(out, n, pdMS_TO_TICKS(300));
        n = 0;
    }
    if (s_out_mtx) xSemaphoreGive(s_out_mtx);
}


static void sp_emit(cJSON *obj)
{
    if (!obj) return;
    char *s = cJSON_PrintUnformatted(obj);
    const char *body = s ? s : "{\"ok\":false,\"err\":\"json_oom\"}";
    serial_proto_line("KBOUT ", body, strlen(body));
    if (s) cJSON_free(s);
}


static cJSON *sp_add_id(cJSON *r, const cJSON *in)
{
    const cJSON *id = in ? cJSON_GetObjectItem(in, "id") : NULL;
    if (cJSON_IsString(id) && id->valuestring) {
        size_t n = strlen(id->valuestring);
        if (n > SP_ID_MAX_BYTES) {
            n = SP_ID_MAX_BYTES;
            while (n > 0 && ((unsigned char)id->valuestring[n] & 0xC0) == 0x80) n--;
        }
        char buf[SP_ID_MAX_BYTES + 1];
        memcpy(buf, id->valuestring, n);
        buf[n] = '\0';
        cJSON_AddStringToObject(r, "id", buf);
    } else if (cJSON_IsNumber(id)) {
        cJSON_AddNumberToObject(r, "id", id->valuedouble);
    }
    return r;
}


static cJSON *sp_base(const cJSON *in, bool ok)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return NULL;
    cJSON_AddBoolToObject(r, "ok", ok);
    const cJSON *c = in ? cJSON_GetObjectItem(in, "cmd") : NULL;
    if (cJSON_IsString(c) && c->valuestring) {
        size_t n = strlen(c->valuestring);
        if (n > 32) n = 32;
        char buf[33];
        memcpy(buf, c->valuestring, n);
        buf[n] = '\0';
        cJSON_AddStringToObject(r, "cmd", buf);
    }
    sp_add_id(r, in);
    return r;
}


static cJSON *sp_ok(const cJSON *in)
{
    return sp_base(in, true);
}


static cJSON *sp_err(const cJSON *in, const char *err)
{
    cJSON *r = sp_base(in, false);
    if (r) cJSON_AddStringToObject(r, "err", (err && *err) ? err : "error");
    return r;
}


static void sp_emit_err_plain(const char *err)
{
    cJSON *r = sp_err(NULL, err);
    if (r) {
        sp_emit(r);
        cJSON_Delete(r);
    }
}


static const char *jstr(const cJSON *in, const char *key, const char *def)
{
    const cJSON *it = cJSON_GetObjectItem(in, key);
    return (cJSON_IsString(it) && it->valuestring) ? it->valuestring : def;
}


static int jint(const cJSON *in, const char *key, int def)
{
    const cJSON *it = cJSON_GetObjectItem(in, key);
    if (!cJSON_IsNumber(it)) return def;
    double v = it->valuedouble;
    if (!(v == v)) return def;
    if (v >= 2147483647.0) return 2147483647;
    if (v <= -2147483648.0) return -2147483647 - 1;
    return (int)v;
}


static bool jbool(const cJSON *in, const char *key, bool def)
{
    const cJSON *it = cJSON_GetObjectItem(in, key);
    if (cJSON_IsBool(it)) return cJSON_IsTrue(it);
    if (cJSON_IsNumber(it)) return it->valuedouble != 0.0;
    return def;
}


static bool jindex(const cJSON *in, int *out)
{
    const cJSON *it = cJSON_GetObjectItem(in, "index");
    if (!cJSON_IsNumber(it)) return false;
    if (out) *out = jint(in, "index", -1);
    return true;
}


static void copy_lim(char *dst, size_t cap, const cJSON *item)
{
    if (!dst || cap == 0) return;
    const char *src = (cJSON_IsString(item) && item->valuestring) ? item->valuestring : "";
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--;
    }
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}


static cJSON *cmd_status(const cJSON *in)
{
    cJSON *r = sp_base(in, true);
    if (!r) return NULL;
    const char *ver = app_keybox_fw_version();
    cJSON_AddStringToObject(r, "version", ver ? ver : KB_FW_VERSION);

    uint64_t ms = (uint64_t)xTaskGetTickCount() * (uint64_t)portTICK_PERIOD_MS;
    cJSON_AddNumberToObject(r, "uptime_sec", (double)(ms / 1000ULL));

    char plabel[18];
    memset(plabel, 0, sizeof(plabel));
    const esp_partition_t *part = esp_ota_get_running_partition();
    if (part && part->label[0]) {
        size_t pn = strnlen(part->label, sizeof(plabel) - 1);
        memcpy(plabel, part->label, pn);
        plabel[pn] = '\0';
    }
    cJSON_AddStringToObject(r, "partition_label", plabel);
    cJSON_AddStringToObject(r, "hw", "ESP32-C3");

    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) memset(mac, 0, sizeof(mac));
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(r, "mac", mac_str);

    cJSON_AddNumberToObject(r, "batt_soc", bsp_battery_soc());
    cJSON_AddNumberToObject(r, "batt_mv", bsp_battery_mv());
    cJSON_AddNumberToObject(r, "bl", store_brightness());
    cJSON_AddNumberToObject(r, "vol", store_volume());
    cJSON_AddNumberToObject(r, "sleep_sec", store_sleep_sec());
    cJSON_AddNumberToObject(r, "route", store_route());
    cJSON_AddStringToObject(r, "lang", ui_lang() == UI_LANG_ZH ? "zh" : "en");
    cJSON_AddNumberToObject(r, "page", g_ui.page);

    kb_radio_kind_t rk = radio_kind();
    const char *rs = (rk == KB_RADIO_BT) ? "ble" : (rk == KB_RADIO_WIFI) ? "wifi" : "off";
    cJSON_AddStringToObject(r, "radio", rs);
    cJSON_AddBoolToObject(r, "bt_on", kb_bt_is_on());
    cJSON_AddBoolToObject(r, "bt_conn", kb_bt_is_connected());
    cJSON_AddBoolToObject(r, "bt_secure", kb_bt_is_secure());
    cJSON_AddNumberToObject(r, "link", hid_engine_link_state());
    cJSON_AddNumberToObject(r, "hub", link_kind());

    char ip[24];
    ip[0] = '\0';
    radio_wifi_ip(ip, sizeof(ip));
    ip[sizeof(ip) - 1] = '\0';
    cJSON_AddStringToObject(r, "wifi_ip", ip);
    cJSON_AddNumberToObject(r, "free_heap", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(r, "max_free_block", (double)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
    time_t status_now_epoch = time(NULL);
    cJSON_AddNumberToObject(r, "epoch", (double)status_now_epoch);
    cJSON_AddBoolToObject(r, "clock_synced", status_now_epoch >= (time_t)1700000000LL);
    return r;
}


static cJSON *cmd_snap_screen_now(const cJSON *in)
{
    screen_snap_init();
    int queued = screen_snap_request();
    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "snapshot_queued", queued);
    return r;
}

extern volatile uint32_t g_remote_ui_jump;
extern volatile uint32_t g_remote_ui_btn_event;
static cJSON *cmd_remote_ui_key_event(const cJSON *in)
{
    int kd_kind = jint(in, "kind", 1);
    int kd_btn = jint(in, "btn", 2);
    if (kd_kind != KB_ACT_TAP && kd_kind != KB_ACT_LONG && kd_kind != KB_ACT_RELEASE) return sp_err(in, "bad_kind");
    if (kd_btn < 0 || kd_btn > 2) return sp_err(in, "bad_button");
    uint32_t word = ((uint32_t)kd_kind << 16) | ((uint32_t)kd_btn & 0xFFu);
    g_remote_ui_btn_event = word;
    cJSON *r = sp_ok(in);
    return r;
}

static cJSON *cmd_remote_ui_page_jump(const cJSON *in)
{
    int pg = jint(in, "page", -1);
    int pr = jint(in, "p", 0);
    if (pg < 0 || pg > 100 || pr < -32768 || pr > 32767) return sp_err(in, "bad_page");
    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "page", pg);
    uint32_t word = ((uint32_t)((pr + 32768) & 0xFFFF) << 16) | ((uint32_t)pg & 0xFFFFu);
    g_remote_ui_jump = word;
    return r;
}

static cJSON *cmd_bridge_ping(const cJSON *in)
{
    link_note_usb();
    int epoch_set = 0;
    const cJSON *e = cJSON_GetObjectItem(in, "epoch");
    if (cJSON_IsNumber(e) && e->valuedouble >= 1700000000.0 && e->valuedouble < 2100000000.0) {
        time_t ep = (time_t)(int64_t)e->valuedouble;
        time_t cur = time(NULL);
        double delta = (double)ep - (double)cur;
        if (cur < (time_t)1700000000LL || delta > 3.0 || delta < -3.0) {
            struct timeval tv;
            tv.tv_sec = ep;
            tv.tv_usec = 0;
            if (settimeofday(&tv, NULL) == 0) epoch_set = 1;
        }
    }
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "bridge", true);
        cJSON_AddNumberToObject(r, "epoch_set", epoch_set);
    }
    return r;
}


static cJSON *cmd_hub(const cJSON *in)
{
    link_note_usb();
    link_usb_message(cJSON_GetObjectItem(in, "m"));
    return NULL;
}


static cJSON *cmd_pass_set(const cJSON *in)
{
    const char *name = jstr(in, "name", ""), *line = jstr(in, "line", ""), *link = jstr(in, "link", "");
    if (strlen(name) > 40 || strlen(line) > 60 || strlen(link) > 200) return sp_err(in, "too_long");
    store_set_pass(name, line, link);
    ui_recount_items();
    return sp_ok(in);
}


static cJSON *cmd_hid_report(const cJSON *in)
{
    const char *kind = jstr(in, "kind", "");
    if (strcmp(kind, "key") == 0) {
        int mod = jint(in, "mod", 0);
        int key = jint(in, "key", 0);
        if (mod < 0 || mod > 255 || key < 0 || key > 255) return sp_err(in, "bad_key_params");
        int n = hid_engine_send_key((uint8_t)mod, (uint8_t)key);
        cJSON *r = sp_ok(in);
        if (r) cJSON_AddNumberToObject(r, "count", n);
        return r;
    }
    if (strcmp(kind, "consumer") == 0) {
        int usage = jint(in, "usage", -1);
        if (usage < 0 || usage > 65535) return sp_err(in, "bad_usage");
        int n = hid_engine_send_consumer((uint16_t)usage);
        cJSON *r = sp_ok(in);
        if (r) cJSON_AddNumberToObject(r, "count", n);
        return r;
    }
    if (strcmp(kind, "mouse") == 0) {
        int dx = jint(in, "dx", 0), dy = jint(in, "dy", 0), wh = jint(in, "wheel", 0);
        if (dx < -127) dx = -127;
        if (dx > 127) dx = 127;
        if (dy < -127) dy = -127;
        if (dy > 127) dy = 127;
        if (wh < -127) wh = -127;
        if (wh > 127) wh = 127;
        hid_engine_mouse_step((int8_t)dx, (int8_t)dy, (int8_t)wh);
        return sp_ok(in);
    }
    if (strcmp(kind, "click") == 0) {
        hid_engine_mouse_click((uint8_t)(jint(in, "buttons", 0) & 0xFF));
        return sp_ok(in);
    }
    return sp_err(in, "bad_kind");
}


static cJSON *cmd_type_text(const cJSON *in)
{
    const char *text = jstr(in, "text", NULL);
    if (!text || !*text) return sp_err(in, "missing_text");
    int pre_ms = jint(in, "pre_ms", 1500);
    if (pre_ms < 0) pre_ms = 0;
    if (pre_ms > 600000) pre_ms = 600000;
    int n = hid_engine_send_text(text, (uint32_t)pre_ms);
    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "count", n);
    return r;
}


static cJSON *cmd_run_macro(const cJSON *in)
{
    const char *spec = jstr(in, "spec", NULL);
    if (!spec || !*spec) spec = jstr(in, "text", NULL);
    kb_macro_rec_t m;
    memset(&m, 0, sizeof(m));
    if (!spec || !*spec) {
        int idx = -1;
        if (!jindex(in, &idx)) {
            memset(&m, 0, sizeof(m));
            return sp_err(in, "need_index_or_spec");
        }
        if (idx < 0 || idx >= KB_MAX_MACRO) {
            memset(&m, 0, sizeof(m));
            return sp_err(in, "bad_index");
        }
        if (store_macro_read(idx, &m) != 1) {
            memset(&m, 0, sizeof(m));
            return sp_err(in, "macro_not_found");
        }
        spec = m.spec;
    }
    int n = hid_engine_run_macro_spec(spec);
    memset(&m, 0, sizeof(m));
    cJSON *r = (n > 0) ? sp_ok(in) : sp_err(in, "bad_macro_spec");
    if (r) cJSON_AddNumberToObject(r, "queued", n > 0 ? n : 0);
    return r;
}


static cJSON *cmd_wifi_set(const cJSON *in)
{
    const char *ssid = jstr(in, "ssid", NULL);
    if (!ssid || !*ssid) return sp_err(in, "missing_ssid");
    const char *pass = jstr(in, "pass", "");
    store_set_wifi(ssid, pass);

    // Radio switching is deferred to app_main via KB_REQ_TO_WIFI: main stops
    // BLE, starts Wi-Fi STA (radio_wifi_start_sta(true)) with stored creds.
    bool apply = jbool(in, "apply", false);
    if (apply) app_keybox_post_request(KB_REQ_TO_WIFI);

    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "saved", true);
        cJSON_AddBoolToObject(r, "apply", apply);
    }
    return r;
}


static cJSON *cmd_wifi_forget(const cJSON *in)
{
    store_forget_wifi();
    return sp_ok(in);
}


static cJSON *cmd_totp_add(const cJSON *in)
{
    const char *secret = jstr(in, "secret", NULL);
    if (!secret || !*secret) return sp_err(in, "missing_secret");
    int digits = jint(in, "digits", 6);
    int period = jint(in, "period", 30);
    int algo = jint(in, "algo", 0);
    if (jbool(in, "sha256", false)) algo = 1;
    const char *algo_s = jstr(in, "algo", NULL);
    if (algo_s && strcasecmp(algo_s, "sha256") == 0) algo = 1;
    if (algo != 1) algo = 0;

    kb_totp_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (kb_totp_rec_make(&rec, jstr(in, "label", NULL), secret, period, digits, algo) != 0) {
        memset(&rec, 0, sizeof(rec));
        return sp_err(in, "invalid_secret");
    }

    int idx = -1, slot = -1;
    bool has_idx = jindex(in, &idx);
    if (has_idx && idx >= 0) {
        if (idx >= KB_MAX_TOTP) slot = -1;
        else slot = store_totp_save(idx, &rec) ? idx : -1;
    } else {
        slot = store_totp_add(&rec);
    }
    memset(&rec, 0, sizeof(rec));
    if (slot < 0) return sp_err(in, (has_idx && idx >= KB_MAX_TOTP) ? "bad_index" : "save_failed");

    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "slot", slot);
    return r;
}


static cJSON *cmd_totp_del(const cJSON *in)
{
    int idx = jint(in, "index", -1);
    if (idx < 0 || idx >= KB_MAX_TOTP) return sp_err(in, "bad_index");
    return store_totp_del(idx) ? sp_ok(in) : sp_err(in, "delete_failed");
}


static cJSON *cmd_vault_add(const cJSON *in)
{
    kb_cred_rec_t c;
    memset(&c, 0, sizeof(c));
    if (strlen(jstr(in, "username", "")) >= sizeof(c.user) || strlen(jstr(in, "password", "")) >= sizeof(c.pass)) {
        return sp_err(in, "too_long");              // a shortened password would only fail later
    }
    copy_lim(c.label, sizeof(c.label), cJSON_GetObjectItem(in, "label"));
    copy_lim(c.user, sizeof(c.user), cJSON_GetObjectItem(in, "username"));
    copy_lim(c.pass, sizeof(c.pass), cJSON_GetObjectItem(in, "password"));
    c.flags = jbool(in, "auto_enter", true) ? 1 : 0;
    if (!c.label[0]) {
        memset(&c, 0, sizeof(c));
        return sp_err(in, "missing_label");
    }

    int idx = -1, slot = -1;
    bool has_idx = jindex(in, &idx);
    if (has_idx && idx >= 0) {
        if (idx >= KB_MAX_VAULT) slot = -1;
        else slot = store_vault_save(idx, &c) ? idx : -1;
    } else {
        slot = store_vault_add(&c);
    }
    memset(&c, 0, sizeof(c));
    if (slot < 0) return sp_err(in, (has_idx && idx >= KB_MAX_VAULT) ? "bad_index" : "save_failed");

    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "slot", slot);
    return r;
}


static cJSON *cmd_vault_del(const cJSON *in)
{
    int idx = jint(in, "index", -1);
    if (idx < 0 || idx >= KB_MAX_VAULT) return sp_err(in, "bad_index");
    return store_vault_del(idx) ? sp_ok(in) : sp_err(in, "delete_failed");
}


static cJSON *cmd_macro_add(const cJSON *in)
{
    const char *spec = jstr(in, "spec", NULL);
    if (!spec || !*spec) return sp_err(in, "missing_spec");
    if (strlen(spec) >= sizeof(((kb_macro_rec_t *)0)->spec)) return sp_err(in, "too_long");
    if (!kb_spec_ok(spec)) return sp_err(in, "bad_macro_spec");
    kb_macro_rec_t m;
    memset(&m, 0, sizeof(m));
    if (kb_macro_rec_make(&m, jstr(in, "label", NULL), spec) != 0) {
        memset(&m, 0, sizeof(m));
        return sp_err(in, "bad_macro");
    }

    int idx = -1, slot = -1;
    bool has_idx = jindex(in, &idx);
    if (has_idx && idx >= 0) {
        if (idx >= KB_MAX_MACRO) slot = -1;
        else slot = store_macro_save(idx, &m) ? idx : -1;
    } else {
        slot = store_macro_add(&m);
    }
    memset(&m, 0, sizeof(m));
    if (slot < 0) return sp_err(in, (has_idx && idx >= KB_MAX_MACRO) ? "bad_index" : "save_failed");

    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "slot", slot);
    return r;
}


static cJSON *cmd_macro_del(const cJSON *in)
{
    int idx = jint(in, "index", -1);
    if (idx < 0 || idx >= KB_MAX_MACRO) return sp_err(in, "bad_index");
    return store_macro_del(idx) ? sp_ok(in) : sp_err(in, "delete_failed");
}


static cJSON *cmd_skey_set(const cJSON *in)
{
    int idx = -1;
    if (!jindex(in, &idx) || idx < 0 || idx >= KB_MAX_SKEY) return sp_err(in, "bad_index");
    const char *method = jstr(in, "method", "GET");
    if (strcasecmp(method, "GET") != 0 && strcasecmp(method, "POST") != 0) {
        return sp_err(in, "bad_method");
    }
    const char *url = jstr(in, "url", NULL);
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
        return sp_err(in, "invalid_url");
    }
    if (strpbrk(url, " \t\r\n") != NULL || strlen(url) > 219) {
        return sp_err(in, "invalid_url");
    }

    kb_skey_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    const char *mstr = (strcasecmp(method, "POST") == 0) ? "POST" : "GET";
    int rc = kb_skey_rec_make(&rec, jstr(in, "label", NULL), mstr, url,
                              jstr(in, "header", ""), jstr(in, "body", ""));
    if (rc != 0) {
        memset(&rec, 0, sizeof(rec));
        return sp_err(in, "invalid_skey");
    }
    int ok = store_skey_save(idx, &rec);
    memset(&rec, 0, sizeof(rec));
    if (ok != 1) return sp_err(in, "save_failed");

    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "slot", idx);
    return r;
}


static cJSON *cmd_skey_del(const cJSON *in)
{
    int idx = jint(in, "index", -1);
    if (idx < 0 || idx >= KB_MAX_SKEY) return sp_err(in, "bad_index");
    return store_skey_del(idx) ? sp_ok(in) : sp_err(in, "delete_failed");
}


static cJSON *cmd_wol_set(const cJSON *in)
{
    int idx = -1;
    if (!jindex(in, &idx) || idx < 0 || idx >= KB_MAX_WOL) return sp_err(in, "bad_index");
    const char *label = jstr(in, "label", NULL);
    if (!label || !*label || strlen(label) > 28 || strchr(label, '|') != NULL) {
        return sp_err(in, "bad_label");
    }
    const char *mac = jstr(in, "mac", NULL);
    if (!mac || !*mac) return sp_err(in, "missing_mac");
    uint8_t mb[6];
    if (kb_mac_parse(mac, mb) != 0) return sp_err(in, "invalid_mac");
    memset(mb, 0, sizeof(mb));

    if (store_wol_save(idx, label, mac) != 1) return sp_err(in, "save_failed");
    cJSON *r = sp_ok(in);
    if (r) cJSON_AddNumberToObject(r, "slot", idx);
    return r;
}


static cJSON *cmd_wol_del(const cJSON *in)
{
    int idx = jint(in, "index", -1);
    if (idx < 0 || idx >= KB_MAX_WOL) return sp_err(in, "bad_index");
    return store_wol_del(idx) ? sp_ok(in) : sp_err(in, "delete_failed");
}


static cJSON *cmd_config(const cJSON *in)
{
    if (cJSON_GetObjectItem(in, "bl") && cJSON_IsNumber(cJSON_GetObjectItem(in, "bl"))) {
        store_set_brightness(jint(in, "bl", store_brightness()));
    }
    if (cJSON_GetObjectItem(in, "vol") && cJSON_IsNumber(cJSON_GetObjectItem(in, "vol"))) {
        store_set_volume(jint(in, "vol", store_volume()));
    }
    if (cJSON_GetObjectItem(in, "sleep_sec") && cJSON_IsNumber(cJSON_GetObjectItem(in, "sleep_sec"))) {
        store_set_sleep_sec(jint(in, "sleep_sec", store_sleep_sec()));
    }
    if (cJSON_GetObjectItem(in, "tz_min") && cJSON_IsNumber(cJSON_GetObjectItem(in, "tz_min"))) {
        store_set_tz_min(jint(in, "tz_min", store_tz_min()));
    }
    if (cJSON_GetObjectItem(in, "route") && cJSON_IsNumber(cJSON_GetObjectItem(in, "route"))) {
        int route = jint(in, "route", store_route());
        if (route < 0 || route > 2) return sp_err(in, "bad_route");
        store_set_route(route);
    }
    const char *lang = jstr(in, "lang", NULL);
    if (lang) {
        if (strcmp(lang, "zh") != 0 && strcmp(lang, "en") != 0) return sp_err(in, "bad_lang");
        ui_set_lang(strcmp(lang, "zh") == 0 ? UI_LANG_ZH : UI_LANG_EN);
    }
    if (cJSON_GetObjectItem(in, "btname") && cJSON_IsString(cJSON_GetObjectItem(in, "btname"))) {
        store_set_btname(jstr(in, "btname", "KeyBox"));
    }

    const cJSON *iurl = cJSON_GetObjectItem(in, "bridge_url");
    const cJSON *itok = cJSON_GetObjectItem(in, "bridge_token");
    if (iurl || itok) {
        if (iurl && !cJSON_IsString(iurl)) return sp_err(in, "bad_bridge_url");
        if (itok && !cJSON_IsString(itok)) return sp_err(in, "bad_bridge_token");
        char cur_url[192], cur_tok[136];
        memset(cur_url, 0, sizeof(cur_url));
        memset(cur_tok, 0, sizeof(cur_tok));
        store_bridge(cur_url, sizeof(cur_url), cur_tok, sizeof(cur_tok));
        const char *new_url = iurl ? iurl->valuestring : cur_url;
        const char *new_tok = itok ? itok->valuestring : cur_tok;
        store_set_bridge(new_url, new_tok);
        link_forget_pairing_cache();
        memset(cur_tok, 0, sizeof(cur_tok));
    }
    return sp_ok(in);
}


static cJSON *cmd_swap_stock(const cJSON *in)
{
    // Deferred safe jump to factory firmware in main task; factory is never erased.
    app_keybox_post_request(KB_REQ_BOOT_STOCK);
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "queued", true);
        cJSON_AddStringToObject(r, "to", "factory");
    }
    return r;
}


static cJSON *cmd_switch_ble(const cJSON *in)
{
    app_keybox_post_request(KB_REQ_TO_BLE);
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "queued", true);
        cJSON_AddStringToObject(r, "radio", "ble");
    }
    return r;
}


static cJSON *cmd_switch_wifi(const cJSON *in)
{
    // app_main handles KB_REQ_TO_WIFI using stored credentials (STA mode).
    app_keybox_post_request(KB_REQ_TO_WIFI);
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "queued", true);
        cJSON_AddStringToObject(r, "radio", "wifi");
    }
    return r;
}


static cJSON *cmd_forget_bonds(const cJSON *in)
{
    app_keybox_post_request(KB_REQ_FORGET_BONDS);
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "queued", true);
        cJSON_AddStringToObject(r, "note",
            "After Mac forgets pairing, also remove the old entry ('Pairs') in macOS Bluetooth settings "
            "(System Settings > Bluetooth); stale Pairs bonding on Mac can prevent HID keys after re-pairing.");
    }
    return r;
}


static cJSON *cmd_sync_time(const cJSON *in)
{
    app_keybox_post_request(KB_REQ_SYNC_TIME);
    return sp_ok(in);
}


static cJSON *cmd_reboot(const cJSON *in)
{
    app_keybox_post_request(KB_REQ_REBOOT);
    return sp_ok(in);
}


static cJSON *cmd_backup(const cJSON *in)
{
    cJSON *r = sp_ok(in);
    if (!r) return NULL;
    cJSON *data = cJSON_AddObjectToObject(r, "data");
    if (!data) { cJSON_Delete(r); return sp_err(in, "backup_failed"); }
    cJSON_AddNumberToObject(r, "next", store_backup_page(jint(in, "cursor", 0), data));
    return r;
}


typedef cJSON *(*sp_cmd_fn_t)(const cJSON *);
typedef struct { const char *name; sp_cmd_fn_t fn; } sp_cmd_entry_t;

static cJSON *cmd_ap_wifi_setup(const cJSON *in)
{
    app_keybox_post_request(KB_REQ_AP_WIZARD);
    cJSON *r = sp_ok(in);
    if (r) {
        cJSON_AddBoolToObject(r, "ap_setup", true);
        cJSON_AddStringToObject(r, "ssid", "KeyBox-Setup");
        cJSON_AddStringToObject(r, "url", "http://192.168.4.1");
    }
    return r;
}

static const sp_cmd_entry_t s_cmds[] = {
    { "status",        cmd_status },
    { "ap_wifi",       cmd_ap_wifi_setup },
    { "bridge_ping",   cmd_bridge_ping },
    { "hub",           cmd_hub },
    { "pass_set",      cmd_pass_set },
    { "hid_report",    cmd_hid_report },
    { "type_text",     cmd_type_text },
    { "run_macro",     cmd_run_macro },
    { "wifi_set",      cmd_wifi_set },
    { "wifi_forget",   cmd_wifi_forget },
    { "totp_add",      cmd_totp_add },
    { "totp_del",      cmd_totp_del },
    { "vault_add",     cmd_vault_add },
    { "vault_del",     cmd_vault_del },
    { "macro_add",     cmd_macro_add },
    { "macro_del",     cmd_macro_del },
    { "skey_set",      cmd_skey_set },
    { "skey_del",      cmd_skey_del },
    { "wol_set",       cmd_wol_set },
    { "wol_del",       cmd_wol_del },
    { "config",        cmd_config },
    { "swap_stock",    cmd_swap_stock },
    { "switch_ble",    cmd_switch_ble },
    { "switch_wifi",   cmd_switch_wifi },
    { "forget_bonds",  cmd_forget_bonds },
    { "sync_time",     cmd_sync_time },
    { "reboot",        cmd_reboot },
    { "backup",        cmd_backup },
    { "snap_screen",    cmd_snap_screen_now },
    { "ui_page",        cmd_remote_ui_page_jump },
    { "ui_key",         cmd_remote_ui_key_event },
};


static void sp_handle_line(const char *line, size_t len)
{
    if (!line || len == 0) return;
    size_t ws = 0;
    while (ws < len && (line[ws] == ' ' || line[ws] == '\t')) ws++;
    if (ws == len) return;

    cJSON *root = cJSON_Parse(line);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        sp_emit_err_plain("parse_error");
        return;
    }

    cJSON *out = NULL;
    const char *cmd = jstr(root, "cmd", NULL);
    if (!cmd) {
        out = sp_err(root, "missing_cmd");
    } else {
        bool found = false;
        for (size_t i = 0; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
            if (strcmp(s_cmds[i].name, cmd) == 0) {
                out = s_cmds[i].fn(root);
                found = true;
                break;
            }
        }
        if (!found) out = sp_err(root, "unknown_cmd");
    }

    if (out) {
        sp_emit(out);
        cJSON_Delete(out);
    }
    cJSON_Delete(root);
}

static __attribute__((unused)) void sp_setup_stdin(void)
{
    if (isatty(STDIN_FILENO)) {
        struct termios tio;
        if (tcgetattr(STDIN_FILENO, &tio) == 0) {
            tio.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ECHONL);
            tio.c_cc[VMIN] = 0;
            tio.c_cc[VTIME] = 0;
            (void)tcsetattr(STDIN_FILENO, TCSANOW, &tio);
        }
    }
    if (fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK) != 0) {
        // Non-fatal; VMIN=0 plus 10ms yields keep reads bounded and non-busy.
    }
}

static void sp_reader_task(void *arg)
{
    (void)arg;
    screen_snap_init();
    uint32_t last_snap_poll = (uint32_t)xTaskGetTickCount();
    for (;;) {
        uint32_t tnow = (uint32_t)xTaskGetTickCount();
        if ((uint32_t)(tnow - last_snap_poll) >= pdMS_TO_TICKS(120)) {
            last_snap_poll = tnow;
            (void)screen_snap_poll();
        }
        ssize_t n = (ssize_t)usb_serial_jtag_read_bytes(s_chunk, (uint32_t)sizeof(s_chunk), pdMS_TO_TICKS(25));
        if (n > 0) {
            for (ssize_t i = 0; i < n; ++i) {
                char ch = s_chunk[i];
                if (ch == '\0') continue;
                if (ch == '\n' || ch == '\r') {
                    if (s_line_drop) {
                        s_line_drop = false;
                        s_line_len = 0;
                        sp_emit_err_plain("line_too_long");
                    } else if (s_line_len > 0) {
                        s_line[s_line_len] = '\0';
                        sp_handle_line(s_line, s_line_len);
                        s_line_len = 0;
                        s_line[0] = '\0';
                    }
                } else if (!s_line_drop) {
                    if (s_line_len + 1 < SP_LINE_CAP) {
                        s_line[s_line_len++] = ch;
                        s_line[s_line_len] = '\0';
                    } else {
                        s_line_drop = true;
                        s_line_len = 0;
                    }
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

void serial_proto_init(void)
{
    if (s_started) return;
    if (!s_out_mtx) s_out_mtx = xSemaphoreCreateMutex();

    store_init();
    usb_serial_jtag_driver_config_t ucfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ucfg.tx_buffer_size = 2048;
    ucfg.rx_buffer_size = 4096;          // the driver throws away what does not fit: five lines of speech do
    esp_err_t derr = usb_serial_jtag_driver_install(&ucfg);
    if (derr != ESP_OK && derr != ESP_ERR_INVALID_STATE) {
        ESP_LOGW("SERIAL_PROTO", "install driver returned %s", esp_err_to_name(derr));
    }
    s_line_len = 0;
    s_line[0] = '\0';
    s_line_drop = false;

    BaseType_t ok = xTaskCreate(sp_reader_task, "serial_proto", (uint32_t)SP_TASK_STACK,
                                NULL, (UBaseType_t)SP_TASK_PRIO, &s_task_hdl);
    if (ok == pdPASS) s_started = true;
    ESP_LOGI("SERIAL_PROTO", "reader task creation ok=%d stackFreeStartup ready", (int)ok);
}
