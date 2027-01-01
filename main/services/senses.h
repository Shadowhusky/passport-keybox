#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "batt_log.h"

// What the chip can tell about the room and about itself.
// The chip can feel the room only in the first Wi-Fi start after a restart, so the badge restarts to stand guard.
void senses_guard_restart(bool silent);
enum { GUARD_NONE, GUARD_BARKS, GUARD_SILENT, GUARD_START };    // GUARD_START: a page opened with it does what OK does there
int  senses_guard_boot(void);                         // what the restart was for; before Wi-Fi starts
bool senses_watch_start(void);                        // needs Wi-Fi; false when it is off
void senses_watch_pause(void);                        // Wi-Fi is gone, but it may come back
void senses_watch_stop(void);                         // and gives the memory back
bool senses_watching(void);
typedef struct { bool learning, moved; int level; uint32_t frames; } senses_room_t;     // level: see core/sense.h
void senses_room(senses_room_t *out);

enum { NO_TEMPERATURE = -99 };
typedef struct { int soc, mv, chip_c, rssi, minutes_left; bool charging; uint32_t up_s, heap; } senses_vitals_t;   // rssi: 0 without Wi-Fi
void senses_vitals(senses_vitals_t *out);
int  senses_battery(uint8_t out[BATT_SLOTS]);         // returns how many values, oldest first
void senses_tick(uint32_t now_ms);
