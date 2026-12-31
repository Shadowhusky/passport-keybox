#include "sonar.h"

#include <math.h>
#include <string.h>

enum { LOW_HZ = 5000, HIGH_HZ = 15000, NEAR_CM = 20, FAR_CM = 300 };

void sonar_init(sonar_t *s) {
    float phase = 0;
    for (int i = 0; i < SONAR_CHIRP; i++) {
        float soft = 0.5f - 0.5f * cosf(6.2831853f * ((float)i + 0.5f) / SONAR_CHIRP);
        phase += 6.2831853f * (LOW_HZ + (float)(HIGH_HZ - LOW_HZ) * (float)i / SONAR_CHIRP) / SONAR_HZ;
        s->wave[i] = (int16_t)(sinf(phase) * soft * 20000.0f);
        s->turned[i] = (int16_t)(cosf(phase) * soft * 20000.0f);
    }
}

void sonar_start(sonar_t *s) { s->done = 0; }

bool sonar_work(sonar_t *s, const int16_t *heard, int lags) {
    for (; lags && s->done < SONAR_LAGS; lags--, s->done++) {
        const int16_t *h = heard + s->done;
        int32_t a = 0, b = 0;
        for (int i = 0; i < SONAR_CHIRP; i++) {
            a += h[i] * s->wave[i] >> 7;
            b += h[i] * s->turned[i] >> 7;
        }
        uint32_t x = (uint32_t)(a < 0 ? -a : a) >> 13, y = (uint32_t)(b < 0 ? -b : b) >> 13;
        s->match[s->done] = (uint16_t)(x > y ? x + y * 3 / 8 : y + x * 3 / 8);       // close to the root of the squares
    }
    return s->done >= SONAR_LAGS;
}

bool sonar_view(const sonar_t *s, sonar_view_t *out) {
    int at = 0;
    uint32_t sum = 0, best = 0;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < SONAR_LAGS; i++) {
        sum += s->match[i];
        if (i < SONAR_LEAD && s->match[i] > s->match[at]) at = i;
    }
    uint32_t loud = s->match[at], floor = sum / SONAR_LAGS;
    if (loud < 100 || loud < floor * 12) return false;
    for (int b = 0; b < SONAR_BINS; b++) {
        uint32_t top = 0;
        for (int i = 0; i < SONAR_STEP; i++) if (s->match[at + b * SONAR_STEP + i] > top) top = s->match[at + b * SONAR_STEP + i];
        out->echo[b] = (uint16_t)(top * 1000u / loud);
    }
    // Sound gets weaker with the way, so far echoes count more. A wall beats the edge of the desk.
    for (int i = NEAR_CM * SONAR_HZ / 17150; i < FAR_CM * SONAR_HZ / 17150 && i < SONAR_BINS * SONAR_STEP - 1; i++) {
        uint32_t v = s->match[at + i], score = v * (uint32_t)i;
        if (v * 1000u < loud * 15u || v < s->match[at + i - 1] || v < s->match[at + i + 1] || score <= best) continue;
        best = score;
        out->cm = (i * 17150 + SONAR_HZ / 2) / SONAR_HZ;
    }
    return true;
}
