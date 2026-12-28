/* Bounded adaptive playout for the VIDAA adapter. The clock uses arrival
 * time, a nominal frame interval and a conservative late-arrival margin.
 * The upstream pacer remains available as a reference in its own tests. */
#pragma once
#include <stdbool.h>

typedef struct {
    double next, reserve, min_lead, adjustment, elapsed, delay;
    unsigned restarts, forced;
    bool started;
} VidaaPacer;

static inline double vidaa_pacer_schedule(VidaaPacer *p, double arrival,
                                           double period, unsigned cap, bool automatic) {
    const double margin = 30.0;
    if (!cap) return arrival;
    if (!p->started) {
        p->started = true;
        p->reserve = automatic && cap > 150 ? 150 : cap;
        p->next = arrival + p->reserve;
        p->min_lead = p->reserve;
        p->delay = p->reserve;
        return p->next;
    }
    double next = p->next + period + p->adjustment;
    if (next < arrival) {
        ++p->restarts;
        if (automatic && p->reserve < cap) {
            p->reserve += margin;
            if (p->reserve > cap) p->reserve = cap;
        } else p->reserve = cap;
        p->adjustment = p->elapsed = 0;
        next = arrival + p->reserve;
        p->min_lead = p->reserve;
    } else if (next > arrival + cap) {
        /* Bound latency without collapsing a burst into identical timestamps.
         * A frame may exceed the cap by at most one nominal interval. */
        double earliest = p->next + period;
        double limited = arrival + cap;
        if (limited < earliest) limited = earliest;
        if (limited > arrival + cap + period) {
            limited = arrival + cap + period;
            ++p->forced;
        }
        next = limited;
    }
    p->next = next;
    double lead = next - arrival;
    p->delay += (lead - p->delay) * 0.05;
    if (!p->elapsed || lead < p->min_lead) p->min_lead = lead;
    p->elapsed += period;
    /* A delayed burst is more expensive than a few milliseconds of
     * buffering. Grow quickly, shrink only after a stable 20s window. */
    if (p->elapsed >= 20000.0) {
        double change = margin - p->min_lead;
        double minimum = automatic ? 60.0 : cap * 0.85;
        if (change < 0 && p->reserve + change < minimum) change = minimum - p->reserve;
        double max_slow = period * 0.02, max_fast = period * 0.005;
        double adjustment = change * period / p->elapsed;
        p->adjustment = adjustment < -max_fast ? -max_fast : adjustment > max_slow ? max_slow : adjustment;
        p->reserve += p->adjustment * p->elapsed / period;
        if (p->reserve > cap) p->reserve = cap;
        if (p->reserve < minimum) p->reserve = minimum;
        p->elapsed = 0;
    }
    return next;
}
