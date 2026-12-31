#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_RADIO_NONE = 0,       // neither Wi-Fi nor BLE stack running
    KB_RADIO_BT,             // BLE HID active, Wi-Fi stack off
    KB_RADIO_WIFI,           // Wi-Fi stack active, BLE stack off
} kb_radio_kind_t;

void radio_mgr_init_base(void);          // idempotent TCP/IP + default event loop (called once early at boot)
kb_radio_kind_t radio_kind(void);
esp_err_t radio_to_bt(void);             // cleanly stops Wi-Fi, starts NimBLE HID on adv name from store
esp_err_t radio_all_off(void);           // stops Wi-Fi and BLE stacks for max low power

// Wi-Fi APIs (calling these automatically switch away from BLE to Wi-Fi and cleanly stop BLE).
esp_err_t radio_wifi_start_sta(bool connect_saved);  // start Wi-Fi STA; start_scan can be called right after
esp_err_t radio_wifi_start_ap_wizard(void);          // APSTA "KeyBox-Setup" captive portal + STA scanning helper
esp_err_t radio_wifi_stop(void);
void radio_wifi_sense(bool on);                      // channel state costs 7 KB. It works only in the first Wi-Fi start after a restart: call this before

esp_err_t radio_wifi_scan_start(void);               // non-blocking

// The driver hands out scan records only once, so they are cached here: strongest first, one row per name.
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;
    uint32_t key;                                    // stable per name
} radio_ap_t;
int  radio_wifi_scan_refresh(void);                  // main task only; returns the number of networks
const radio_ap_t *radio_wifi_scan_get(int index);

esp_err_t radio_wifi_connect(const char *ssid, const char *pass); // RAM config (does not touch stock NVS WiFi data)
bool radio_wifi_connected(void);
bool radio_wifi_joining(void);                       // a connection is wanted but not up yet
void radio_wifi_tick(uint32_t now_ms);               // main task: retries a lost or failed connection
typedef enum { RADIO_TROUBLE_NONE = 0, RADIO_TROUBLE_PASSWORD, RADIO_TROUBLE_NOT_FOUND } radio_trouble_t;
radio_trouble_t radio_wifi_take_trouble(void);       // reports each problem once per connection attempt
void radio_wifi_ip(char *out, size_t cap);           // string IPv4 address or empty when unassigned
esp_netif_t *radio_ap_netif(void);                   // non-NULL when wizard AP netif exists

const char *radio_ap_ssid(void);                    // "KeyBox-Setup"
const char *radio_ap_pass(void);                    // new for every hotspot start

// Per-channel packet counts. Turning the meter on drops the connection; turning it off brings it back.
void radio_packet_meter_enable(bool on);
int  radio_packet_meter_read(uint16_t bins_out[13]); // returns total events delta since last read, fills per-CH12 bars

#ifdef __cplusplus
}
#endif
