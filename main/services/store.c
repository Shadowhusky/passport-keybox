#include "store.h"
#include "crypto_hash.h"
#include "bsp_display.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/gcm.h"
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static const char *TAG = "KeyBoxStore";
static const char *PART = "keyvault";
static const char *NSCFG = "kb_cfg";
static const char *NSSEC = "kb_sec";

#define MAX_PLAIN (1000u)
#define MAX_BLOB  (MAX_PLAIN + 32u)

static SemaphoreHandle_t s_lock;
static nvs_handle_t s_cfg_handle;
static nvs_handle_t s_sec_handle;
static bool s_init_done;
static uint8_t s_master_key[32];
static uint8_t s_work[1056];

static void acquire(void) {
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}
static void release_kv(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static void put_u8(const char *key, uint8_t value) {
    nvs_set_u8(s_cfg_handle, key, value);
    nvs_commit(s_cfg_handle);
}
static uint8_t get_u8(const char *key, uint8_t def) {
    uint8_t v = def;
    nvs_get_u8(s_cfg_handle, key, &v);
    return v;
}
static void put_u16c(const char *key, int value) {
    if (value < 0) value = 0;
    if (value > 65535) value = 65535;
    nvs_set_u16(s_cfg_handle, key, (uint16_t)value);
    nvs_commit(s_cfg_handle);
}
static int get_u16c(const char *key, int def) {
    uint16_t v = (uint16_t)def;
    nvs_get_u16(s_cfg_handle, key, &v);
    return (int)v;
}
static void put_i32c(const char *key, int value) {
    nvs_set_i32(s_cfg_handle, key, (int32_t)value);
    nvs_commit(s_cfg_handle);
}
static int get_i32c(const char *key, int def) {
    int32_t v = def;
    nvs_get_i32(s_cfg_handle, key, &v);
    return (int)v;
}
static void put_str_cfgsafe(const char *key, const char *src) {
    nvs_set_str(s_cfg_handle, key, src ? src : "");
    nvs_commit(s_cfg_handle);
}
static int get_str_cfg(const char *key, char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    dst[0] = '\0';
    size_t len = cap;
    if (nvs_get_str(s_cfg_handle, key, dst, &len) != ESP_OK) { dst[0] = '\0'; return 0; }
    return (int)strlen(dst);
}

static void build_slot_name(char *out, char family, int slot) {
    char tail[12];
    snprintf(tail, sizeof(tail), ".%d", slot);
    out[0] = family;
    strcpy(out + 1, tail);
}

static int enc_write(const char *key, const void *plain, size_t plain_len) {
    if (plain_len > MAX_PLAIN) return -1;
    uint8_t iv[12];
    for (int i = 0; i < 12; i++) iv[i] = (uint8_t)(esp_random() & 0xFF);
    uint8_t packet[MAX_BLOB];
    memcpy(packet, iv, 12);

    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int rc = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, s_master_key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, plain_len,
                                      iv, 12, (const unsigned char *)key, strlen(key),
                                      (const unsigned char *)plain, packet + 12, 16, packet + 12 + plain_len);
    }
    mbedtls_gcm_free(&ctx);
    if (rc != 0) {
        memset(packet, 0, sizeof(packet));
        return -2;
    }
    esp_err_t err = nvs_set_blob(s_sec_handle, key, packet, 28 + plain_len);
    if (err == ESP_OK) err = nvs_commit(s_sec_handle);
    memset(packet, 0, sizeof(packet));
    return err == ESP_OK ? 0 : -3;
}

// rc: >=0 plain length, -1 absent, -2 buffer too small, -3 auth/format
static int enc_read(const char *key, void *out, size_t cap) {
    size_t len = sizeof(s_work);
    memset(s_work, 0, sizeof(s_work));
    esp_err_t err = nvs_get_blob(s_sec_handle, key, s_work, &len);
    if (err != ESP_OK || len < 28 || len - 28 > MAX_PLAIN) {
        memset(s_work, 0, sizeof(s_work));
        return -1;
    }
    size_t pl = len - 28;
    if (cap < pl) { memset(s_work, 0, sizeof(s_work)); return -2; }

    uint8_t plain[MAX_PLAIN];
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int rc = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, s_master_key, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_auth_decrypt(&ctx, pl, s_work, 12,
                                     (const unsigned char *)key, strlen(key),
                                     s_work + 12 + pl, 16,
                                     s_work + 12, plain);
    }
    mbedtls_gcm_free(&ctx);
    if (rc != 0) {
        memset(plain, 0, sizeof(plain));
        memset(s_work, 0, sizeof(s_work));
        return -3;
    }
    if (pl > 0 && out) memcpy(out, plain, pl);
    int r = (int)pl;
    memset(plain, 0, sizeof(plain));
    memset(s_work, 0, sizeof(s_work));
    return r;
}


static int get_plain_secret(const char *key, char *out, size_t cap) {
    acquire();
    uint8_t tmp[MAX_PLAIN];
    int len = enc_read(key, tmp, sizeof(tmp));
    if (len < 0) { release_kv(); if (out && cap) out[0] = 0; return -1; }
    if (out && cap > 0) {
        size_t n = (size_t)len < cap - 1 ? (size_t)len : cap - 1;
        memcpy(out, tmp, n); out[n] = 0;
    }
    memset(tmp, 0, (size_t)len);
    release_kv();
    return len;
}

void store_init(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    acquire();
    if (s_init_done) { release_kv(); return; }

    esp_err_t e = nvs_flash_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "default nvs init failed: %s (not erasing stock NVS)", esp_err_to_name(e));
    }

    e = nvs_flash_init_partition(PART);
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs init partition %s needs format: %s (own data partition only)", PART, esp_err_to_name(e));
        nvs_flash_erase_partition(PART);
        e = nvs_flash_init_partition(PART);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "keyvault partition init failed: %s", esp_err_to_name(e));
        release_kv();
        return;
    }
    if (nvs_open_from_partition(PART, NSCFG, NVS_READWRITE, &s_cfg_handle) != ESP_OK ||
        nvs_open_from_partition(PART, NSSEC, NVS_READWRITE, &s_sec_handle) != ESP_OK) {
        ESP_LOGE(TAG, "keyvault nvs namespaces open failed");
        release_kv();
        return;
    }

    size_t ks = 32;
    if (nvs_get_blob(s_cfg_handle, "mkey", s_master_key, &ks) != ESP_OK || ks != 32) {
        for (int i = 0; i < 32; i++) s_master_key[i] = (uint8_t)(esp_random() & 0xFFu);
        nvs_set_blob(s_cfg_handle, "mkey", s_master_key, 32);
        nvs_commit(s_cfg_handle);
    }
    s_init_done = true;
    release_kv();

    // Seed defaults and helpful factory OmniKey macros exactly once.
    acquire();
    if (get_u8("seed", 0) == 0) {
        put_u8("bl", 88);
        put_u8("vol", 75);
        put_u16c("slsec", 0);     // NEVER automatically turn off backlight by default!
        put_i32c("tzmin", 0);     // UTC minutes offset; user configurable from CLI/Settings
        put_u8("route", 0);       // Auto: prefer live BLE HID link, else USB serial bridge
        put_str_cfgsafe("btname", "KeyBox");

        static const struct { const char *label; const char *spec; } defs[] = {
            { "Spotlight",     "cmd+space" },
            { "Lock Screen",   "ctrl+cmd+q" },
            { "App Switcher",  "cmd+tab" },
            { "Emoji Panel",   "ctrl+cmd+space" },
            { "Mission Ctrl",  "ctrl+up" },
            { "Desktop Reveal","ctrl+down" },
            { "Area Capture",  "shift+cmd+4" },
            { "Copy",          "cmd+c" },
            { "Paste",         "cmd+v" },
            { "Play / Pause",  "c:play" },
            { "Mute Toggle",   "c:mute" },
            { "Next Track",    "c:next" },
        };
        int count = (int)(sizeof(defs) / sizeof(defs[0]));
        for (int i = 0; i < count; i++) {
            kb_macro_rec_t m;
            if (kb_macro_rec_make(&m, defs[i].label, defs[i].spec) == 0) {
                uint8_t raw[256];
                int rl = kb_macro_rec_pack(&m, raw, sizeof(raw));
                if (rl > 0) {
                    char nk[16]; build_slot_name(nk, 'm', i);
                    enc_write(nk, raw, (size_t)rl);
                    memset(raw, 0, sizeof(raw));
                }
            }
        }
        put_u8("seed", 1);
    }
    release_kv();
}

int store_brightness(void) { acquire(); int v = get_u8("bl", 88); release_kv(); return v; }
void store_set_brightness(int value) {
    if (value < 5) value = 5;
    if (value > 100) value = 100;
    acquire(); put_u8("bl", (uint8_t)value); release_kv();
    bsp_display_backlight((uint8_t)value);
}
int store_volume(void) { acquire(); int v = get_u8("vol", 75); release_kv(); return v; }
void store_set_volume(int value) {
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    acquire(); put_u8("vol", (uint8_t)value); release_kv();
}
int store_sleep_sec(void) { acquire(); int v = get_u16c("slsec", 0); release_kv(); return v; }
void store_set_sleep_sec(int seconds) {
    if (seconds < 0) seconds = 0;
    acquire(); put_u16c("slsec", seconds); release_kv();
}
int store_tz_min(void) { acquire(); int v = get_i32c("tzmin", 0); release_kv(); return v; }
void store_set_tz_min(int m) { acquire(); put_i32c("tzmin", m); release_kv(); }
int store_route(void) { acquire(); int v = get_u8("route", 0); release_kv(); return v; }
void store_set_route(int m) {
    if (m < 0 || m > 2) return;
    acquire(); put_u8("route", (uint8_t)m); release_kv();
}
int store_lang(void) { acquire(); int v = get_u8("lang", 0); release_kv(); return v == 1 ? 1 : 0; }
void store_set_lang(int lang) { acquire(); put_u8("lang", lang == 1 ? 1 : 0); release_kv(); }
int store_say(void) { acquire(); int v = get_u8("say", 1); release_kv(); return v != 0; }
void store_set_say(int on) { acquire(); put_u8("say", on ? 1 : 0); release_kv(); }
int store_home(void) { acquire(); int v = get_i32c("home", 0); release_kv(); return v; }
void store_set_home(int packed) { acquire(); put_i32c("home", packed); release_kv(); }
int store_money_hidden(void) { acquire(); int v = get_u8("money", 0); release_kv(); return v != 0; }
void store_set_money_hidden(int on) { acquire(); put_u8("money", on ? 1 : 0); release_kv(); }
int store_alerts(void) { acquire(); int v = get_u8("alerts", 0); release_kv(); return v > 2 ? 0 : v; }
void store_set_alerts(int mode) { acquire(); put_u8("alerts", (uint8_t)mode); release_kv(); }
int store_alarm(void) { acquire(); int v = get_i32c("alarm", 0); release_kv(); return v; }
void store_set_alarm(int packed) { acquire(); put_i32c("alarm", packed); release_kv(); }
int store_last_radio(void) { acquire(); int v = get_u8("radio", 0); release_kv(); return v; }
void store_set_last_radio(int kind) {
    if (store_last_radio() == kind) return;
    acquire(); put_u8("radio", (uint8_t)kind); release_kv();
}
void store_pass(char *name, size_t name_cap, char *line, size_t line_cap, char *link, size_t link_cap) {
    acquire();
    get_str_cfg("p_name", name, name_cap);
    get_str_cfg("p_line", line, line_cap);
    get_str_cfg("p_link", link, link_cap);
    release_kv();
}
void store_set_pass(const char *name, const char *line, const char *link) {
    acquire();
    put_str_cfgsafe("p_name", name);
    put_str_cfgsafe("p_line", line);
    put_str_cfgsafe("p_link", link);
    release_kv();
}
void store_btname(char *out, size_t cap) { acquire(); get_str_cfg("btname", out, cap); release_kv(); }
void store_set_btname(const char *name) {
    char t[25]; memset(t, 0, sizeof(t));
    size_t n = name ? strlen(name) : 0;
    if (n > sizeof(t) - 1) {
        n = sizeof(t) - 1;
        while (n > 0 && ((unsigned char)name[n] & 0xC0u) == 0x80u) n--;
    }
    if (n) memcpy(t, name, n); else strcpy(t, "KeyBox");
    acquire(); put_str_cfgsafe("btname", t); release_kv();
}

void store_wifi_ssid(char *out, size_t cap) { acquire(); get_str_cfg("ssid", out, cap); release_kv(); }
int store_wifi_pass(char *out, size_t cap) {
    return get_plain_secret("wpass", out, cap);
}
void store_set_wifi(const char *ssid, const char *pass) {
    char s[34] = {0};
    if (ssid) { strncpy(s, ssid, 32); s[32] = 0; }
    acquire();
    put_str_cfgsafe("ssid", s);
    size_t n = pass ? strlen(pass) : 0;
    enc_write("wpass", pass ? pass : "", n);
    release_kv();
}
void store_forget_wifi(void) {
    acquire();
    put_str_cfgsafe("ssid", "");
    nvs_erase_key(s_sec_handle, "wpass");
    nvs_commit(s_sec_handle);
    release_kv();
}
void store_bridge(char *url_out, size_t url_cap, char *tok_out, size_t tok_cap) {
    acquire();
    get_str_cfg("brurl", url_out, url_cap);
    release_kv();
    get_plain_secret("brtok", tok_out, tok_cap);
}
void store_set_bridge(const char *url, const char *tok) {
    char u[192] = {0};
    if (url) { strncpy(u, url, 191); u[191] = 0; }
    // Strip trailing '/' for tidy client concatenation
    size_t l = strlen(u);
    while (l > 0 && u[l-1] == '/') u[--l] = 0;
    acquire();
    put_str_cfgsafe("brurl", u);
    size_t tn = tok ? strlen(tok) : 0;
    if (tn > 120u) tn = 120u;
    enc_write("brtok", tok ? tok : "", tn);
    release_kv();
}


static int eq_ci_local(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static int find_slot_by_label(int max_slots, int (*rd_label)(int idx, char *label, size_t cap), const char *label) {
    int empty = -1;
    char lb[40];
    for (int i = 0; i < max_slots; i++) {
        int n = rd_label(i, lb, sizeof(lb));
        if (n <= 0) { if (empty < 0) empty = i; continue; }
        if (label && eq_ci_local(lb, label)) return i;
    }
    return empty;
}


static void make_key(char out[16], char fam, int index) {
    snprintf(out, 16, "%c.%d", fam, index);
}

static int label_cred(int idx, char *out, size_t cap) {
    kb_cred_rec_t c;
    if (store_vault_read(idx, &c) != 1) { memset(&c, 0, sizeof c); return 0; }
    int r = (int)strlen(c.label);
    if (out && cap) { snprintf(out, cap, "%s", c.label); }
    memset(&c, 0, sizeof c);
    return r;
}
static int label_totp(int idx, char *out, size_t cap) {
    kb_totp_rec_t t;
    if (store_totp_read(idx, &t) != 1) { memset(&t, 0, sizeof t); return 0; }
    int r = (int)strlen(t.label);
    if (out && cap) snprintf(out, cap, "%s", t.label);
    return r;
}
static int label_macro(int idx, char *out, size_t cap) {
    kb_macro_rec_t m;
    if (store_macro_read(idx, &m) != 1) return 0;
    int r = (int)strlen(m.label);
    if (out && cap) snprintf(out, cap, "%s", m.label);
    return r;
}

// ---------- Vault credentials (v.n) ----------
int store_vault_save(int index, const kb_cred_rec_t *rec) {
    if (!rec || index < 0 || index >= KB_MAX_VAULT) return 0;
    uint8_t raw[512];
    int n = kb_cred_pack(rec, raw, sizeof(raw));
    if (n <= 0) { memset(raw, 0, sizeof(raw)); return 0; }
    char k[16]; make_key(k, 'v', index);
    acquire();
    int ok = (enc_write(k, raw, (size_t)n) == 0);
    release_kv();
    memset(raw, 0, sizeof(raw));
    return ok ? 1 : 0;
}
int store_vault_read(int index, kb_cred_rec_t *out) {
    if (!out || index < 0 || index >= KB_MAX_VAULT) return 0;
    memset(out, 0, sizeof(*out));
    char k[16]; make_key(k, 'v', index);
    uint8_t raw[512];
    acquire();
    int n = enc_read(k, raw, sizeof(raw));
    int ok = (n > 0 && kb_cred_unpack(out, raw, (size_t)n) == 0) && out->label[0];
    release_kv();
    memset(raw, 0, sizeof(raw));
    if (!ok) memset(out, 0, sizeof(*out));
    return ok ? 1 : 0;
}
int store_vault_del(int index) {
    if (index < 0 || index >= KB_MAX_VAULT) return 0;
    char k[16]; make_key(k, 'v', index);
    acquire();
    nvs_erase_key(s_sec_handle, k);
    nvs_commit(s_sec_handle);
    release_kv();
    return 1;
}
int store_vault_add(const kb_cred_rec_t *rec) {
    if (!rec) return -1;
    int slot = find_slot_by_label(KB_MAX_VAULT, label_cred, rec->label);
    if (slot < 0) return -1;
    return store_vault_save(slot, rec) ? slot : -1;
}

// ---------- the SSH key ----------
bool store_ssh_read(uint8_t out[97]) {
    acquire();
    bool ok = enc_read("ssh", out, 97) == 97;
    release_kv();
    if (!ok) memset(out, 0, 97);
    return ok;
}

bool store_ssh_save(const uint8_t in[97]) {
    acquire();
    bool ok = enc_write("ssh", in, 97) == 0;
    release_kv();
    return ok;
}

void store_ssh_del(void) {
    acquire();
    nvs_erase_key(s_sec_handle, "ssh");
    nvs_commit(s_sec_handle);
    release_kv();
}

// ---------- TOTP secrets (t.n) ----------
int store_totp_save(int index, const kb_totp_rec_t *rec) {
    if (!rec || index < 0 || index >= KB_MAX_TOTP) return 0;
    uint8_t raw[256];
    int n = kb_totp_rec_pack(rec, raw, sizeof(raw));
    if (n <= 0) return 0;
    char k[16]; make_key(k, 't', index);
    acquire();
    int ok = enc_write(k, raw, (size_t)n) == 0;
    release_kv();
    memset(raw, 0, sizeof(raw));
    return ok ? 1 : 0;
}
int store_totp_read(int index, kb_totp_rec_t *out) {
    if (!out || index < 0 || index >= KB_MAX_TOTP) return 0;
    memset(out, 0, sizeof(*out));
    char k[16]; make_key(k, 't', index);
    uint8_t raw[256];
    acquire();
    int n = enc_read(k, raw, sizeof(raw));
    int ok = (n > 0 && kb_totp_rec_unpack(out, raw, (size_t)n) == 0) && out->b32[0];
    release_kv();
    memset(raw, 0, sizeof(raw));
    if (!ok) memset(out, 0, sizeof(*out));
    return ok ? 1 : 0;
}
int store_totp_del(int index) {
    if (index < 0 || index >= KB_MAX_TOTP) return 0;
    char k[16]; make_key(k, 't', index);
    acquire();
    nvs_erase_key(s_sec_handle, k);
    nvs_commit(s_sec_handle);
    release_kv();
    return 1;
}
int store_totp_add(const kb_totp_rec_t *rec) {
    if (!rec) return -1;
    int slot = find_slot_by_label(KB_MAX_TOTP, label_totp, rec->label);
    if (slot < 0) return -1;
    return store_totp_save(slot, rec) ? slot : -1;
}

// ---------- Keyboard/Consumer Macros (m.n) ----------
int store_macro_save(int index, const kb_macro_rec_t *rec) {
    if (!rec || index < 0 || index >= KB_MAX_MACRO) return 0;
    uint8_t raw[256];
    int n = kb_macro_rec_pack(rec, raw, sizeof(raw));
    if (n <= 0) return 0;
    char k[16]; make_key(k, 'm', index);
    acquire();
    int ok = enc_write(k, raw, (size_t)n) == 0;
    release_kv();
    return ok ? 1 : 0;
}
int store_macro_read(int index, kb_macro_rec_t *out) {
    if (!out || index < 0 || index >= KB_MAX_MACRO) return 0;
    memset(out, 0, sizeof(*out));
    char k[16]; make_key(k, 'm', index);
    uint8_t raw[256];
    acquire();
    int n = enc_read(k, raw, sizeof(raw));
    int ok = (n > 0 && kb_macro_rec_unpack(out, raw, (size_t)n) == 0);
    release_kv();
    if (!ok) memset(out, 0, sizeof(*out));
    return ok ? 1 : 0;
}
int store_macro_del(int index) {
    if (index < 0 || index >= KB_MAX_MACRO) return 0;
    char k[16]; make_key(k, 'm', index);
    acquire();
    nvs_erase_key(s_sec_handle, k);
    nvs_commit(s_sec_handle);
    release_kv();
    return 1;
}
int store_macro_add(const kb_macro_rec_t *rec) {
    if (!rec) return -1;
    int slot = find_slot_by_label(KB_MAX_MACRO, label_macro, rec->label);
    if (slot < 0) return -1;
    return store_macro_save(slot, rec) ? slot : -1;
}

// ---------- HTTP Smart Keys (h.n; URLs + auth headers encrypted too) ----------
int store_skey_save(int index, const kb_skey_rec_t *rec) {
    if (!rec || index < 0 || index >= KB_MAX_SKEY) return 0;
    uint8_t raw[768];
    int n = kb_skey_rec_pack(rec, raw, sizeof(raw));
    if (n <= 0) return 0;
    char k[16]; make_key(k, 'h', index);
    acquire();
    int ok = enc_write(k, raw, (size_t)n) == 0;
    release_kv();
    return ok ? 1 : 0;
}
int store_skey_read(int index, kb_skey_rec_t *out) {
    if (!out || index < 0 || index >= KB_MAX_SKEY) return 0;
    memset(out, 0, sizeof(*out));
    char k[16]; make_key(k, 'h', index);
    uint8_t raw[768];
    acquire();
    int n = enc_read(k, raw, sizeof(raw));
    int ok = (n > 0 && kb_skey_rec_unpack(out, raw, (size_t)n) == 0);
    release_kv();
    memset(raw, 0, sizeof(raw));
    if (!ok) memset(out, 0, sizeof(*out));
    return ok ? 1 : 0;
}
int store_skey_del(int index) {
    if (index < 0 || index >= KB_MAX_SKEY) return 0;
    char k[16]; make_key(k, 'h', index);
    acquire();
    nvs_erase_key(s_sec_handle, k);
    nvs_commit(s_sec_handle);
    release_kv();
    return 1;
}

// ---------- Wake-on-LAN records (w.n strings in CFG, unencrypted non-secret) ----------
int store_wol_save(int index, const char *label, const char *mac_str) {
    if (index < 0 || index >= KB_MAX_WOL || !label || !mac_str) return 0;
    char w[80];
    if (kb_wol_pack(w, sizeof(w), label, mac_str) <= 0) return 0;
    char k[16]; make_key(k, 'w', index);
    acquire(); put_str_cfgsafe(k, w); release_kv();
    return 1;
}

int store_wol_read(int index, char *label_out, size_t label_cap, uint8_t mac[6]) {
    if (index < 0 || index >= KB_MAX_WOL || !label_out || !mac) return 0;
    char k[16]; make_key(k, 'w', index);
    char w[80];
    acquire();
    int n = get_str_cfg(k, w, sizeof(w));
    release_kv();
    if (n <= 0) return 0;
    if (kb_wol_unpack(w, (size_t)n, label_out, mac) != 0) { label_out[0] = 0; return 0; }
    return 1;
}
int store_wol_del(int index) {
    if (index < 0 || index >= KB_MAX_WOL) return 0;
    char k[16]; make_key(k, 'w', index);
    acquire();
    nvs_erase_key(s_cfg_handle, k);
    nvs_commit(s_cfg_handle);
    release_kv();
    return 1;
}

// ---------- Backup (explicit USB command only) ----------
static void add_str(cJSON *obj, const char *key, const char *val) {
    cJSON_AddItemToObject(obj, key, cJSON_CreateString(val ? val : ""));
}

static cJSON *section_item(cJSON *data, const char *section, int slot) {
    cJSON *arr = cJSON_GetObjectItem(data, section);
    if (!arr) arr = cJSON_AddArrayToObject(data, section);
    cJSON *it = cJSON_CreateObject();
    cJSON_AddItemToArray(arr, it);
    cJSON_AddNumberToObject(it, "slot", slot);
    return it;
}

// Adds one slot and returns roughly how many bytes it takes as JSON, 0 when the slot is empty.
static size_t backup_slot(cJSON *data, int n) {
    if (n < KB_MAX_TOTP) {
        kb_totp_rec_t t;
        if (store_totp_read(n, &t) != 1) return 0;
        cJSON *it = section_item(data, "totp", n);
        add_str(it, "label", t.label); add_str(it, "secret", t.b32);
        cJSON_AddNumberToObject(it, "digits", t.digits);
        cJSON_AddNumberToObject(it, "period", t.period);
        cJSON_AddNumberToObject(it, "algo", t.algo);
        size_t size = 90 + strlen(t.label) + strlen(t.b32);
        memset(&t, 0, sizeof(t));
        return size;
    }
    n -= KB_MAX_TOTP;
    if (n < KB_MAX_VAULT) {
        kb_cred_rec_t c;
        if (store_vault_read(n, &c) != 1) return 0;
        cJSON *it = section_item(data, "vault", n);
        add_str(it, "label", c.label); add_str(it, "username", c.user); add_str(it, "password", c.pass);
        cJSON_AddNumberToObject(it, "auto_enter", (c.flags & 1) ? 1 : 0);
        size_t size = 80 + strlen(c.label) + strlen(c.user) + strlen(c.pass);
        memset(&c, 0, sizeof(c));
        return size;
    }
    n -= KB_MAX_VAULT;
    if (n < KB_MAX_MACRO) {
        kb_macro_rec_t m;
        if (store_macro_read(n, &m) != 1) return 0;
        cJSON *it = section_item(data, "macros", n);
        add_str(it, "label", m.label); add_str(it, "spec", m.spec);
        return 40 + strlen(m.label) + strlen(m.spec);
    }
    n -= KB_MAX_MACRO;
    if (n < KB_MAX_SKEY) {
        kb_skey_rec_t k;
        if (store_skey_read(n, &k) != 1) return 0;
        cJSON *it = section_item(data, "http_keys", n);
        add_str(it, "label", k.label);
        add_str(it, "method", k.method ? "POST" : "GET");
        add_str(it, "url", k.url); add_str(it, "header", k.header); add_str(it, "body", k.body);
        return 90 + strlen(k.label) + strlen(k.url) + strlen(k.header) + strlen(k.body);
    }
    n -= KB_MAX_SKEY;
    char label[32], mac[24];
    uint8_t m[6];
    if (!store_wol_read(n, label, sizeof(label), m)) return 0;
    kb_mac_format(m, mac, sizeof(mac));
    cJSON *it = section_item(data, "wol", n);
    add_str(it, "label", label); add_str(it, "mac", mac);
    return 60 + strlen(label);
}

int store_backup_page(int cursor, struct cJSON *data) {
    const int total = KB_MAX_TOTP + KB_MAX_VAULT + KB_MAX_MACRO + KB_MAX_SKEY + KB_MAX_WOL;
    size_t size = 0;
    if (cursor <= 0) {
        char ssid[36], pass[128];
        cursor = 0;
        store_wifi_ssid(ssid, sizeof(ssid));
        store_wifi_pass(pass, sizeof(pass));
        cJSON *wf = cJSON_AddObjectToObject(data, "wifi");
        add_str(wf, "ssid", ssid); add_str(wf, "pass", pass);
        size = 40 + strlen(ssid) + strlen(pass);
        memset(pass, 0, sizeof(pass));
    }
    while (cursor < total && size < 500) size += backup_slot(data, cursor++);
    return cursor < total ? cursor : -1;
}
