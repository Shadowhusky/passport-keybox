#pragma once
#include <stdbool.h>
#include <stdint.h>

// Distance by sound. The speaker plays a chirp of 3 ms, the microphone hears it at once and then its echoes.
// Comparing what was heard with the chirp turns every echo into a peak, and its delay is the way there and back.

enum { SONAR_HZ = 48000, SONAR_CHIRP = 144, SONAR_BINS = 120, SONAR_STEP = 8 };    // a bin: 8 samples, 2.9 cm
#define SONAR_HEAR 1680                                         // samples of one recording; the chirp starts in the first SONAR_LEAD
#define SONAR_LAGS (SONAR_HEAR - SONAR_CHIRP)
#define SONAR_LEAD (SONAR_LAGS - SONAR_BINS * SONAR_STEP)
#define SONAR_CM(bin) (((bin) * 2 + 1) * SONAR_STEP * 34300 / (SONAR_HZ * 4))

typedef struct {
    int16_t wave[SONAR_CHIRP], turned[SONAR_CHIRP]; // the chirp, and the same a quarter turn later
    uint16_t match[SONAR_LAGS];
    int done;
} sonar_t;
typedef struct {
    uint16_t echo[SONAR_BINS];                      // strength by distance, 1000 = as loud as the chirp itself
    int cm;                                         // the clearest echo, 0 = none
} sonar_view_t;

void sonar_init(sonar_t *s);
void sonar_start(sonar_t *s);
bool sonar_work(sonar_t *s, const int16_t *heard, int lags);    // a slice of the comparison; true when all is done
bool sonar_view(const sonar_t *s, sonar_view_t *out);           // false: the chirp itself was not heard
