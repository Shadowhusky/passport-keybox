#pragma once
#include <stdbool.h>
#include <stdint.h>

// The battery of the last 24 hours, one value every 5 minutes. It lives in memory that a restart does not clear.
enum { BATT_SLOTS = 288, BATT_STEP_S = 300, BATT_GAP = 255 };
typedef struct {
    uint32_t mark, at;                              // at: epoch seconds of the newest value
    uint16_t n;
    uint8_t soc[BATT_SLOTS];                        // oldest first; BATT_GAP while the badge was asleep
} batt_log_t;

void batt_log_add(batt_log_t *l, uint32_t now, int soc);
int  batt_minutes_left(const batt_log_t *l);        // at the pace since it was last charged; -1 = too early to say
bool batt_charging(const batt_log_t *l);            // the value rose in the last half hour
