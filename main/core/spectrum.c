#include "spectrum.h"
#include <string.h>

enum { N = 512, HALF = N / 2 };

static const int16_t QUARTER[HALF / 2 + 1] = {
    0, 402, 804, 1206, 1608, 2009, 2410, 2811, 3212, 3612, 4011, 4410, 4808, 5205, 5602, 5998,
    6393, 6786, 7179, 7571, 7962, 8351, 8739, 9126, 9512, 9896, 10278, 10659, 11039, 11417, 11793, 12167,
    12539, 12910, 13279, 13645, 14010, 14372, 14732, 15090, 15446, 15800, 16151, 16499, 16846, 17189, 17530, 17869,
    18204, 18537, 18868, 19195, 19519, 19841, 20159, 20475, 20787, 21096, 21403, 21705, 22005, 22301, 22594, 22884,
    23170, 23452, 23731, 24007, 24279, 24547, 24811, 25072, 25329, 25582, 25832, 26077, 26319, 26556, 26790, 27019,
    27245, 27466, 27683, 27896, 28105, 28310, 28510, 28706, 28898, 29085, 29268, 29447, 29621, 29791, 29956, 30117,
    30273, 30424, 30571, 30714, 30852, 30985, 31113, 31237, 31356, 31470, 31580, 31685, 31785, 31880, 31971, 32057,
    32137, 32213, 32285, 32351, 32412, 32469, 32521, 32567, 32609, 32646, 32678, 32705, 32728, 32745, 32757, 32765,
    32767,
};
// Bins of 31.25 Hz, spaced as the ear hears them.
static const uint8_t EDGE[SPEC_BANDS + 1] = { 3, 5, 7, 9, 11, 14, 17, 19, 22, 26, 29, 33, 37, 41, 46, 51, 56, 62, 68, 74, 81, 89, 97, 105, 115, 125, 135, 147, 159, 172, 186, 201, 218 };

static int sine(int k) {                                  // N to a turn, 1/32768
    k &= N - 1;
    int half = k & (HALF - 1), v = QUARTER[half > HALF / 2 ? HALF - half : half];
    return k >= HALF ? -v : v;
}
static int cosine(int k) { return sine(k + HALF / 2); }

// 256 complex values in place, halved at every step so that nothing can overflow.
static void fft(int16_t *re, int16_t *im) {
    for (int i = 1, j = 0; i < HALF; i++) {
        int bit = HALF >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { int16_t t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= HALF; len <<= 1) {
        for (int k = 0; k < len / 2; k++) {
            int c = cosine(k * (N / len)), s = -sine(k * (N / len));
            for (int a = k; a < HALF; a += len) {
                int b = a + len / 2;
                int tr = (re[b] * c - im[b] * s) >> 15, ti = (re[b] * s + im[b] * c) >> 15;
                re[b] = (int16_t)((re[a] - tr) >> 1);
                im[b] = (int16_t)((im[a] - ti) >> 1);
                re[a] = (int16_t)((re[a] + tr) >> 1);
                im[a] = (int16_t)((im[a] + ti) >> 1);
            }
        }
    }
}

static int log2_256(uint32_t v) {                         // 256 * log2(v)
    if (!v) return 0;
    int e = 31 - __builtin_clz(v);
    uint32_t m = e >= 8 ? v >> (e - 8) : v << (8 - e);    // 256..511
    int f = (int)m - 256;
    return e * 256 + f + ((f * (256 - f) * 22) >> 14);    // within 0.01 of the curve
}

enum { LEAST_TOP = 256 * 7, OVER_NOISE = 256 * 3, QUIET_ROOM = 256 * 27 };    // 21 dB; noise jumps by 9 dB over its floor; -62 dBFS of noise

void spectrum_start(spectrum_t *s) {
    memset(s, 0, sizeof(*s));
    for (int b = 0; b < SPEC_BANDS; b++) s->floor[b] = QUIET_ROOM;     // a guess, for somebody who speaks at once
}

static void look(spectrum_t *s) {
    int16_t re[HALF], im[HALF];
    int32_t sum = 0;
    int peak = 1, gain = 0;
    for (int i = 0; i < SPEC_HOP; i++) sum += s->past[i] + s->now[i];
    int middle = sum / N;
    for (int i = 0; i < N; i++) {
        int v = (i < SPEC_HOP ? s->past[i] : s->now[i - SPEC_HOP]) - middle;
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    while (gain < 12 && peak << (gain + 1) < 16384) gain++;   // a soft voice keeps its detail through the halving
    for (int i = 0; i < N; i++) {
        int v = ((i < SPEC_HOP ? s->past[i] : s->now[i - SPEC_HOP]) - middle) * (1 << gain);
        int w = sine(i / 2);                              // Hann: the square of half a turn of sine
        if (peak >= 16384) v >>= 1;
        v = (int)(((int64_t)v * w >> 15) * w >> 15);
        if (i & 1) im[i >> 1] = (int16_t)v; else re[i >> 1] = (int16_t)v;
    }
    fft(re, im);
    int shift = (peak >= 16384 ? -1 : gain) * 512, heard = 0, over[SPEC_BANDS];
    for (int b = 0; b < SPEC_BANDS; b++) {
        uint32_t most = 0;
        for (int k = EDGE[b]; k < EDGE[b + 1]; k++) {     // the real spectrum out of the half-size complex one
            int ar = re[k], ai = im[k], br = re[HALF - k], bi = -im[HALF - k];
            int er = ar + br, ei = ai + bi, dr = ai - bi, di = br - ar, c = cosine(k), n = -sine(k);
            int xr = er + (int)(((int64_t)dr * c - (int64_t)di * n) >> 15), xi = ei + (int)(((int64_t)dr * n + (int64_t)di * c) >> 15);
            uint32_t p = (uint32_t)(xr * xr) + (uint32_t)(xi * xi);
            if (p > most) most = p;
        }
        int v = log2_256(most + 1) + 12 * 512 - shift, f = s->floor[b];
        // The floor follows a quieter room at once and a louder one slowly: 2 dB a second, faster while it is still a guess.
        f = v < f ? f - (f - v + 3) / 4 : f + (s->hops < 40 ? 8 : 3);
        s->floor[b] = (int16_t)f;
        over[b] = v - f - OVER_NOISE;
        if (over[b] > heard) heard = over[b];
    }
    s->top = heard > s->top ? s->top + (heard - s->top + 1) / 2 : s->top - 6;     // 8 dB a second back to the finest scale
    if (s->top < LEAST_TOP) s->top = LEAST_TOP;
    for (int b = 0; b < SPEC_BANDS; b++) {
        int v = over[b] <= 0 ? 0 : over[b] * 100 / s->top, was = s->level[b];
        if (v > 100) v = 100;
        s->level[b] = (uint8_t)(v >= was ? v : was - (was - v + 2) / 3);          // up at once, down softly
    }
    s->hops++;
}

bool spectrum_feed(spectrum_t *s, const int16_t *pcm, int n) {
    bool fresh = false;
    while (n > 0) {
        int part = SPEC_HOP - s->fill < n ? SPEC_HOP - s->fill : n;
        memcpy(s->now + s->fill, pcm, (size_t)part * sizeof(*pcm));
        s->fill += part;
        pcm += part;
        n -= part;
        if (s->fill < SPEC_HOP) break;
        look(s);
        memcpy(s->past, s->now, sizeof(s->past));
        s->fill = 0;
        fresh = true;
    }
    return fresh;
}
