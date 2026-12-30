/* Schedule VIDAA pictures on a local clock. The upstream pacer remains
 * available as a reference in its own tests. All times are milliseconds. */
#pragma once
#include <stdbool.h>

enum { VIDAA_AUTO_HISTORY = 5 }; /* plus the current 20 s window */

typedef struct {
    double next, reserve, delay, adjustment;
    double elapsed, earliest, latest, reference, drift;
    double envelope, peak, observation, last_rx, batch_step;
    double prior_peaks[VIDAA_AUTO_HISTORY];
    unsigned restarts, forced, outages;
    bool started;
} VidaaPacer;

enum {
    VIDAA_PACER_FLOOR = 60, VIDAA_PACER_DECAY = 5,
    VIDAA_AUTO_INITIAL = 150, VIDAA_AUTO_EXTRA_MARGIN = 10, VIDAA_AUTO_MAX_DECAY = 30,
    VIDAA_TRACK_MS = 500, VIDAA_OBSERVE_MS = 20000
};

/* Raising the limit while playing changes the target, not the next deadline.
 * The video worker owns the clock and the audio worker follows actual lead. */
static inline void vidaa_pacer_retarget(VidaaPacer *p, unsigned cap, bool automatic) {
    if (p->envelope > cap) p->envelope = cap;
    p->reserve = automatic && cap > VIDAA_AUTO_INITIAL ? VIDAA_AUTO_INITIAL : cap;
    if (p->envelope > p->reserve) p->reserve = p->envelope;
    p->observation = p->peak = 0;
    for (unsigned i = 0; i < VIDAA_AUTO_HISTORY; ++i) p->prior_peaks[i] = cap;
}

/* Measure arrival phase against the source cadence, never against our own
 * variable playout rate. An early frame in a batch can be very late, but
 * the last one usually gives a good estimate of the source clock. */
static inline void vidaa_pacer_track(VidaaPacer *p, double arrival, double period,
                                      unsigned cap, bool automatic) {
    double phase = arrival - (p->elapsed + period);
    if (!p->elapsed || phase < p->earliest) p->earliest = phase;
    if (!p->elapsed || phase > p->latest) p->latest = phase;
    p->elapsed += period;
    if (p->elapsed + 0.01 < VIDAA_TRACK_MS) return;

    /* Learn bursts immediately, but only shrink the margin on quiet links.
     * Keep the initial reserve through the first observation interval. */
    double needed = p->latest - p->earliest + 30.0;
    if (needed > cap) needed = cap;
    if (needed > p->peak) p->peak = needed;
    if (needed > p->envelope) p->envelope = needed;
    if (p->envelope > p->reserve) p->reserve = p->envelope;
    p->observation += p->elapsed;
    if (p->observation + 0.01 >= VIDAA_OBSERVE_MS) {
        /* Look back over two full minutes before treating a spike as
         * isolated. A single quiet window is common between recurring
         * holds. Old peaks may slow decay, but never raise the reserve.
         * The phase controller below still limits catch-up to 0.5%. */
        double decay = VIDAA_PACER_DECAY;
        if (automatic) {
            double recent = p->peak;
            for (unsigned i = VIDAA_AUTO_HISTORY; i > 0; --i) {
                if (p->prior_peaks[i - 1] > recent) recent = p->prior_peaks[i - 1];
                if (i > 1) p->prior_peaks[i - 1] = p->prior_peaks[i - 2];
            }
            p->prior_peaks[0] = p->peak;
            double excess = p->envelope - recent - VIDAA_AUTO_EXTRA_MARGIN;
            if (recent <= VIDAA_AUTO_INITIAL && excess > decay)
                decay = excess < VIDAA_AUTO_MAX_DECAY ? excess : VIDAA_AUTO_MAX_DECAY;
        }
        p->envelope -= decay;
        if (p->envelope < p->peak) p->envelope = p->peak;
        double floor_ms = automatic ? VIDAA_PACER_FLOOR : cap * 0.85;
        p->reserve = p->envelope > floor_ms ? p->envelope : floor_ms;
        if (p->reserve > cap) p->reserve = cap;
        p->peak = p->observation = 0;
    }

    /* Correct phase twice a second. Filter the change in successive low
     * watermarks to follow a 59.94 Hz source requested at 60 Hz. Neither
     * a single late frame nor a change of target may step the clock. */
    double delta = p->earliest - p->reference;
    double limit = p->elapsed * 0.005;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    p->drift += (delta - p->drift) * 0.25;
    p->reference = p->earliest + p->elapsed;
    double actual = p->next - p->reference;
    double correction = (p->reserve - actual + p->drift) / p->elapsed;
    if (correction > 0.02) correction = 0.02;
    if (correction < -0.005) correction = -0.005;
    p->adjustment = correction * period;
    p->elapsed = 0;
}

static inline double vidaa_pacer_schedule(VidaaPacer *p, double arrival,
                                           double period, unsigned cap, bool automatic) {
    if (!cap) return arrival;
    if (!p->started) {
        p->started = true;
        p->reference = p->last_rx = arrival;
        vidaa_pacer_retarget(p, cap, automatic);
        p->delay = p->reserve;
        p->next = arrival + p->reserve;
        return p->next;
    }
    double step = period + p->adjustment;
    if (arrival - p->last_rx >= period * 0.75) {
        p->batch_step = 0;
        if (p->next == p->last_rx && arrival - p->last_rx <= period * 1.5) {
            /* A miss followed by normal intervals instead of a catch-up
             * batch means the source timeline moved. Drop stale A/V lead
             * and rebuild reserve without waiting for the next window.
             * A second long hold still belongs to the original backlog. */
            p->reference = arrival - period;
            p->elapsed = p->delay = p->drift = 0;
            p->adjustment = period * 0.02;
            step = period + p->adjustment;
        }
    } else if (p->batch_step > 0) {
        step = p->batch_step;
    }
    p->last_rx = arrival;
    double next = p->next + step;
    if (next < arrival) {
        /* The missing time has already elapsed. Submit the first available
         * picture now, then rebuild lead gradually instead of charging the
         * full reserve a second time. Count the miss even on soft recovery. */
        ++p->restarts;
        if (arrival - next >= VIDAA_TRACK_MS) {
            /* An entire tracking interval is missing. Re-prime once like a
             * fresh stream so the next normal batch does not stall again. */
            ++p->outages;
            p->reference = arrival;
            p->elapsed = p->drift = p->adjustment = 0;
            p->delay = p->reserve;
            p->next = arrival + p->reserve;
            return p->next;
        }
        /* Spread a catch-up batch over the available lead. Waiting the
         * full period on each picture would pin its tail to one deadline. */
        double depth = arrival - (p->reference + p->elapsed + period);
        if (depth > cap) p->batch_step = period * cap / depth;
        next = arrival;
    } else if (next > arrival + cap + period) {
        /* Hard latency bound for a batch larger than the selected buffer. */
        next = arrival + cap + period;
        ++p->forced;
    }
    p->next = next;
    p->delay += (next - arrival - p->delay) * 0.05;
    vidaa_pacer_track(p, arrival, period, cap, automatic);
    return next;
}
