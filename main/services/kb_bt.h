#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Composite BLE HID (Keyboard Report ID=1, Consumer Control ID=2, Mouse ID=3)
// plus passive BLE advertisement observer for Radar / proximity tracker pages.
// Wi-Fi and BLE full stacks are mutually exclusive at radio-controller level, managed by radio_mgr.

void kb_bt_init_static(void);
esp_err_t kb_bt_start(const char *advertised_name);
void kb_bt_stop(void);
bool kb_bt_is_on(void);
bool kb_bt_is_connected(void);
bool kb_bt_is_secure(void);
int  kb_bt_peer_rssi(void);
int  kb_bt_bond_entries(void); // count of persisted NVS bond records (0 when unbonded)
void kb_bt_disconnect(void);
esp_err_t kb_bt_forget_and_restart(void);    // stop stack, clear NimBLE bond namespace only, restart stack

// Low-level raw HID notification immediately from report slot k=0 keyboard(8B), 1 consumer(2B), 2 mouse(4B).
// Returns 0 if notify enqueued over BT, negative error otherwise (busy/disconnected/not subscribed).
int kb_bt_send_input_now(int report_kind, const uint8_t *bytes, size_t len);

// BLE scan support (can run alongside HID peripheral advertising over the shared BLE controller)
typedef void (*kb_bt_scan_item_cb)(const uint8_t addr[6], uint8_t addr_type, int rssi,
                                  const char *name, void *user);
esp_err_t kb_bt_scan_start(kb_bt_scan_item_cb cb, void *user);
void kb_bt_scan_stop(void);
bool kb_bt_scan_running(void);

#ifdef __cplusplus
}
#endif
