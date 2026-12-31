#pragma once
#include <stdbool.h>
#include <stdint.h>

// Notices that something moves in a room, from how Wi-Fi arrives: a body changes the echoes, so the strength of the single
// carriers changes against each other. No picture, no person, only "the room is not as it was a moment ago".
// Made for ten frames a second.

enum { SENSE_RAW = 128, SENSE_BANDS = 13, SENSE_BACK = 4, SENSE_LEARN = 150, SENSE_ALARM = 50 };
typedef struct {
    uint16_t past[SENSE_BACK][SENSE_BANDS];         // the shape of the last frames, smoothed
    uint32_t calm;                                  // how much the quiet room changes
    int frames, held;
} sense_t;

void sense_start(sense_t *s);
// One frame of channel state: 64 carriers of (imaginary, real). Returns 0..100, SENSE_ALARM and more is movement.
int  sense_frame(sense_t *s, const int8_t raw[SENSE_RAW]);
bool sense_learning(const sense_t *s);
bool sense_moved(const sense_t *s);                 // movement that goes on for a second and a half
