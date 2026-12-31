#include "kb_input.h"
#include <stddef.h>
#include <string.h>

#define KB_LONG_MS    500u
#define KB_PANIC_MS  5000u

void kb_input_init(kb_input_t *s) {
    if (s) memset(s, 0, sizeof(*s));
}

void kb_input_on_press(kb_input_t *s, kb_btn_t btn, uint32_t now_ms) {
    if (!s || btn > 2) return;
    // Bsp already locks one key at a time. Clear all stale flags defensively.
    for (int i = 0; i < 3; ++i) {
        if (i != (int)btn) {
            s->pressed[i] = false;
            s->long_done[i] = false;
            s->start_ms[i] = 0;
        }
    }
    s->pressed[btn] = true;
    s->long_done[btn] = false;
    s->start_ms[btn] = now_ms;
}

kb_action_t kb_input_on_release(kb_input_t *s, kb_btn_t btn, uint32_t now_ms) {
    (void)now_ms;
    kb_action_t out = { KB_ACT_NONE, btn };
    if (!s || btn > 2) return out;
    bool tapped = s->pressed[btn] && !s->long_done[btn];
    bool let_go = s->pressed[btn] && s->long_done[btn];
    s->pressed[btn] = false;
    s->long_done[btn] = false;
    s->start_ms[btn] = 0;
    if (tapped) out.kind = KB_ACT_TAP;
    else if (let_go) out.kind = KB_ACT_RELEASE;
    return out;
}

kb_action_t kb_input_tick(kb_input_t *s, uint32_t now_ms) {
    kb_action_t out = { KB_ACT_NONE, KB_BTN_OK };
    if (!s) return out;
    for (int i = 0; i < 3; ++i) {
        if (!s->pressed[i]) continue;
        if (s->no_panic && s->long_done[i]) s->start_ms[i] = now_ms;    // the 5 s count from the end of speaking
        uint32_t held = (uint32_t)(now_ms - s->start_ms[i]);
        if (i == KB_BTN_OK && held >= KB_PANIC_MS && !s->no_panic) {
            s->long_done[i] = true;   // suppress tap when released
            s->pressed[i] = false;    // fire emergency exactly once
            out.kind = KB_ACT_EMERGENCY;
            out.btn = (kb_btn_t)i;
            return out;
        }
        if (!s->long_done[i] && held >= KB_LONG_MS) {
            s->long_done[i] = true;
            out.kind = KB_ACT_LONG;
            out.btn = (kb_btn_t)i;
            return out;
        }
    }
    return out;
}

uint32_t kb_input_held_ms(const kb_input_t *s, kb_btn_t btn, uint32_t now_ms) {
    if (!s || btn > 2 || !s->pressed[btn]) return 0;
    return (uint32_t)(now_ms - s->start_ms[btn]);
}
