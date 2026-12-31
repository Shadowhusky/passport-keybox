#include "sense.h"

#include <string.h>

// HOLD: a router that changes between its aerials looks like a movement of 8 frames. TIMES: this much more than the quiet room.
enum { SETTLE = 10, HOLD = 14, TIMES = 3, CALM_MIN = 60, ONE = 16384 };

static uint32_t root(uint32_t v) {
    uint32_t r = 0;
    for (uint32_t bit = 1u << 14; bit; bit >>= 1) if ((r + bit) * (r + bit) <= v) r += bit;
    return r;
}

void sense_start(sense_t *s) { memset(s, 0, sizeof(*s)); }

int sense_frame(sense_t *s, const int8_t raw[SENSE_RAW]) {
    uint32_t band[SENSE_BANDS] = {0}, sum = 0, change = 0;
    for (int i = 0; i < 52; i++) {
        int k = i < 26 ? i + 1 : i + 12;                            // 0 and 27..37 carry nothing
        int im = raw[k * 2], re = raw[k * 2 + 1];
        uint32_t amp = root((uint32_t)(im * im + re * re) << 8);
        band[i / 4] += amp;
        sum += amp;
    }
    if (!sum) return 0;
    uint16_t *then = s->past[s->frames % SENSE_BACK], *last = s->past[(s->frames + SENSE_BACK - 1) % SENSE_BACK];
    for (int i = 0; i < SENSE_BANDS; i++) {
        uint32_t v = band[i] * SENSE_BANDS * 64u / sum * (ONE / 64) + band[i] * SENSE_BANDS * 64u % sum * (ONE / 64) / sum;    // the receiver sets its own gain for every frame
        if (v > 4 * ONE - 1) v = 4 * ONE - 1;
        if (s->frames) v = (v + last[i]) / 2;
        change += v > then[i] ? v - then[i] : then[i] - v;
        then[i] = (uint16_t)v;
    }
    change /= SENSE_BANDS;
    s->frames++;
    if (s->frames >= 1 << 30) s->frames -= 1 << 29;
    if (s->frames <= SETTLE) { s->calm = change * 16; return 0; }
    bool learn = s->frames <= SENSE_LEARN;
    int32_t d = (int32_t)(change * 16) - (int32_t)s->calm;          // in 1/16
    if (!learn && d > (int32_t)s->calm) d = (int32_t)s->calm;       // a new fan is usual after some minutes, a visitor is not
    s->calm += d / (d < 0 ? (learn ? 16 : 256) : (learn ? 32 : 2048));
    if (learn) return 0;
    uint32_t calm = s->calm < CALM_MIN * 16 ? CALM_MIN * 16 : s->calm, level = change * 16 * SENSE_ALARM / (calm * TIMES);
    s->held += level >= SENSE_ALARM ? 1 : -1;
    s->held = s->held < 0 ? 0 : s->held > HOLD * 2 ? HOLD * 2 : s->held;
    return level > 100 ? 100 : (int)level;
}

bool sense_learning(const sense_t *s) { return s->frames < SENSE_LEARN; }
bool sense_moved(const sense_t *s) { return s->held >= HOLD; }
