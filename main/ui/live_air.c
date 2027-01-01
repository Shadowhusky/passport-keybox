// Air organ: the sonar follows a hand above the screen, and its height is the tone.
#include "ui_core.h"
#include "ui_live_api.h"
#include "audio_kit.h"
#include "kb_input.h"
#include "sonar.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LOW_MM = 120, HIGH_MM = 480, NOTES = 11, HOLD_MS = 110, CX = 60, FLOOR = 131, TALL = 82 };
static const char *const k_name[NOTES] = { "C4", "D4", "E4", "G4", "A4", "C5", "D5", "E5", "G5", "A5", "C6" };     // no two of them clash
static const int16_t k_hz[NOTES] = { 262, 294, 330, 392, 440, 523, 587, 659, 784, 880, 1047 };

typedef struct {
    sonar_t s;
    int mm, note, hz, y, swing;                             // mm: 0 = no hand
    bool learns, slides;
    uint32_t seen_at, heard_at;
} live_air_t;
static live_air_t *s_air;

void air_open(uint32_t now) {
    s_air = calloc(1, sizeof(*s_air));
    if (!s_air) return;
    sonar_init(&s_air->s, SONAR_FAST);
    s_air->learns = true;
    s_air->heard_at = now;
    audio_kit_sonar_start(&s_air->s);
}

void air_close(void) {
    if (audio_kit_sonar_stop()) free(s_air);
    s_air = NULL;
}

void air_key(int kind, int btn) {
    if (!s_air || kind != KB_ACT_TAP) return;
    if (btn == KB_BTN_OK) { sonar_forget(&s_air->s); s_air->learns = true; s_air->mm = 0; }
    else s_air->slides = !s_air->slides;
}

bool air_plays(void) { return s_air && s_air->mm; }

static int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

void air_tick(uint32_t now) {
    if (!s_air) return;
    if (ui_is_dimmed()) {
        if (audio_kit_sonar_stop()) sonar_forget(&s_air->s);
        return;
    }
    audio_kit_sonar_start(&s_air->s);
    if (s_air->s.ready < 0) return;
    int mm = sonar_hand(&s_air->s);
    if (mm != -2) s_air->heard_at = now;
    s_air->learns = mm == -1;
    if (mm > 0) {
        s_air->mm = s_air->mm ? (s_air->mm + clamp(mm, LOW_MM, HIGH_MM + 60)) / 2 : mm;
        s_air->seen_at = g_ui.last_activity_ms = now;
    } else if (now - s_air->seen_at > HOLD_MS) s_air->mm = 0;
    if (!s_air->mm || s_air->mm > HIGH_MM + 40) { s_air->hz = 0; audio_kit_sonar_tone(0); return; }
    int at = clamp((HIGH_MM - s_air->mm) * (NOTES - 1) * 64 / (HIGH_MM - LOW_MM), 0, (NOTES - 1) * 64), step = at / 64;     // nearer is higher
    if (!s_air->hz || abs(at - s_air->note * 64) > 42) s_air->note = (at + 32) / 64;      // not back and forth on the border of two
    s_air->hz = s_air->slides && step < NOTES - 1 ? k_hz[step] + (k_hz[step + 1] - k_hz[step]) * (at % 64) / 64 : k_hz[s_air->note];
    audio_kit_sonar_tone(s_air->hz);
}

void air_draw(uint32_t now) {
    char t[16];
    if (!s_air) { ui_text_wrap(T("Not enough memory right now", "现在内存不够"), 18, 72, 204, 2, AL_LEFT, C_TEXT, F_M); return; }
    bool plays = s_air->hz, deaf = now - s_air->heard_at > 3000u;
    if (plays && s_air->slides) snprintf(t, sizeof(t), "%d", s_air->hz); else snprintf(t, sizeof(t), "%s", plays ? k_name[s_air->note] : "--");
    ui_text(t, 18, 42, 130, AL_LEFT, plays ? C_HOT : C_TEXT, F_2XL);
    ui_text(s_air->slides ? T("Glide, Hz", "滑音 Hz") : T("Notes", "音阶"), 140, 60, 82, AL_RIGHT, C_MUTED, F_S);
    ui_fx(94, 264);
    int want = plays ? (clamp(s_air->mm, LOW_MM, HIGH_MM) - LOW_MM) * TALL / (HIGH_MM - LOW_MM) + 12 : 0;
    ui_glide(&s_air->y, want);
    ui_glide(&s_air->swing, plays ? 20 : 0);
    for (int i = 0; i < NOTES; i++) {                       // a rung for every note, the highest next to the badge
        int y = FLOOR - 12 - (NOTES - 1 - i) * TALL / (NOTES - 1);
        bool on = plays && !s_air->slides && i == s_air->note;
        for (int x = on ? 14 : 24; x <= (on ? 106 : 96); x += on ? 1 : 4) fx_dot(x, y, on ? FX_RED : FX_GREY);
    }
    for (int y = 0; y < s_air->y; y++) {                    // the sound stands between the badge and the hand
        int wide = s_air->swing * fx_sin(y * 2048 / (s_air->y ? s_air->y : 1)) / 4096;
        for (int k = 0; k < 3; k++) {
            int x = wide * fx_sin(y * (s_air->hz + 200) / 7 + (int)now * 9 + k * 500) / 4096;
            fx_shade(CX + x, FLOOR - y, 16 - k * 5, FX_WHITE);
            fx_shade(CX - x, FLOOR - y, 16 - k * 5, FX_WHITE);
        }
    }
    if (s_air->y > 4) for (int i = 0; i < 5; i++) fx_box(CX - 17 + i * 7, FLOOR - s_air->y - 3 - (i == 2 ? 1 : 0), 6, 3, FX_RED);     // the hand
    fx_box(CX - 30, FLOOR, 60, 2, FX_WHITE);                // the badge, face up
    fx_box(CX - 24, FLOOR - 1, 34, 1, FX_RED);
    if (!plays) ui_text_mid(deaf ? T("I can't hear my own chirp", "听不到自己的声音") : s_air->learns ? T("Hands off for a second", "先别伸手，等一秒") : store_volume() ? T("Move a hand above it", "平放，手在屏幕上方移动") : T("Volume is 0 in Settings", "设置里的音量是 0"),
                            120, 180, 216, deaf ? C_HOT : C_TEXT, F_M);
    ui_legend_tap(s_air->slides ? T("Notes", "音阶") : T("Glide", "滑音"), T("Reset", "重置"), "");
    ui_legend_hold("", "");
}
