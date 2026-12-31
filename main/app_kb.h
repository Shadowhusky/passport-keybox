#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KB_FW_NAME     "Passport KeyBox"
#define KB_FW_VERSION  "3.6.0"

// Deferred requests posted to main application task (from serial task, button callback or timers)
enum {
    KB_REQ_NONE             = 0,
    KB_REQ_TO_BLE           = 1,   // switch to Wi-Fi stack off + BLE HID peripheral on
    KB_REQ_TO_WIFI          = 2,   // switch to BLE stack off + Wi-Fi STA active
    KB_REQ_FORGET_BONDS     = 3,   // clear NimBLE bonding keys in "nimble_bond" only & restart BLE adv
    KB_REQ_BOOT_STOCK       = 4,   // switch otadata back to factory partition (original TRAE firmware) & restart
    KB_REQ_REBOOT           = 5,   // soft reboot firmware

    KB_REQ_WEB_TOGGLE       = 6,   // web page on/off while on Wi-Fi
    KB_REQ_SYNC_TIME        = 7,   // kick UDP NTP sync via net_tools

    KB_REQ_DEEP_SLEEP       = 10,   // main task shuts down radios/audio cleanly then terminal deep sleep
    KB_REQ_AP_WIZARD        = 11,   // enter standalone KeyBox-Setup WPA2 AP + mobile web config page
    KB_REQ_GUARD            = 12,   // the guard dog needs a restart to feel the room through Wi-Fi
    KB_REQ_GUARD_SILENT     = 13,
};

void app_keybox_post_request(int req_id);
const char *app_keybox_fw_version(void);
uint32_t app_keybox_web_pin(void);

enum { KB_HOTSPOT_FAILED = -1, KB_HOTSPOT_OFF = 0, KB_HOTSPOT_ON = 1 };
int app_keybox_hotspot_state(void);

#ifdef __cplusplus
}
#endif
