#pragma once
// What a voice looks like: 32 bands from low to high, each 0..100, for 16 kHz sound. Integers only, the chip has no FPU.
// It fits itself to the room: the noise that is always there stays at 0, and a soft voice fills the scale like a loud one.
#include <stdbool.h>
#include <stdint.h>

enum { SPEC_BANDS = 32, SPEC_HOP = 256 };                 // a new picture every 16 ms

typedef struct {
    int16_t past[SPEC_HOP], now[SPEC_HOP];
    int fill, top;                                        // top: how far the voice reaches over the noise, 1/256 of a doubling
    uint32_t hops;
    int16_t floor[SPEC_BANDS];
    uint8_t level[SPEC_BANDS];
} spectrum_t;

void spectrum_start(spectrum_t *s);
bool spectrum_feed(spectrum_t *s, const int16_t *pcm, int n);   // true when `level` is new
