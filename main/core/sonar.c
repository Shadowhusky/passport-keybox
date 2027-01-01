#include "sonar.h"

#include <math.h>
#include <string.h>

enum { LOW_HZ = 15000, HIGH_HZ = 21000, LEN = SONAR_LEN + SONAR_TAPS / SONAR_THIN, FIRST = 40, HAND_FROM = 2, SETTLED = 12 };
#define TURN        6.2831853f
#define MM_PER_BIN  21.47f                                  // half of what sound travels in 1/8000 s at 21 °C
#define MIC_MM      12                                      // half the way from the speaker to the microphone
#define AVERAGE     0.3f                                    // how much the newest chirp counts
#define FADE        0.86f
#define HAND        0.045f                                  // the weakest hand, loudness times bins
#define UNSURE      0.07f                                   // how far the pattern of the warmth is off
#define WALL        0.9f                                    // loudness of a wall at 1 cm, against the chirp itself

// The speaker and the case ring on for a while. In dB below the chirp every 10 cm, measured on a badge; an echo has to beat it.
static const uint8_t k_ring[] = { 0, 14, 22, 26, 36, 43, 44, 50, 52, 54, 56, 59 };

static void thin(const sonar_t *s, const int16_t *x, int from, sonar_z_t *out) {        // one sample from SONAR_TAPS, shifted down by 18 kHz
    static const int16_t k_cos[8] = { 16384, -11585, 0, 11585, -16384, 11585, 0, -11585 };
    int32_t re = 0, im = 0;
    for (int i = 0; i < SONAR_TAPS; i++) {
        int32_t v = (x[i] * s->low[i]) >> 15;
        re += v * k_cos[(from + i) & 7];
        im += v * k_cos[(from + i + 2) & 7];                // the same a quarter turn apart
    }
    out->re = (int16_t)(re >> 14);
    out->im = (int16_t)(im >> 14);
}

void sonar_init(sonar_t *s, int chunks) {
    static const float k_mid = (SONAR_TAPS - 1) / 2.0f;
    float phase = 0, sum = 0, tap[SONAR_TAPS];
    memset(s, 0, sizeof(*s));
    s->chunks = chunks;
    s->round = SONAR_CHUNK * chunks / SONAR_THIN;
    s->ready = -1;
    for (int i = 0; i < SONAR_TAPS; i++) {
        float t = (float)i - k_mid, soft = 0.54f - 0.46f * cosf(TURN * ((float)i + 0.5f) / SONAR_TAPS);
        sum += tap[i] = sinf(TURN * 3500 / SONAR_HZ * t) / t * soft;
    }
    for (int i = 0; i < SONAR_TAPS; i++) s->low[i] = (int16_t)(tap[i] / sum * 32767.0f);
    for (int i = 0; i < SONAR_CHIRP; i++) {
        float soft = 0.5f - 0.5f * cosf(TURN * ((float)i + 0.5f) / SONAR_CHIRP);
        phase += TURN * (LOW_HZ + (float)(HIGH_HZ - LOW_HZ) * (float)i / SONAR_CHIRP) / SONAR_HZ;
        s->wave[i] = (int16_t)(sinf(phase) * soft * (chunks == SONAR_FAST ? 18750.0f : 30000.0f));       // room for a tone beside it
    }
    for (int k = 0; k < LEN; k++) {
        int16_t x[SONAR_TAPS];
        int from = (k + 1) * SONAR_THIN - SONAR_TAPS;
        for (int i = 0; i < SONAR_TAPS; i++) x[i] = from + i >= 0 && from + i < SONAR_CHIRP ? s->wave[from + i] : 0;
        thin(s, x, from + 4800, &s->like[k]);
    }
}

void sonar_forget(sonar_t *s) {
    memset(s->re, 0, sizeof(s->re));
    memset(s->im, 0, sizeof(s->im));
    memset(s->path, 0, sizeof(s->path));
    memset(s->mm, 0, sizeof(s->mm));
    s->n = 0;
    s->hiss = s->left = 0;
}

void sonar_hear(sonar_t *s, const int16_t *pcm) {
    memcpy(s->past + SONAR_TAPS, pcm, SONAR_CHUNK * sizeof(pcm[0]));
    for (int i = SONAR_THIN; i <= SONAR_CHUNK; i += SONAR_THIN) thin(s, s->past + i, i, &s->heard[s->fills][s->at++]);
    memmove(s->past, s->past + SONAR_CHUNK, SONAR_TAPS * sizeof(pcm[0]));
    if (s->at < s->round) return;
    s->at = 0;
    if (s->ready >= 0) return;                              // the last one is still being looked at: this one is written over
    s->ready = s->fills;
    s->fills ^= 1;
}

static void compare(const sonar_t *s, const sonar_z_t *h, int lag, float *re, float *im) {
    int32_t a = 0, b = 0;
    int at = lag % s->round;
    for (int k = 0; k < LEN; k++, at = at + 1 < s->round ? at + 1 : 0) {
        a += (h[at].re * s->like[k].re + h[at].im * s->like[k].im) >> 8;
        b += (h[at].im * s->like[k].re - h[at].re * s->like[k].im) >> 8;
    }
    *re = (float)a;
    *im = (float)b;
}

static float ring_at(int bin) {
    float cm = (float)bin * MM_PER_BIN / 10.0f, db = 62;
    int i = (int)cm / 10;
    if (i + 1 < (int)sizeof(k_ring)) db = k_ring[i] + (k_ring[i + 1] - k_ring[i]) * (cm / 10.0f - (float)i);
    return powf(10.0f, -db / 20.0f);
}

static int middle(const int *v, int n) {
    int s[SONAR_LAST], k;
    for (int i = 0; i < n; i++) {
        for (k = i; k && s[k - 1] > v[i]; k--) s[k] = s[k - 1];
        s[k] = v[i];
    }
    return s[n / 2];
}

// The value that a quarter of them exceed.
static float upper(const float *v, int n) {
    float low = 0, high = 0;
    for (int i = 0; i < n; i++) high = fmaxf(high, v[i]);
    for (int k = 0; k < 12; k++) {
        float mid = (low + high) / 2;
        int over = 0;
        for (int i = 0; i < n; i++) over += v[i] > mid;
        if (over > n / 4) low = mid; else high = mid;
    }
    return high;
}

typedef struct { int at; float part, loud, re, im; } direct_t;

// The chirp itself is by far the loudest. Its time, strength and phase are what the echoes are measured against.
static direct_t find_chirp(const sonar_t *s, const sonar_z_t *h) {
    direct_t d = { 0, 0, 0, 1, 0 };
    float re, im, most = 0, last = 0;
    int start = 0;
    for (int i = 0; i < s->round; i++) {
        int32_t v = 0;
        for (int k = 20; k < 60; k += 4) { const sonar_z_t *z = &h[(i + k) % s->round]; v += (z->re * z->re + z->im * z->im) >> 4; }
        if ((float)v > most) { most = (float)v; start = i; }
    }
    for (int i = -14; i <= 14; i++) {
        compare(s, h, start + i + s->round, &re, &im);
        float v = sqrtf(re * re + im * im);
        if (v > d.loud) d = (direct_t){ start + i, last, v, re, im };
        else if (i > -14 && d.at == start + i - 1) { float l = d.part, bend = l - 2 * d.loud + v; d.part = bend < 0 ? 0.5f * (l - v) / bend : 0; }
        last = v;
    }
    if (d.loud > 0) { d.re /= d.loud * d.loud; d.im /= d.loud * d.loud; }
    return d;
}

static int distance(const float *level, int b, float part) {     // the top of a peak lies between two bins
    float l = level[b - 1], m = level[b], r = level[b + 1], bend = l - 2 * m + r, off = bend < 0 ? 0.5f * (l - r) / bend : 0;
    return (int)(((float)b + fmaxf(-0.5f, fminf(0.5f, off)) - part) * MM_PER_BIN) + MIC_MM;
}

bool sonar_look(sonar_t *s, sonar_view_t *out) {
    const sonar_z_t *h = s->heard[s->ready];
    float re, im, hiss = 0, level[SONAR_BINS];
    memset(out, 0, sizeof(*out));
    direct_t d = find_chirp(s, h);
    for (int i = 0; i < 40; i++) {                          // the quiet before the chirp
        compare(s, h, d.at - LEN - 12 - i * 2 + s->round, &re, &im);
        hiss += re * re + im * im;
    }
    hiss = sqrtf(hiss / 40) / (d.loud + 1);
    if (d.loud < 20000 || hiss > 0.1f) { s->ready = -1; return false; }

    float x[SONAR_BINS], y[SONAR_BINS], add[SONAR_BINS], best_gain = 0;      // first what moved, then what speaks for every bin
    for (int b = 0; b < SONAR_BINS; b++) {                  // turned by the chirp's own phase, so that the rounds add up
        compare(s, h, d.at + b + s->round, &re, &im);
        x[b] = re * d.re + im * d.im;
        y[b] = im * d.re - re * d.im;
        if (b >= FIRST) add[b - FIRST] = hypotf(x[b] - s->re[b], y[b] - s->im[b]);
    }
    s->ready = -1;
    // A click differs from the average all over the place, something that moves only where it is.
    if (s->n) hiss = fmaxf(hiss, upper(add, SONAR_BINS - FIRST) * 0.8f);
    float usual = s->n ? s->hiss : hiss, trust = hiss > usual * 1.5f ? usual * usual / (hiss * hiss) : 1, share = s->n ? fmaxf(AVERAGE, 1.0f / (float)(s->n + 1)) * trust : 1;
    s->hiss = usual + (fminf(hiss, usual * 2) - usual) * (hiss < usual ? 0.3f : 0.05f);
    s->left = (1 - share) * (1 - share) * s->left + share * share * (hiss * hiss);
    out->is_noisy = s->hiss > 0.002f;
    float noise = fmaxf(sqrtf(s->left), 0.0001f);
    for (int b = 0; b < SONAR_BINS; b++) {
        float one = hypotf(x[b], y[b]);
        s->re[b] += (x[b] - s->re[b]) * share;
        s->im[b] += (y[b] - s->im[b]) * share;
        level[b] = hypotf(s->re[b], s->im[b]);
        if (trust > 0.5f && one > level[b] && one > hiss * 4) level[b] = one * 0.9f;     // it moves, and its echoes do not add up
        float gain = level[b] * (float)b * MM_PER_BIN / 10.0f / WALL;
        out->echo[b] = (uint16_t)(gain > 4 ? 4000 : gain * 1000);
    }

    for (int b = 0; b < SONAR_BINS; b++) {
        float gain = level[b] * (float)b, over = level[b] / ring_at(b), clear = level[b] / noise;
        bool is_top = b * MM_PER_BIN > SONAR_NEAR_MM && b * MM_PER_BIN < SONAR_FAR_MM && level[b] >= level[b - 1] && level[b] > level[b + 1];
        add[b] = is_top && over > 1.5f && clear > 3.5f ? fminf(logf(clear), 2.5f) : 0;
        if (add[b] > 0 && gain > best_gain) best_gain = gain;
    }
    float old = 0, older = 0, most = 0;
    for (int b = 1; b + 2 < SONAR_BINS; b++) {              // the best way to be here now, when nothing moves more than two bins in a round
        float here = s->path[b], from = fmaxf(here, fmaxf(0.9f * fmaxf(old, s->path[b + 1]), 0.8f * fmaxf(older, s->path[b + 2])));
        float like = best_gain > 0 ? level[b] * (float)b / best_gain : 0;
        older = old;
        old = here;
        s->path[b] = from * FADE + add[b] * like * fminf(1, trust * 2);
        if (s->path[b] > most) most = s->path[b];
    }
    s->n++;
    if (most < 4) { s->mm[0] = 0; return true; }
    int b = 1;
    while (s->path[b] < most * 0.7f) b++;                   // the nearest of the good ones: what lies behind it can be a second bounce
    while (b + 2 < SONAR_BINS && s->path[b + 1] > s->path[b]) b++;
    for (int i = b - 1; i <= b + 1; i++) if (level[i] > level[b]) b = i;
    int mm = distance(level, b, d.part), n = 0, low = mm, high = mm;
    memmove(s->mm + 1, s->mm, sizeof(s->mm) - sizeof(s->mm[0]));
    s->mm[0] = mm;
    while (n < SONAR_LAST && s->mm[n]) {
        if (s->mm[n] < low) low = s->mm[n];
        if (s->mm[n] > high) high = s->mm[n];
        n++;
    }
    out->mm = middle(s->mm, n < 5 ? n : 5);
    out->is_steady = n == SONAR_LAST && high - low < 15 && most > 8;
    return true;
}

// The speaker warms up from what it plays, and then the case rings a little differently, by far more than a hand changes what is heard.
// But warmth always changes it in the same way. That pattern is learned first and then taken out of every round, however strong it is.
static int follow(sonar_t *s, const float *x, const float *y, float part) {
    float *room_re = s->re, *room_im = s->im, *warm_re = s->re + SONAR_HAND_BINS, *warm_im = s->im + SONAR_HAND_BINS, *still_re = warm_re + SONAR_HAND_BINS, *still_im = warm_im + SONAR_HAND_BINS;
    float re[SONAR_HAND_BINS], im[SONAR_HAND_BINS], apart[SONAR_HAND_BINS], most = 0, all = 0, c_re = 0, c_im = 0, still = 0, moving = 0;
    int n = s->n, at = 0;
    if (n < SONAR_LEARNS) s->n++;
    if (n < SETTLED) {                                      // the first rounds still have the start of the sound in them
        for (int b = 0; b < SONAR_HAND_BINS; b++) {
            float share = n < 6 ? 1 : 1.0f / (float)(n - 4);
            room_re[b] += (x[b] - room_re[b]) * share;
            room_im[b] += (y[b] - room_im[b]) * share;
        }
        return -1;
    }
    for (int b = 0; b < SONAR_HAND_BINS; b++) {
        re[b] = x[b] - room_re[b];
        im[b] = y[b] - room_im[b];
        if (n < SONAR_LEARNS) {                             // it grows all the while, so the later rounds tell more
            warm_re[b] += re[b] * (float)(n - SETTLED + 1);
            warm_im[b] += im[b] * (float)(n - SETTLED + 1);
        }
        all += warm_re[b] * warm_re[b] + warm_im[b] * warm_im[b];
        c_re += warm_re[b] * re[b] + warm_im[b] * im[b];
        c_im += warm_re[b] * im[b] - warm_im[b] * re[b];
    }
    c_re /= all + 1e-12f;
    c_im /= all + 1e-12f;
    for (int b = 0; b < SONAR_HAND_BINS; b++) {
        re[b] -= c_re * warm_re[b] - c_im * warm_im[b];
        im[b] -= c_re * warm_im[b] + c_im * warm_re[b];
        apart[b] = fmaxf(0, hypotf(re[b], im[b]) - UNSURE * sqrtf((c_re * c_re + c_im * c_im) * (warm_re[b] * warm_re[b] + warm_im[b] * warm_im[b])));
        if (b >= HAND_FROM && b + 1 < SONAR_HAND_BINS) most = fmaxf(most, apart[b] * (float)(b + 4));
    }
    if (n < SONAR_LEARNS) {
        if (n >= SONAR_LEARNS - 8) s->hiss += most / 8;
        return -1;
    }
    if (most <= fmaxf(HAND, s->hiss * 2.2f)) {
        float c = c_re * c_re + c_im * c_im, turn = c * all > 0.0004f ? 0.02f / c : 0;      // learns the pattern better while it is strong
        for (int b = 0; b < SONAR_HAND_BINS; b++) {
            warm_re[b] += (re[b] * c_re + im[b] * c_im) * turn;
            warm_im[b] += (im[b] * c_re - re[b] * c_im) * turn;
            room_re[b] += re[b] * 0.03f;
            room_im[b] += im[b] * 0.03f;
            still_re[b] = still_im[b] = 0;
        }
        s->left = 0;
        return 0;
    }
    for (int b = HAND_FROM; b + 1 < SONAR_HAND_BINS; b++) {
        if (!at && apart[b] * (float)(b + 4) > most * 0.6f && apart[b] >= apart[b - 1] && apart[b] > apart[b + 1]) at = b;       // the nearest: the arm and the shadow lie behind it
        still_re[b] += (re[b] - still_re[b]) * 0.03f;
        still_im[b] += (im[b] - still_im[b]) * 0.03f;
        still += still_re[b] * still_re[b] + still_im[b] * still_im[b];
        moving += apart[b] * apart[b];
    }
    s->left = still > moving * 0.8f ? s->left + 1 : 0;      // no hand keeps as still as that: something was put there, and belongs to the room from now on
    if (s->left > 100) s->n = 6;
    if (s->n == 6) memset(warm_re, 0, 2 * SONAR_HAND_BINS * sizeof(float)), memset(warm_im, 0, 2 * SONAR_HAND_BINS * sizeof(float)), s->hiss = s->left = 0;
    return at ? distance(apart, at, part) : 0;
}

int sonar_hand(sonar_t *s) {
    const sonar_z_t *h = s->heard[s->ready];
    float re, im, x[SONAR_HAND_BINS], y[SONAR_HAND_BINS];
    direct_t d = find_chirp(s, h);
    bool is_heard = d.loud >= 8000;
    for (int b = 0; b < SONAR_HAND_BINS && is_heard; b++) {
        compare(s, h, d.at + b + s->round, &re, &im);
        x[b] = re * d.re + im * d.im;
        y[b] = im * d.re - re * d.im;
    }
    s->ready = -1;
    return is_heard ? follow(s, x, y, d.part) : -2;
}
