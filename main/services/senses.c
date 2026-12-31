#include "senses.h"
#include "radio_mgr.h"
#include "sense.h"

#include "bsp_battery.h"
#include "driver/temperature_sensor.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/sockets.h"

#include <string.h>
#include <time.h>

enum { PING_EVERY_MS = 100, FRAME_EVERY_US = 70000, RELEASE_MS = 1500 };

static const char *TAG = "senses";

// ---------- the room ----------

static sense_t s_sense;                               // Wi-Fi task only while watching
static int s_sock = -1;
static uint32_t s_release_ms;                         // when to give the memory back; the link may still have something to say
static uint8_t s_router[6];
static int64_t s_frame_us;
static volatile bool s_on, s_learning, s_moved;
static volatile int s_level;
static volatile uint32_t s_frames;

static void on_csi(void *arg, wifi_csi_info_t *info) {
    (void)arg;
    if (!s_on || !info || !info->buf || info->len < SENSE_RAW || memcmp(info->mac, s_router, sizeof(s_router)) != 0) return;
    int64_t now = esp_timer_get_time();
    if (now - s_frame_us < FRAME_EVERY_US) return;    // the judgement counts frames, so they have to come evenly
    s_frame_us = now;
    s_level = sense_frame(&s_sense, info->buf);
    s_learning = sense_learning(&s_sense);
    s_moved = sense_moved(&s_sense);
    s_frames++;
}

// Every frame from the router tells something, so it is made to answer: most routers allow ten pings a second.
static void ping_router(uint32_t now) {
    static uint32_t sent;
    static uint16_t seq;
    esp_netif_ip_info_t ip;
    if (!s_on || s_sock < 0 || now - sent < PING_EVERY_MS) return;
    sent = now;
    esp_netif_t *nif = esp_netif_get_default_netif();
    if (!nif || esp_netif_get_ip_info(nif, &ip) != ESP_OK || !ip.gw.addr) return;
    uint8_t old[48];
    while (recv(s_sock, old, sizeof(old), MSG_DONTWAIT) > 0) {}
    struct icmp_echo_hdr ping = { .type = ICMP_ECHO, .id = 0x4b42, .seqno = htons(seq++) };
    ping.chksum = inet_chksum(&ping, sizeof(ping));
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = ip.gw.addr };
    (void)sendto(s_sock, &ping, sizeof(ping), MSG_DONTWAIT, (struct sockaddr *)&to, sizeof(to));
}

static RTC_NOINIT_ATTR uint32_t s_restart;             // GUARD_MARK + what for
#define GUARD_MARK 0x6b626400u

void senses_guard_restart(bool silent) {
    s_restart = GUARD_MARK + (silent ? GUARD_SILENT : GUARD_BARKS);
    esp_restart();
}

int senses_guard_boot(void) {
    uint32_t what = s_restart - GUARD_MARK;
    s_restart = 0;
    if (esp_reset_reason() != ESP_RST_SW || (what != GUARD_BARKS && what != GUARD_SILENT)) return GUARD_NONE;
    radio_wifi_sense(true);
    return (int)what;
}

bool senses_watch_start(void) {
    wifi_ap_record_t ap;
    if (s_on) return true;
    if (!radio_wifi_connected() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return false;
    memcpy(s_router, ap.bssid, sizeof(s_router));
    sense_start(&s_sense);
    s_level = 0;
    s_frames = 0;
    s_moved = false;
    s_learning = true;
    wifi_csi_config_t c = { .lltf_en = true, .channel_filter_en = true, .manu_scale = true, .shift = 3 };       // the automatic scale uses a tenth of the range
    esp_err_t e = esp_wifi_set_csi_config(&c);
    if (e == ESP_OK) e = esp_wifi_set_csi_rx_cb(on_csi, NULL);
    if (e == ESP_OK) e = esp_wifi_set_csi(true);
    if (e == ESP_OK) {
        s_sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
        s_on = s_sock >= 0;
    }
    if (!s_on) ESP_LOGW(TAG, "cannot watch the room: %s", esp_err_to_name(e));
    return s_on;
}

void senses_watch_pause(void) {
    if (!s_on) return;
    s_on = false;
    if (radio_kind() == KB_RADIO_WIFI) (void)esp_wifi_set_csi(false);
    close(s_sock);
    s_sock = -1;
}

void senses_watch_stop(void) {
    senses_watch_pause();
    s_release_ms = ((uint32_t)(esp_timer_get_time() / 1000LL) + RELEASE_MS) | 1u;
}

bool senses_watching(void) { return s_on; }
void senses_room(senses_room_t *out) { *out = (senses_room_t){ s_learning, s_moved, s_level, s_frames }; }

// ---------- the badge itself ----------

static RTC_NOINIT_ATTR batt_log_t s_battery;

static int chip_temperature(void) {
    static temperature_sensor_handle_t sensor;
    float c = 0;
    if (!sensor) {
        temperature_sensor_config_t want = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&want, &sensor) != ESP_OK) { sensor = NULL; return NO_TEMPERATURE; }
        (void)temperature_sensor_enable(sensor);
    }
    return temperature_sensor_get_celsius(sensor, &c) == ESP_OK ? (int)(c + 0.5f) : NO_TEMPERATURE;
}

void senses_vitals(senses_vitals_t *out) {
    wifi_ap_record_t ap;
    memset(out, 0, sizeof(*out));
    out->soc = bsp_battery_soc();
    out->mv = bsp_battery_mv();
    out->chip_c = chip_temperature();
    if (radio_wifi_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) out->rssi = ap.rssi;
    out->minutes_left = batt_minutes_left(&s_battery);
    out->charging = batt_charging(&s_battery);
    out->up_s = (uint32_t)(esp_timer_get_time() / 1000000LL);
    out->heap = esp_get_free_heap_size();
}

int senses_battery(uint8_t out[BATT_SLOTS]) {
    int n = s_battery.n <= BATT_SLOTS ? s_battery.n : 0;
    memcpy(out, s_battery.soc, (size_t)n);
    return n;
}

void senses_tick(uint32_t now_ms) {
    static uint32_t looked;
    ping_router(now_ms);
    if (s_release_ms && (int32_t)(now_ms - s_release_ms) >= 0) {
        s_release_ms = 0;
        radio_wifi_sense(false);
    }
    if (now_ms - looked < 20000u) return;
    looked = now_ms;
    time_t t = time(NULL);
    if (t > (time_t)1700000000) batt_log_add(&s_battery, (uint32_t)t, bsp_battery_soc());
}
