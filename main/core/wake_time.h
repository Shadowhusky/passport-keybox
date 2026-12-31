#pragma once
#include <stdint.h>

enum { WAKE_ONCE, WAKE_DAILY, WAKE_WORKDAYS, WAKE_REPEATS };

// Seconds until the clock shows `minute` of the day again on a day that counts, at least 1. `local`: epoch seconds of the wall clock.
uint32_t wake_in(uint32_t local, int minute, int repeat);

// How long to sleep deeply when something is due in `left` seconds. The clock of deep sleep is inexact, so it wakes early,
// looks at the time again and sleeps the rest. 0 = stay awake, it is near.
uint32_t wake_nap(uint32_t left);
