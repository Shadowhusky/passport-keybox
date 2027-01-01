#pragma once
#include <stdbool.h>
#include <stdint.h>

// Distance by sound. The speaker plays a chirp from 15 to 21 kHz, above speech and most noise and hardly heard by people.
// The microphone hears it at once and then its echoes. What it hears is shifted down and thinned out to 8000 complex
// samples a second and compared with the chirp, which turns every echo into a narrow peak: its delay is the way there and back.
// Chirps are averaged, loud moments count less, and a path through the last seconds tells a surface from chance.

enum {
    SONAR_HZ = 48000, SONAR_CHUNK = 240, SONAR_CHIRP = 480, SONAR_THIN = 6, SONAR_LEN = SONAR_CHIRP / SONAR_THIN, SONAR_TAPS = 48,
    SONAR_FAR = 15, SONAR_FAST = 6,                         // chunks from one chirp to the next: 75 ms to measure a room, 30 ms to follow a hand
    SONAR_ROUND = SONAR_CHUNK * SONAR_FAR / SONAR_THIN,
    SONAR_BINS = 234,                                       // a bin is 2.14 cm, so 5 m
    SONAR_NEAR_MM = 220, SONAR_FAR_MM = 4900, SONAR_LAST = 8,
    SONAR_HAND_BINS = 44, SONAR_LEARNS = 36,                // rounds until it knows what is around without a hand
};

typedef struct { int16_t re, im; } sonar_z_t;
typedef struct sonar {
    int16_t wave[SONAR_CHIRP];                              // to be played at the start of every round
    int16_t low[SONAR_TAPS], past[SONAR_TAPS + SONAR_CHUNK];
    sonar_z_t like[SONAR_LEN + SONAR_TAPS / SONAR_THIN], heard[2][SONAR_ROUND];
    int chunks, round;                                      // the time between two chirps, and the same in thinned samples
    int at;                                                 // thinned samples of this round so far
    volatile int ready;                                     // which of the two is complete, -1 = none
    int fills;
    float re[SONAR_BINS], im[SONAR_BINS], path[SONAR_BINS], hiss, left;    // left: noise that is still in the average, squared
    int mm[SONAR_LAST], n;
} sonar_t;
typedef struct {
    uint16_t echo[SONAR_BINS];                              // strength by distance, 1000 = as a wall at that distance would be
    int mm;                                                 // the surface, 0 = none
    bool is_steady, is_noisy;
} sonar_view_t;

void sonar_init(sonar_t *s, int chunks);
void sonar_forget(sonar_t *s);                              // what was measured so far; may be called while the microphone runs
void sonar_hear(sonar_t *s, const int16_t *pcm);            // the next SONAR_CHUNK samples of the microphone; `ready` tells of a full round
bool sonar_look(sonar_t *s, sonar_view_t *out);             // works on the round that is ready and frees it. False: the chirp itself was not heard
int  sonar_hand(sonar_t *s);                                // the same for a hand close by, in mm: 0 = none, -1 = still learning, -2 = no chirp
