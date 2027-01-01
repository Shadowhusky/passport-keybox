// Distance by sound: the badge at the left, what it faces at the right, and every echo on the way.
// The speaker and the microphone look where the screen looks, so the owner cannot read it while it measures:
// OK waits for a steady echo, chimes, and keeps the number for the way back.
#include "ui_core.h"
#include "ui_live_api.h"
#include "audio_kit.h"
#include "kb_input.h"
#include "sonar.h"
#include "esp_timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DEAF_MS = 3000, AIM_MS = 5000, TOLD_MS = 4000, LEFT = 12, WIDE = 104, MID = 91, HIGH = 21 };     // places on the canvas
enum { LIVE, AIMS, KEPT, MISSED };

typedef struct {
    sonar_t s;
    sonar_view_t view;
    uint16_t shown[WIDE];
    int mm, last, reach, state;                             // last: the one kept before, for the area; reach: mm at the right edge
    uint32_t heard_at, since;
} live_sonar_t;
static live_sonar_t *s_so;

static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000LL); }

static void listen(int state) {
    sonar_forget(&s_so->s);
    memset(&s_so->view, 0, sizeof(s_so->view));
    s_so->state = state;
    s_so->mm = 0;
    s_so->heard_at = s_so->since = clock_ms();
    audio_kit_sonar_start(&s_so->s);
}

void sonar_open(void) {
    s_so = calloc(1, sizeof(*s_so));
    if (!s_so) return;
    sonar_init(&s_so->s, SONAR_FAR);
    s_so->reach = 2000;
    listen(LIVE);
}

void sonar_close(void) {
    if (audio_kit_sonar_stop()) free(s_so);
    s_so = NULL;
}

static void keep(void) {
    (void)audio_kit_sonar_stop();
    s_so->mm = s_so->view.mm;
    s_so->state = KEPT;
    (void)audio_kit_chime(1);
}

void sonar_key(int kind, int btn) {
    if (!s_so || kind != KB_ACT_TAP || btn != KB_BTN_OK) return;
    if (s_so->state == KEPT) s_so->last = s_so->mm;
    listen(s_so->state == KEPT || s_so->state == AIMS ? LIVE : AIMS);
}

void sonar_tick(uint32_t now) {
    if (!s_so || s_so->state == KEPT) return;
    if (ui_is_dimmed()) {                                   // nobody looks: no chirps
        if (s_so->state == AIMS) g_ui.last_activity_ms = now;
        else (void)audio_kit_sonar_stop();
        return;
    }
    audio_kit_sonar_start(&s_so->s);
    if (s_so->state == MISSED && now - s_so->since > TOLD_MS) s_so->state = LIVE;
    if (s_so->state == AIMS && now - s_so->since > AIM_MS) {
        s_so->state = MISSED;
        s_so->since = now;
        (void)audio_kit_chime(2);
    }
    if (s_so->s.ready < 0) return;
    if (!sonar_look(&s_so->s, &s_so->view)) return;
    s_so->heard_at = now;
    int mm = s_so->view.mm;
    if (!mm || abs(mm - s_so->mm) > 8) s_so->mm = mm;       // a wall does not tremble
    if (s_so->state == AIMS && s_so->view.is_steady) keep();
}

static void draw_way(uint32_t now) {
    static const int k_reach[] = { 1000, 2000, 5000 };
    for (int i = 0; i < 3 && s_so->mm; i++) {
        if (s_so->mm * 10 < k_reach[i] * (k_reach[i] == s_so->reach ? 10 : 9)) { s_so->reach = k_reach[i]; break; }
    }
    bool runs = s_so->state != KEPT;
    int red = s_so->mm ? s_so->mm * WIDE / s_so->reach : 0, wave = (int)(now % 1400u) * WIDE / 1000;
    for (int x = 2; x < WIDE; x++) {
        int from = (x * s_so->reach / WIDE) * 10 / 215, to = ((x + 1) * s_so->reach / WIDE) * 10 / 215, top = 0;
        for (int b = from; b <= to && b < SONAR_BINS; b++) if (b >= SONAR_NEAR_MM * 10 / 215 && s_so->view.echo[b] > top) top = s_so->view.echo[b];
        s_so->shown[x] = (uint16_t)((s_so->shown[x] * 3 + (top > 1000 ? 1000 : top)) / 4);
        int h = s_so->shown[x] * HIGH / 1000;
        bool is_wall = red && abs(x - red) <= 2;
        for (int y = 0; y <= h; y++) {
            int level = 15 - y * 11 / (HIGH + 1);
            fx_shade(LEFT + x, MID - y, level, is_wall ? FX_RED : FX_WHITE);
            fx_shade(LEFT + x, MID + y, level, is_wall ? FX_RED : FX_WHITE);
        }
    }
    for (int y = -HIGH - 3; y <= HIGH + 3; y++) {
        for (int k = 0; k < 3 && runs; k++) {               // the chirp on its way
            int r = wave - k * 5, x = r - y * y / (r + 24);
            if (r > 3 && x > 3 && r < WIDE && (!red || x < red - 2)) fx_shade(LEFT + x, MID + y, 13 - k * 4 - r * 6 / WIDE, FX_WHITE);
        }
        if (red) fx_box(LEFT + red, MID + y, 2, 1, FX_RED);
        if (red && (y & 3) == 0) fx_line(LEFT + red + 2, MID + y + 2, LEFT + red + 5, MID + y - 1, FX_RED);
    }
    fx_box(LEFT - 7, MID - 14, 5, 29, FX_WHITE);            // the badge from the side, its screen to the right
    fx_box(LEFT - 2, MID - 11, 1, 14, FX_RED);
    fx_box(LEFT - 2, MID + 7, 1, 3, FX_RED);
    for (int i = 0; i <= 4; i++) fx_box(LEFT + i * (WIDE - 1) / 4, MID + HIGH + 7, 1, i % 2 ? 2 : 4, FX_GREY);
    fx_box(LEFT, MID + HIGH + 7, WIDE, 1, FX_GREY);
}

void sonar_draw(uint32_t now) {
    char t[48], a[16], b[16];
    if (!s_so) { ui_text_wrap(T("Not enough memory right now", "现在内存不够"), 18, 72, 204, 2, AL_LEFT, C_TEXT, F_M); return; }
    bool deaf = s_so->state != KEPT && now - s_so->heard_at > DEAF_MS, has = s_so->mm && !deaf;
    if (deaf) { memset(&s_so->view, 0, sizeof(s_so->view)); s_so->mm = 0; }
    snprintf(t, sizeof(t), has ? "%d.%02d" : "--", (s_so->mm + 5) / 1000, (s_so->mm + 5) % 1000 / 10);
    ui_text(t, 18, 44, 204, AL_LEFT, s_so->state == KEPT ? C_HOT : C_TEXT, F_2XL);
    if (has) ui_text(T("m", "米"), 26 + ui_text_width(t, F_2XL), 56, 60, AL_LEFT, C_TEXT, F_L);
    const char *says = deaf ? T("I can't hear my own chirp", "听不到自己的声音")
                     : s_so->state == AIMS ? T("Hold still, wait for a chime", "拿稳，听到提示音为止")
                     : s_so->state == MISSED ? T("No clear echo, try again", "没有清楚的回声，再试一次")
                     : s_so->state == KEPT ? T("Measured", "测好了")
                     : s_so->view.is_noisy && !has ? T("Too noisy here", "这里太吵")
                     : T("Point the screen at it", "屏幕对准目标，按确定键");
    ui_text(says, 18, 90, 204, AL_LEFT, s_so->state == MISSED ? C_HOT : s_so->state == LIVE && !deaf ? C_TEXT : C_MUTED, F_S);
    if (s_so->last) {
        snprintf(a, sizeof(a), "%d.%02d", (s_so->last + 5) / 1000, (s_so->last + 5) % 1000 / 10);
        int area = (int)((int64_t)s_so->last * s_so->mm / 100000);      // 1/10 m²
        snprintf(b, sizeof(b), "%d.%d", area / 10, area % 10);
        if (s_so->state == KEPT) snprintf(t, sizeof(t), T("x %s m = %s m²", "× %s 米 = %s 平方米"), a, b);
        else snprintf(t, sizeof(t), T("Before: %s m", "上一次：%s 米"), a);
        ui_text(t, 18, 110, 204, AL_LEFT, C_MUTED, F_S);
    }
    ui_fx(132, 244);
    draw_way(now);
    snprintf(t, sizeof(t), T("%d m", "%d 米"), s_so->reach / 1000);
    ui_text(t, 150, 246, 80, AL_RIGHT, C_MUTED, F_XS);
    ui_text("0", 21, 246, 20, AL_LEFT, C_MUTED, F_XS);
    ui_legend_tap("", s_so->state == KEPT ? T("Next", "再测") : s_so->state == AIMS ? T("Stop", "停止") : T("Measure", "测量"), "");
    ui_legend_hold("", "");
}
