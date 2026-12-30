/* Aggregate counters only. Gap/age durations use microseconds. Event times
 * are low 32 bits of monotonic milliseconds, like the video pacer. */
#pragma once
#include <stdint.h>

enum {
    RX_ENABLED = 1, RX_ATTACHED = 2, RX_NANO = 4, RX_MICRO = 8, RX_OVERFLOW = 16
};

enum { RX_CLOCK_CAP = 8, RX_PAIR = 1, RX_ADJACENT = 2, RX_BURST = 4 };
typedef struct {
    uint32_t at, gap_us, flags, step, delta_us, packets, span_us;
} RxClockGap;

typedef struct {
    uint32_t flags, packets, stamped, invalid, truncated;
    uint32_t ingress_us, ingress50, ingress100, read_us, read50, read100;
    uint32_t oldest_us, queued20, drops, total_drops;
    uint32_t ingress_at, read_at, pair_valid, pair_gap_us, before_us, after_us;
    uint32_t video_packets, video_us, video_at, sound_packets, sound_us, sound_at;
    uint32_t video_read_us, video_read50, video_read100;
    uint32_t ingress_batch, ingress_pause_us, read_batch, read_pause_us;
    uint32_t assembled, assembly_us, assembly_at, matched, delivery_us, delivery_at;
    uint32_t headers, omitted, clock_count;
    RxClockGap clocks[RX_CLOCK_CAP];
} RxMetrics;
