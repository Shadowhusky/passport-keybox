#include "radio_mgr.h"
#include "kb_bt.h"
#include "store.h"

#include "freertos/FreeRTOS.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>

static const char *RTAG = "Radio";
static kb_radio_kind_t s_kind = KB_RADIO_NONE;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static bool s_wifi_inited, s_wifi_started;
static bool s_base_ready;
static bool s_got_ip;
static bool s_associated;
static char s_ip[24];

#define SCAN_ROWS 14
static radio_ap_t s_ap[SCAN_ROWS];
static int s_ap_n;
static volatile bool s_scan_ready, s_scanning;

static bool s_want;                      // keep this connection up
static volatile bool s_connecting;
static volatile int s_fails;             // failed attempts in a row
static volatile uint8_t s_reason;
static bool s_trouble_told;
static uint32_t s_retry_ms;

static volatile uint16_t pkt_bins[13];
static volatile uint32_t pkt_total;
static volatile bool pkt_meter_on;
static volatile int pkt_channel = 1;

static void pack_promisc_rx(void *buf, wifi_promiscuous_pkt_type_t type) {
    (void)buf; (void)type;
    if (!pkt_meter_on) return;
    int ch = pkt_channel;
    if (ch >= 1 && ch <= 13) pkt_bins[ch - 1]++;
    pkt_total++;
}

static void wifi_ev_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_SCAN_DONE) {
            s_scanning = false;
            s_scan_ready = true;
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            s_associated = true;
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            if (data) s_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
            if (s_connecting && !s_got_ip) s_fails++;
            s_connecting = false;
            s_associated = false;
            s_got_ip = false;
            s_ip[0] = 0;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP && data) {
            ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
            uint32_t a = ev->ip_info.ip.addr;
            snprintf(s_ip, sizeof(s_ip), "%u.%u.%u.%u",
                     (unsigned)(a & 255u), (unsigned)((a >> 8) & 255u),
                     (unsigned)((a >> 16) & 255u), (unsigned)((a >> 24) & 255u));
            s_got_ip = true;
            s_connecting = false;
            s_fails = 0;
            s_trouble_told = false;
            ESP_LOGI(RTAG, "STA got IP %s", s_ip);
        }
    }
}

void radio_mgr_init_base(void) {
    if (s_base_ready) return;
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(RTAG, "esp_netif_init %s", esp_err_to_name(e));
    }
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(RTAG, "event_loop_create_default %s", esp_err_to_name(e));
    }
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_ev_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_ev_handler, NULL, NULL);
    s_base_ready = true;
}

kb_radio_kind_t radio_kind(void) { return s_kind; }

static void wifi_stack_halt(void) {
    s_got_ip = false; s_associated = false; s_ip[0] = 0;
    s_want = s_connecting = s_scanning = s_scan_ready = false;
    s_ap_n = 0;
    pkt_meter_on = false;
    if (s_wifi_inited) {
        esp_wifi_set_promiscuous(false);
    }
    if (s_wifi_started) {
        esp_wifi_scan_stop();
        esp_wifi_stop();
        s_wifi_started = false;
    }
    if (s_wifi_inited) {
        esp_wifi_deinit();
        s_wifi_inited = false;
    }
    if (s_sta_netif) {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    if (s_ap_netif) {
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
    }
}

static bool s_sense;

static esp_err_t wifi_create_core(void) {
    radio_mgr_init_base();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    wc.csi_enable = s_sense;
    // Store WiFi RAM only so base NVS (with user bonds & stock keys) is never dirtied
    esp_err_t e = esp_wifi_init(&wc);
    if (e != ESP_OK) return e;
    s_wifi_inited = true;
    e = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    return e;
}

static esp_err_t wifi_attach_sta_netif_only(void) {
    if (!s_sta_netif) {
        esp_netif_config_t nc = ESP_NETIF_DEFAULT_WIFI_STA();
        s_sta_netif = esp_netif_new(&nc);
        if (!s_sta_netif) return ESP_ERR_NO_MEM;
        esp_err_t e = esp_netif_attach_wifi_station(s_sta_netif);
        if (e != ESP_OK) return e;
        e = esp_wifi_set_default_wifi_sta_handlers();
        if (e != ESP_OK) return e;
    }
    return ESP_OK;
}

esp_err_t radio_to_bt(void) {
    if (s_kind == KB_RADIO_BT && kb_bt_is_on()) return ESP_OK;
    s_kind = KB_RADIO_NONE;
    wifi_stack_halt();
    const char *want = NULL;
    char name[25];
    store_btname(name, sizeof(name));
    want = name;
    esp_err_t err = kb_bt_start(want);
    if (err == ESP_OK) s_kind = KB_RADIO_BT;
    return err;
}

esp_err_t radio_all_off(void) {
    kb_bt_stop();
    wifi_stack_halt();
    s_kind = KB_RADIO_NONE;
    return ESP_OK;
}

esp_err_t radio_wifi_start_sta(bool connect_saved) {
    // If already clean STA mode, just optionally connect saved credentials.
    if (s_kind == KB_RADIO_WIFI && s_sta_netif && !s_ap_netif && s_wifi_started) {
        if (connect_saved) {
            char ssid[34], pass[66];
            store_wifi_ssid(ssid, sizeof(ssid));
            store_wifi_pass(pass, sizeof(pass) - 1);
            pass[65] = 0;
            return radio_wifi_connect(ssid, pass);
        }
        return ESP_OK;
    }

    kb_bt_stop();
    wifi_stack_halt();
    s_kind = KB_RADIO_NONE;

    esp_err_t e = wifi_create_core();
    if (e != ESP_OK) goto fail;
    e = wifi_attach_sta_netif_only();
    if (e != ESP_OK) goto fail;
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) goto fail;
    e = esp_wifi_start();
    if (e != ESP_OK) goto fail;
    s_wifi_started = true;
    s_kind = KB_RADIO_WIFI;

    if (connect_saved) {
        char ssid[34], pass[66];
        store_wifi_ssid(ssid, sizeof(ssid));
        store_wifi_pass(pass, sizeof(pass) - 1);
        pass[65] = 0;
        if (ssid[0]) {
            e = radio_wifi_connect(ssid, pass);
            if (e != ESP_OK) ESP_LOGW(RTAG, "start STA connect saved failed %s", esp_err_to_name(e));
        }
    }
    return ESP_OK;

fail:
    ESP_LOGE(RTAG, "Wi-Fi STA init failed %s", esp_err_to_name(e));
    wifi_stack_halt();
    s_kind = KB_RADIO_NONE;
    return e;
}

const char *radio_ap_ssid(void) { return "KeyBox-Setup"; }

static char s_ap_pass[11];
const char *radio_ap_pass(void) { return s_ap_pass; }

static void new_ap_pass(void) {
    static const char set[] = "abcdefghjkmnpqrstuvwxyz23456789";
    for (size_t i = 0; i < sizeof(s_ap_pass) - 1; i++) s_ap_pass[i] = set[esp_random() % (sizeof(set) - 1)];
}

esp_netif_t *radio_ap_netif(void) { return s_ap_netif; }

esp_err_t radio_wifi_start_ap_wizard(void) {
    if (s_kind == KB_RADIO_WIFI && s_ap_netif && s_wifi_started) return ESP_OK;

    kb_bt_stop();
    wifi_stack_halt();
    s_kind = KB_RADIO_NONE;
    new_ap_pass();

    esp_err_t e = wifi_create_core();
    if (e != ESP_OK) goto fail_wiz;
    e = wifi_attach_sta_netif_only();
    if (e != ESP_OK) goto fail_wiz;
    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
        if (!s_ap_netif) { e = ESP_ERR_NO_MEM; goto fail_wiz; }
    }
    e = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (e != ESP_OK) goto fail_wiz;

    wifi_config_t apc;
    memset(&apc, 0, sizeof(apc));
    const char *as = radio_ap_ssid(), *ap = radio_ap_pass();
    memcpy(apc.ap.ssid, as, strlen(as));
    apc.ap.ssid_len = (uint8_t)strlen(as);
    memcpy(apc.ap.password, ap, strlen(ap));
    apc.ap.max_connection = 3;
    apc.ap.channel = 1;
    apc.ap.authmode = WIFI_AUTH_WPA2_PSK;

    e = esp_wifi_set_config(WIFI_IF_AP, &apc);
    if (e != ESP_OK) goto fail_wiz;
    e = esp_wifi_start();
    if (e != ESP_OK) goto fail_wiz;
    s_wifi_started = true;
    s_kind = KB_RADIO_WIFI;
    return ESP_OK;

fail_wiz:
    wifi_stack_halt();
    return -1;
}

esp_err_t radio_wifi_stop(void) {
    if (s_kind == KB_RADIO_WIFI || s_wifi_inited) {
        wifi_stack_halt();
        if (s_kind == KB_RADIO_WIFI) s_kind = KB_RADIO_NONE;
    }
    return ESP_OK;
}

void radio_wifi_sense(bool on) {
    if (on == s_sense) return;
    s_sense = on;
    if (s_kind != KB_RADIO_WIFI || s_ap_netif) return;
    radio_wifi_stop();
    (void)radio_wifi_start_sta(true);
}

esp_err_t radio_wifi_scan_start(void) {
    if (s_kind != KB_RADIO_WIFI || !s_wifi_started) return ESP_ERR_INVALID_STATE;
    if (s_scanning) return ESP_OK;
    esp_wifi_set_promiscuous(false);
    s_scanning = true;
    esp_err_t e = esp_wifi_scan_start(NULL, false);
    if (e != ESP_OK) s_scanning = false;
    return e;
}

static uint32_t name_key(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h ? h : 1u;
}

int radio_wifi_scan_refresh(void) {
    if (!s_scan_ready || s_kind != KB_RADIO_WIFI || !s_wifi_started) return s_ap_n;
    s_scan_ready = false;
    s_ap_n = 0;
    wifi_ap_record_t rec;
    while (esp_wifi_scan_get_ap_record(&rec) == ESP_OK) {
        if (!rec.ssid[0]) continue;                  // hidden network
        radio_ap_t row = { .rssi = rec.rssi, .open = rec.authmode == WIFI_AUTH_OPEN };
        snprintf(row.ssid, sizeof(row.ssid), "%s", (const char *)rec.ssid);
        row.key = name_key(row.ssid);
        int at = 0;
        while (at < s_ap_n && s_ap[at].key != row.key) at++;
        if (at < s_ap_n) {                           // same name from a second router: keep the stronger one
            if (s_ap[at].rssi >= row.rssi) continue;
        } else if (s_ap_n < SCAN_ROWS) {
            s_ap_n++;
        } else {
            at = SCAN_ROWS - 1;
            if (s_ap[at].rssi >= row.rssi) continue;
        }
        for (; at > 0 && s_ap[at - 1].rssi < row.rssi; at--) s_ap[at] = s_ap[at - 1];
        s_ap[at] = row;
    }
    esp_wifi_clear_ap_list();
    return s_ap_n;
}

const radio_ap_t *radio_wifi_scan_get(int index) { return index >= 0 && index < s_ap_n ? &s_ap[index] : NULL; }

esp_err_t radio_wifi_connect(const char *ssid, const char *pass) {
    if (s_kind != KB_RADIO_WIFI || !s_wifi_started || !ssid || !ssid[0]) return ESP_ERR_INVALID_STATE;
    size_t sl = strlen(ssid), pl = pass ? strlen(pass) : 0;
    if (sl > 32 || pl > 63) return ESP_ERR_INVALID_ARG;

    wifi_config_t sc;
    memset(&sc, 0, sizeof(sc));
    memcpy(sc.sta.ssid, ssid, sl);
    if (pass && pl) memcpy(sc.sta.password, pass, pl);
    sc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    sc.sta.pmf_cfg.capable = true;
    sc.sta.pmf_cfg.required = false;
    sc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    if (s_associated || s_connecting) esp_wifi_disconnect();
    s_got_ip = false;
    s_ip[0] = 0;
    s_fails = 0;
    s_trouble_told = false;
    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &sc);
    if (e != ESP_OK) return e;
    s_want = true;
    s_connecting = true;
    s_retry_ms = 0;
    e = esp_wifi_connect();
    if (e != ESP_OK) s_connecting = false;           // the tick tries again
    return ESP_OK;
}

bool radio_wifi_joining(void) { return s_want && !radio_wifi_connected(); }

void radio_wifi_tick(uint32_t now_ms) {
    if (!s_want || s_connecting || s_associated || s_scanning || pkt_meter_on || !s_wifi_started) { s_retry_ms = 0; return; }
    if (!s_retry_ms) { s_retry_ms = (now_ms + 4000u) | 1u; return; }
    if ((int32_t)(now_ms - s_retry_ms) < 0) return;
    s_retry_ms = 0;
    s_connecting = true;
    if (esp_wifi_connect() != ESP_OK) s_connecting = false;
}

radio_trouble_t radio_wifi_take_trouble(void) {
    if (!s_want || s_trouble_told || s_fails < 2) return RADIO_TROUBLE_NONE;
    s_trouble_told = true;
    switch (s_reason) {
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
            return RADIO_TROUBLE_PASSWORD;
        case WIFI_REASON_NO_AP_FOUND:
            return RADIO_TROUBLE_NOT_FOUND;
        default:
            s_trouble_told = false;
            return RADIO_TROUBLE_NONE;
    }
}

bool radio_wifi_connected(void) { return s_associated && s_got_ip; }

void radio_wifi_ip(char *out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "%s", (s_associated && s_got_ip) ? s_ip : "");
}

static volatile uint32_t s_pm_ema[13];

void radio_packet_meter_enable(bool on) {
    pkt_meter_on = false;
    for (int i = 0; i < 13; i++) {
        pkt_bins[i] = 0;
        s_pm_ema[i] = 0;
    }
    pkt_channel = 1;
    if (s_kind != KB_RADIO_WIFI || !s_wifi_started) return;
    if (on && (s_associated || s_connecting)) esp_wifi_disconnect();
    esp_err_t e = esp_wifi_set_promiscuous(on);
    if (e == ESP_OK && on) {
        esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
        esp_wifi_set_promiscuous_rx_cb(pack_promisc_rx);
        s_pm_ema[0] = 2;
        pkt_meter_on = true;
    }
}

int radio_packet_meter_read(uint16_t bins_out[13]) {
    int sum = 0;
    if (pkt_meter_on && s_kind == KB_RADIO_WIFI && s_wifi_started) {
        // Advance scan channel once per read (~110ms cadence -> full 13-channel sweep ~1.4s).
        int next_ch = (pkt_channel % 13) + 1;
        if (esp_wifi_set_channel(next_ch, WIFI_SECOND_CHAN_NONE) == ESP_OK) pkt_channel = next_ch;
        else next_ch = pkt_channel;
        for (int i = 0; i < 13; i++) {
            uint32_t hits = pkt_bins[i];
            pkt_bins[i] = 0;
            // Slow decay (0.93x per 110ms tick) + hit impulses: bars stay visibly persistent across the hop sweep
            // instead of resetting 12 of 13 channels to zero on every sample!
            uint32_t v = (s_pm_ema[i] * 29u) / 32u + hits * 12u;
            if (v > 6000u) v = 6000u;
            s_pm_ema[i] = v;
            uint16_t val = (uint16_t)(v / 6u); // UI normalizer floor max=50 gives pleasing colored live bars
            if (bins_out) bins_out[i] = val;
            sum += val;
        }
    } else if (bins_out) {
        memset(bins_out, 0, 13 * sizeof(uint16_t));
    }
    return sum;
}
