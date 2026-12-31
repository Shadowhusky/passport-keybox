#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// USB HID modifier bits

#define KB_MOD_CTRL   0x01
#define KB_MOD_SHIFT  0x02
#define KB_MOD_ALT    0x04
#define KB_MOD_GUI    0x08

// Standard HID Keyboard Usage codes (page 0x07)
enum {
    KB_K_NONE       = 0x00,
    KB_K_A          = 0x04,
    KB_K_1          = 0x1E,
    KB_K_0          = 0x27,
    KB_K_ENTER      = 0x28,
    KB_K_ESC        = 0x29,
    KB_K_BACKSPACE  = 0x2A,
    KB_K_TAB        = 0x2B,
    KB_K_SPACE      = 0x2C,
    KB_K_MINUS      = 0x2D,
    KB_K_EQUAL      = 0x2E,
    KB_K_CAPSLOCK   = 0x39,
    KB_K_F1         = 0x3A,
    KB_K_F12        = 0x45,
    KB_K_PRTSCR     = 0x46,
    KB_K_HOME       = 0x4A,
    KB_K_PAGEUP     = 0x4B,
    KB_K_END        = 0x4D,
    KB_K_PAGEDOWN   = 0x4E,
    KB_K_RIGHT      = 0x4F,
    KB_K_LEFT       = 0x50,
    KB_K_DOWN       = 0x51,
    KB_K_UP         = 0x52,
};

// HID Consumer Page (0x0C) 16-bit usages
#define KB_CC_POWER        0x30
#define KB_CC_PLAY_PAUSE   0xCD
#define KB_CC_NEXT         0xB5
#define KB_CC_PREV         0xB6
#define KB_CC_STOP         0xB7
#define KB_CC_MUTE         0xE2
#define KB_CC_VOL_UP       0xE9
#define KB_CC_VOL_DOWN     0xEA
#define KB_CC_BRI_UP       0x6F
#define KB_CC_BRI_DOWN     0x70

typedef struct {
    uint8_t mod;
    uint8_t key;   // 0 when character cannot be typed via US keyboard layout
} kb_hid_keycode_t;

kb_hid_keycode_t kb_hid_char(char c);
int kb_parse_shortcut(const char *spec, uint8_t *out_mod, uint8_t *out_key);
bool kb_spec_ok(const char *spec);   // a shortcut the badge can really send: "cmd+z", "c:mute" or "text:Hello"
int kb_parse_consumer(const char *name, uint16_t *out_usage);  // aceita "-vol,e9/" decimal hex optional 0x
uint16_t kb_cc_name_usage(const char *name);                     // 0 if unknown shortcut alias
const char *kb_cc_name_of(uint16_t usage);                       // human label of known CC usage

#ifdef __cplusplus
}
#endif
