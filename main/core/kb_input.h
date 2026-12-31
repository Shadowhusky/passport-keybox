#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Pure logic button translator for the 3-key ADC ladder.
// Consumes BSP_BTN_PRESS / BSP_BTN_RELEASE edges and timed ticks.
// Rule:
//   tap    -> any press released before 500ms        -> KB_ACT_TAP on release
//   long   -> held >= 500ms                          -> KB_ACT_LONG once at threshold, no tap on release
//   release-> let go after a long                    -> KB_ACT_RELEASE
//   panic  -> OK held >= 5000ms                      -> KB_ACT_EMERGENCY once (USB-recovery reboot), unless no_panic

typedef enum {
    KB_BTN_UP   = 0,
    KB_BTN_DOWN = 1,
    KB_BTN_OK   = 2,
} kb_btn_t;

typedef enum {
    KB_ACT_NONE      = 0,
    KB_ACT_TAP       = 1,
    KB_ACT_LONG      = 2,
    KB_ACT_EMERGENCY = 3,
    KB_ACT_RELEASE   = 4,
} kb_act_kind_t;

typedef struct {
    kb_act_kind_t kind;
    kb_btn_t btn;
} kb_action_t;

typedef struct {
    bool pressed[3];
    bool long_done[3];
    uint32_t start_ms[3];
    bool no_panic;
} kb_input_t;

void kb_input_init(kb_input_t *s);
void kb_input_on_press(kb_input_t *s, kb_btn_t btn, uint32_t now_ms);
kb_action_t kb_input_on_release(kb_input_t *s, kb_btn_t btn, uint32_t now_ms);
kb_action_t kb_input_tick(kb_input_t *s, uint32_t now_ms);
uint32_t kb_input_held_ms(const kb_input_t *s, kb_btn_t btn, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
