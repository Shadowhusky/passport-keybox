// Distance by sound: chirps from the speaker, echoes in the microphone, drawn as they are.
#include "ui_core.h"
#include "ui_live_api.h"
#include "audio_kit.h"
#include "kb_input.h"
#include "sonar.h"
#include "esp_timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LAST = 5, REACH = 75, FAR_CM = 300, WORK = 260, DEAF_MS = 3000, CX = 60, CY = 130 };     // REACH: the radius of 3 m

typedef struct {
    sonar_t s;
    sonar_view_t view;
    int16_t heard[SONAR_HEAR];
    uint16_t shown[SONAR_BINS];
    int cm[LAST], n, best;
    uint32_t heard_at;
    bool kept, works;                                       // works: a recording is being compared
} live_sonar_t;
static live_sonar_t *s_so;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

static int middle(const int v[LAST]) {
    int s[LAST], n = 0;
    for (int i = 0; i < LAST; i++) if (v[i]) {
        int k = n++;
        for (; k && s[k - 1] > v[i]; k--) s[k] = s[k - 1];
        s[k] = v[i];
    }
    return n > LAST / 2 ? s[n / 2] : 0;
}

void sonar_open(void) {
    s_so = calloc(1, sizeof(*s_so));
    if (!s_so) return;
    sonar_init(&s_so->s);
    s_so->heard_at = clock_ms();
    audio_kit_sonar_start(s_so->s.wave, s_so->heard);
}

void sonar_close(void) {
    if (audio_kit_sonar_stop()) free(s_so);
    s_so = NULL;
}

void sonar_key(int kind, int btn) {
    if (!s_so || kind != KB_ACT_TAP || btn != KB_BTN_OK) return;
    s_so->kept = !s_so->kept;
    if (s_so->kept) { (void)audio_kit_sonar_stop(); return; }
    s_so->heard_at = clock_ms();
    s_so->works = false;
    audio_kit_sonar_start(s_so->s.wave, s_so->heard);
}

void sonar_tick(uint32_t now) {
    if (!s_so || s_so->kept) return;
    if (ui_is_dimmed()) {                                   // nobody looks: no chirps
        s_so->kept = true;
        (void)audio_kit_sonar_stop();
        return;
    }
    if (!s_so->works && audio_kit_sonar_heard()) { sonar_start(&s_so->s); s_so->works = true; }
    if (!s_so->works || !sonar_work(&s_so->s, s_so->heard, WORK)) return;
    s_so->works = false;
    audio_kit_sonar_next();
    if (!sonar_view(&s_so->s, &s_so->view)) return;
    s_so->heard_at = now;
    s_so->cm[s_so->n++ % LAST] = s_so->view.cm;
    int cm = middle(s_so->cm);
    if (!cm || abs(cm - s_so->best) > 2) s_so->best = cm;   // a wall does not tremble
}

static void draw_fan(uint32_t now) {
    uint32_t most = 1500;
    int red = s_so->best * REACH / FAR_CM, ring = s_so->kept ? 0 : (int)(now % 1600u) * REACH / 1000;
    for (int b = 0; b < SONAR_BINS; b++) {
        s_so->shown[b] = (uint16_t)((s_so->shown[b] * 3u + s_so->view.echo[b] + 2u) / 4u);
        if (b > 6 && (uint32_t)(s_so->shown[b] * b) > most) most = s_so->shown[b] * (uint32_t)b;
    }
    for (int y = 6; y <= REACH; y++) {
        int r = y;
        for (int x = 0; x * 10 <= y * 7; x++) {
            while ((r + 1) * (r + 1) <= x * x + y * y) r++;
            if (r > REACH) break;
            int b = r * FAR_CM / REACH * 10 / 29, level = b > 6 && b < SONAR_BINS ? (int)((uint32_t)(s_so->shown[b] * b) * 16u / most) : 0;
            int c = FX_WHITE;
            if (red && (r == red || r == red + 1)) { level = 16; c = FX_RED; }
            else if (r == ring && level < 8) level = 8;
            else if (r % (REACH / 3) == 0 && level < 4 && x % 3 == 0) { level = 16; c = FX_GREY; }
            fx_shade(CX + x, CY - y, level, c);
            if (x) fx_shade(CX - x, CY - y, level, c);
        }
    }
    fx_box(CX - 3, CY - 3, 7, 4, FX_WHITE);
}

void sonar_draw(uint32_t now) {
    char t[24];
    if (!s_so) { ui_text_wrap(T("Not enough memory right now", "现在内存不够"), 18, 72, 204, 2, AL_LEFT, C_TEXT, F_M); return; }
    bool deaf = !s_so->kept && now - s_so->heard_at > DEAF_MS;
    if (s_so->best && !deaf) snprintf(t, sizeof(t), "%d.%02d", s_so->best / 100, s_so->best % 100); else strcpy(t, "--");
    ui_text(t, 18, 44, 204, AL_LEFT, C_TEXT, F_2XL);
    if (t[0] != '-') ui_text(T("m", "米"), 26 + ui_text_width(t, F_2XL), 56, 60, AL_LEFT, C_TEXT, F_L);
    ui_text(deaf ? T("I can't hear my own chirp", "听不到自己的声音") : s_so->best ? T("To the clearest echo", "最清楚的回声") : s_so->n < LAST ? T("Listening", "正在听") : T("Nothing within 3 m", "3 米内没有回声"),
            18, 88, 204, AL_LEFT, C_MUTED, F_S);
    ui_fx(108, 266);
    if (deaf) { memset(&s_so->view, 0, sizeof(s_so->view)); s_so->best = 0; memset(s_so->cm, 0, sizeof(s_so->cm)); }
    draw_fan(now);
    for (int m = 1; m <= 3; m++) {
        int r = REACH / 3 * m;
        snprintf(t, sizeof(t), "%dm", m);
        ui_text(t, (CX + r * 573 / 1000) * 2 + 5, (CY - r * 819 / 1000) * 2 - 6, 30, AL_LEFT, C_MUTED, F_XS);
    }
    ui_legend_tap("", s_so->kept ? T("Go on", "继续") : T("Keep", "定住"), "");
    ui_legend_hold("", "");
}
