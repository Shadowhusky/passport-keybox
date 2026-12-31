#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

// Pages with their own screen. `kind` is KB_ACT_TAP or KB_ACT_LONG, `btn` is 0 UP, 1 DOWN, 2 OK.
// Holding OK is Back everywhere and never reaches these callbacks.

bool keys_live_owns(int page);
void keys_live_enter(int page, int param);
void keys_live_leave(void);
void keys_live_key(int kind, int btn);
void keys_live_tick(uint32_t now_ms);

bool radio_live_owns(int page);
void radio_live_enter(int page, int param);
void radio_live_leave(void);
void radio_live_key(int kind, int btn);
void radio_live_tick(uint32_t now_ms);

// Bluetooth devices around the badge, strongest first. A row's key identifies the device, not its rank.
void     radio_live_scan_sync_policy(int current_ui_page);
int      radio_live_scan_count(void);
uint32_t radio_live_scan_item(int idx, char name_out[36], int *rssi_out);

bool lab_live_owns(int page);
void lab_live_enter(int page, int param);
void lab_live_leave(void);
void lab_live_key(int kind, int btn);
void lab_live_tick(uint32_t now_ms);
void lab_background_tick(uint32_t now_ms);   // timers keep running while another page is open
bool lab_live_keeps_screen_on(void);

bool face_live_owns(int page);
void face_live_enter(int page, int param);
void face_live_leave(void);
void face_live_key(int kind, int btn);
void face_live_tick(uint32_t now_ms);
bool face_live_talking(void);                // OK is held on purpose: no emergency restart
void faces_draw_home(uint32_t now_ms);
void faces_leave_home(void);
int  faces_every(void);                       // milliseconds between two pictures of the face that is shown
void spin_icon(const char *icon, int cx, int cy, int scale, uint32_t age_ms);   // on the canvas of fx.h
int  faces_talk_flags(void);                  // what a held OK on the home screen listens for
bool face_live_asking(void);                  // the assistant works on something said here
bool face_live_reply(void);                   // a session waits for an answer: a held OK speaks it
bool face_live_talk_on(void);                 // an answer is shown: a held OK continues the conversation
void lab_timer_start(int seconds);
void assistant_tick(uint32_t now_ms);          // does what the assistant on the Mac wants of the badge
void faces_background_tick(uint32_t now_ms); // alerts from agents and the calendar
uint32_t agent_key(const char *id);

bool tool_live_owns(int page);
void tool_live_enter(int page, int param);
void tool_live_leave(void);
void tool_live_key(int kind, int btn);
void tool_live_tick(uint32_t now_ms);

#ifdef __cplusplus
}
#endif
