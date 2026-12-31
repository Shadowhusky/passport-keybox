#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KB_MOUSE_LEFT   1
#define KB_MOUSE_RIGHT  2
#define KB_MOUSE_MIDDLE 4

void hid_engine_note_usb_bridge(void);
void hid_engine_forget_usb_bridge(void);
bool hid_engine_usb_bridge_active(void);

// Call periodically (~10-20 ms) from non-LVGL main task
void hid_engine_tick(uint32_t now_ms);

int  hid_engine_send_key(uint8_t mod, uint8_t key);
int  hid_engine_send_consumer(uint16_t usage);
int  hid_engine_send_text(const char *text, uint32_t pre_delay_ms);
int  hid_engine_send_login(const char *user, const char *pass, bool auto_enter);
int  hid_engine_run_macro_spec(const char *spec);

void hid_engine_mouse_step(int8_t dx, int8_t dy, int8_t wheel);
void hid_engine_mouse_click(uint8_t buttons);

int  hid_engine_link_state(void); // 0 none, 1 BLE HID ready, 2 USB serial bridge active, 3 keybox hub over Wi-Fi
int  hid_engine_queue_pending(void);
void hid_engine_abort_queue(void);

#ifdef __cplusplus
}
#endif
