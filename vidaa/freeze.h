/* A bounded, per-attempt flight recorder. All times are modulo 2^32 ms.
 * The UI drains only the committed prefix. A second stall can reuse events
 * already sent for the first one without duplicating them in the log. */
#pragma once
#include "recovery.h"
#include <stdbool.h>
#include <string.h>

enum { FREEZE_MS = 50, CONTEXT_MS = 1000, TRACE_CAP = 767 };
typedef struct {
    uint32_t ms, detail;
    uint16_t kind, frame;
} TraceEvent;
typedef struct {
    TraceEvent entries[TRACE_CAP];
    unsigned head, count, ready;
    uint32_t clipped, last_submit, tail;
    bool started, stalled, recording;
} FreezeTrace;

static void trace_pop(FreezeTrace *t, unsigned n) {
    t->head = (t->head + n) % TRACE_CAP;
    t->count -= n;
    t->ready = n < t->ready ? t->ready - n : 0;
}

static void trace_commit(FreezeTrace *t, TraceEvent e, bool trigger) {
    /* Keep a whole second preceding the last good submission, even when
     * detecting the gap late. Workers may arrive slightly out of order. */
    uint32_t anchor = t->started ? t->last_submit : e.ms;
    while (!t->ready && t->count &&
           (int32_t)(anchor - t->entries[t->head].ms) > CONTEXT_MS)
        trace_pop(t, 1);
    if (t->count == TRACE_CAP) {
        trace_pop(t, 1);
        ++t->clipped;
    }
    t->entries[(t->head + t->count++) % TRACE_CAP] = e;
    if (trigger) {
        if (!t->recording || (int32_t)(e.ms + CONTEXT_MS - t->tail) > 0)
            t->tail = e.ms + CONTEXT_MS;
        t->recording = true;
    }
    if (t->recording && !t->stalled && (int32_t)(e.ms - t->tail) > 0)
        t->recording = false;
    if (t->recording) t->ready = t->count;
}

static void trace_watch(FreezeTrace *t, uint32_t now) {
    if (!t->started || t->stalled || (int32_t)(now - t->last_submit) < FREEZE_MS) return;
    t->stalled = true;
    trace_commit(t, (TraceEvent){now, now - t->last_submit, TRACE_STALL, 0}, true);
}

static void trace_record(FreezeTrace *t, TraceEvent e) {
    if (e.kind == TRACE_SUBMIT) {
        uint32_t gap = e.ms - t->last_submit;
        if (t->started && gap >= FREEZE_MS)
            trace_commit(t, (TraceEvent){e.ms, gap, TRACE_GAP, e.frame}, true);
        if (t->stalled) {
            t->stalled = false;
            t->tail = e.ms + CONTEXT_MS;
        }
        t->started = true;
        t->last_submit = e.ms;
    }
    bool trigger = e.kind == TRACE_FEC || e.kind == TRACE_IDR_QUEUED ||
        e.kind == TRACE_IDR_FAILED || e.kind == TRACE_OVERFLOW ||
        e.kind == TRACE_DECODE_ERROR || e.kind == TRACE_QUEUE_FULL;
    trace_commit(t, e, trigger);
}

static unsigned trace_take(FreezeTrace *t, TraceEvent out[TRACE_CAP + 1]) {
    if (!t->ready) return 0;
    unsigned n = 0;
    if (t->clipped) {
        out[n++] = (TraceEvent){t->entries[t->head].ms, t->clipped, TRACE_CLIPPED, 0};
        t->clipped = 0;
    }
    unsigned first = TRACE_CAP - t->head;
    if (first > t->ready) first = t->ready;
    memcpy(out+n, t->entries+t->head, first * sizeof *out);
    memcpy(out+n+first, t->entries, (t->ready-first) * sizeof *out);
    n += t->ready;
    trace_pop(t, t->ready);
    return n;
}
