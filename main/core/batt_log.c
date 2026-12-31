#include "batt_log.h"

#include <string.h>

enum { MARK = 0x4B424C31, SURE_SLOTS = 6, SURE_DROP = 2, PACE_SLOTS = 144 };

static bool valid(const batt_log_t *l) { return l->mark == MARK && l->n && l->n <= BATT_SLOTS; }

static void push(batt_log_t *l, uint8_t v) {
    if (l->n == BATT_SLOTS) memmove(l->soc, l->soc + 1, BATT_SLOTS - 1);
    else l->n++;
    l->soc[l->n - 1] = v;
}

void batt_log_add(batt_log_t *l, uint32_t now, int soc) {
    if (soc < 0 || soc > 100) return;
    if (!valid(l) || now < l->at || now - l->at >= (uint32_t)BATT_SLOTS * BATT_STEP_S) {
        memset(l, 0, sizeof(*l));
        l->mark = MARK;
        l->at = now;
        push(l, (uint8_t)soc);
        return;
    }
    uint32_t steps = (now - l->at) / BATT_STEP_S;
    if (!steps) return;
    l->at += steps * BATT_STEP_S;
    while (--steps) push(l, BATT_GAP);
    push(l, (uint8_t)soc);
}

int batt_minutes_left(const batt_log_t *l) {
    if (!valid(l)) return -1;
    int last = l->n - 1, i = last;
    while (i > 0 && last - i < PACE_SLOTS && l->soc[i - 1] != BATT_GAP && l->soc[i - 1] >= l->soc[i]) i--;
    int slots = last - i, drop = l->soc[i] - l->soc[last];
    if (slots < SURE_SLOTS || drop < SURE_DROP) return -1;
    return l->soc[last] * slots * (BATT_STEP_S / 60) / drop;
}

bool batt_charging(const batt_log_t *l) {
    if (!valid(l)) return false;
    for (int i = l->n - 1; i > 0 && i > l->n - 1 - SURE_SLOTS; i--) {
        if (l->soc[i] == BATT_GAP || l->soc[i - 1] == BATT_GAP || l->soc[i] < l->soc[i - 1]) return false;
        if (l->soc[i] > l->soc[i - 1]) return true;
    }
    return false;
}
