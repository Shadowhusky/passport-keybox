#include "wake_time.h"

enum { DAY = 86400, EARLY = 180, SHORT = 60 };

uint32_t wake_in(uint32_t local, int minute, int repeat) {
    uint32_t today = local / DAY, at = (uint32_t)minute * 60u;
    for (uint32_t d = 0;; d++) {
        uint32_t weekday = (today + d + 4) % 7;             // 1 January 1970 was a Thursday; 0 is Sunday
        if ((d == 0 && at <= local % DAY) || (repeat == WAKE_WORKDAYS && (weekday == 0 || weekday == 6))) continue;
        return d * DAY + at - local % DAY;
    }
}

uint32_t wake_nap(uint32_t left) {
    uint32_t early = left / 12 > EARLY ? left / 12 : EARLY;
    return left >= early + SHORT ? left - early : 0;
}
