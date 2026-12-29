/* Bounded adaptive playout for the VIDAA adapter. The clock uses arrival
 * time, a nominal frame interval and a conservative late-arrival margin.
 * The upstream pacer remains available as a reference in its own tests.
 *
 * Auto measures pure arrival jitter against an independent nominal clock
 * (decoupled from playout rate slewing) and keeps a slowly decaying burst
 * envelope. TV logs show recurring 99-111 ms Wi-Fi delivery bursts, so Auto
 * stays above that envelope between bursts while gliding cleanly to 60 ms on
 * smooth links. Gaps longer than cap (1.8-2.0 s radio dropouts) restart the
 * clock without inflating the reserve. */
#pragma once
#include <stdbool.h>

typedef struct {
    double next, reserve, min_lead, nominal, max_jitter, adjustment, elapsed, delay;
    unsigned restarts, forced, hold_windows;
    bool started;
    double envelope, window_start;
    unsigned outages;
} VidaaPacer;

enum { VIDAA_PACER_FLOOR = 60, VIDAA_PACER_DECAY = 5 };

static inline double vidaa_pacer_schedule(VidaaPacer *p, double arrival,
                                           double period, unsigned cap, bool automatic) {
    const double margin = 30.0;
    if (!cap) return arrival;
    if (!p->started) {
        p->started = true;
        p->reserve = automatic && cap > 150 ? 150 : cap;
        p->next = arrival + p->reserve;
        p->window_start = p->nominal = arrival;
        p->min_lead = p->delay = p->reserve;
        p->max_jitter = 0;
        return p->next;
    }
    /* Allow 0.15% drift above nominal 60 Hz so 59.94 Hz (16.6833 ms) streams
     * do not accumulate fake arrival jitter while bursts still register. */
    p->nominal += period * 1.0015;
    double jitter = 0;
    if (arrival <= p->nominal || arrival - p->nominal > cap) p->nominal = arrival;
    else jitter = arrival - p->nominal;

    double next = p->next + period + p->adjustment;
    if (next < arrival) {
        double shortfall = arrival - next;
        ++p->restarts;
        if (automatic && shortfall > cap) {
            /* Unbufferable dropout: resume at the current reserve. */
            ++p->outages;
        } else if (automatic && p->reserve < cap) {
            double needed = p->reserve + shortfall + margin;
            p->reserve += margin;
            if (needed > p->reserve) p->reserve = needed;
            if (p->reserve > cap) p->reserve = cap;
            if (p->reserve > p->envelope) p->envelope = p->reserve;
        } else p->reserve = cap;
        /* Hold reserve briefly after a burst restart before shrinking again. */
        if (automatic) p->hold_windows = 3;
        p->adjustment = p->elapsed = p->max_jitter = 0;
        p->next = arrival + p->reserve;
        p->window_start = p->nominal = arrival;
        p->delay = p->min_lead = p->reserve;
        return p->next;
    } else if (next > arrival + cap) {
        /* Bound latency without collapsing a burst into identical timestamps.
         * Preserve a negative adjustment so an above-cap lead can drain back. */
        double step = p->adjustment < 0 ? period + p->adjustment : period;
        double earliest = p->next + step;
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
    if (!p->elapsed) {
        p->min_lead = lead;
        p->max_jitter = jitter;
    } else {
        if (lead < p->min_lead) p->min_lead = lead;
        if (jitter > p->max_jitter) p->max_jitter = jitter;
    }
    p->elapsed += period;
    /* A delayed burst is more expensive than a few milliseconds of
     * buffering. Grow quickly, shrink only after a stable 20s window. */
    if (p->elapsed >= 20000.0) {
        double actual = p->next - p->nominal;
        if (automatic) {
            double needed = p->max_jitter + margin;
            if (needed > p->envelope) p->envelope = needed;
            else if (!p->hold_windows) p->envelope -= VIDAA_PACER_DECAY;
            if (p->envelope > cap) p->envelope = cap;
            if (p->envelope < 0) p->envelope = 0;
        }
        double change = margin - p->min_lead;
        double minimum = automatic ? VIDAA_PACER_FLOOR : cap * 0.85;
        if (automatic && p->envelope > minimum) minimum = p->envelope;
        if (automatic && p->hold_windows) {
            --p->hold_windows;
            if (change < 0) change = 0;
        }
        /* 60000/1001 fps needs about 20 ms more than 60 fps per window.
         * Follow the burst-filtered source clock as well as closing the
         * reserve error. Clamping reserve alone cannot move the deadlines. */
        double drift = p->nominal - p->window_start - p->elapsed;
        p->window_start = p->nominal;
        double limit = p->elapsed * 0.0015;
        if (drift > limit) drift = limit;
        if (drift < -limit) drift = -limit;
        double target = actual + change;
        if (target < minimum) target = minimum;
        if (target > cap) target = cap;
        double max_slow = period * 0.02, max_fast = period * 0.005;
        double adjustment = (target - actual + drift) * period / p->elapsed;
        p->adjustment = adjustment < -max_fast ? -max_fast : adjustment > max_slow ? max_slow : adjustment;
        p->reserve = target;
        p->elapsed = 0;
    }
    return next;
}
