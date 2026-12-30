/* One clock per audio worker. Opus packets can arrive in bursts or carry a
 * missing block alongside its successor. Preserve the decoded sample cadence. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t rate, frames, next, fraction;
    unsigned delay, limit;
    bool started;
} AudioClock;

static inline uint32_t audio_due(AudioClock *clock, uint32_t arrival, uint32_t now,
                                 unsigned delay, unsigned limit, int buffered) {
    if (buffered < 0 || !limit || !clock->rate || !clock->frames) {
        clock->started = false;
        return now;
    }
    bool running = clock->started && clock->limit == limit && buffered > 0;
    uint32_t due = clock->next;
    /* A real empty PCM buffer after a missed deadline needs a fresh anchor.
     * A late batch while ALSA is still playing must NOT pay the delay again. */
    if (!clock->started || clock->limit > limit ||
        (!buffered && (int32_t)(now - due) > 1)) {
        due = arrival + delay;
        clock->fraction = 0;
        clock->started = true;
        clock->delay = delay;
    } else {
        /* Follow the video pacer gradually. Clamp long-term clock drift and
         * avoid accumulating extra latency on duplicate or early packets. */
        if (clock->delay < delay) { ++clock->delay; ++due; }
        if (clock->delay > delay) { --clock->delay; --due; }
        if ((int32_t)(due - arrival) > (int32_t)limit) due = arrival + limit;
    }
    clock->limit = limit;
    if ((int32_t)(due - now) < 0) due = now;
    uint64_t step = (uint64_t)clock->frames * 1000 + clock->fraction;
    clock->next = due + (uint32_t)(step / clock->rate);
    clock->fraction = (uint32_t)(step % clock->rate);
    int32_t wait = (int32_t)(due - now) - buffered;
    if (wait <= 0) return now;
    /* After an arrival gap, never deliberately drain the last block just
     * to regain the target delay. Transfer up to two blocks into ALSA early.
     * The deadline stays on the sample clock, so the lead cannot accumulate.
     * Leave first fill, manual retargets and large discontinuities alone. */
    if (running) {
        int32_t guard = (int32_t)((uint64_t)clock->frames * 2000 / clock->rate);
        if (guard > 20) guard = 20;
        int32_t safe_wait = buffered > guard ? buffered - guard : 0;
        if (wait > safe_wait && wait <= guard) wait = safe_wait;
    }
    return now + (uint32_t)wait;
}
