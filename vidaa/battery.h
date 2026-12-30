/* Portable warning policy from Hotaru #41 (a93e8c6b8c41f4cbc69c813454468e0e69349484),
 * src/ui/batt_notice.{c,h}. Keep VIDAA's 15% first warning and 5 s overlay. */
#pragma once
#include "pad.h"

enum { BATT_LOW = 15, BATT_CRIT = 10, BATT_MARGIN = 5, BATT_WARN_REPEAT_MS = 120000, BATT_SHOW_MS = 5000 };

typedef struct {
    int step;
    uint32_t warned_at;
    uint32_t serial; /* The slot can change hands without an empty frame. */
} batt_warn_t;

static inline int step_of(int pct) { return pct <= BATT_CRIT ? BATT_CRIT : pct <= BATT_LOW ? BATT_LOW : 0; }

static inline int batt_warn_check(batt_warn_t *st, int pct, uint32_t now_ms) {
    int step = step_of(pct);
    if (st->step && pct >= st->step + BATT_MARGIN) {
        st->step = step && step > st->step ? step : 0;
        if (!st->step) return 0;
    }
    if (!step) return 0;
    if (!st->step || step < st->step) {
        st->step = step;
        st->warned_at = now_ms;
        return step;
    }
    if (step == BATT_CRIT && now_ms - st->warned_at >= BATT_WARN_REPEAT_MS) {
        st->warned_at = now_ms;
        return BATT_CRIT;
    }
    return 0;
}

static inline bool battery_low(PadBattery b) {
    return b.serial && !b.charging && b.percent >= 0 && b.percent <= BATT_LOW;
}
