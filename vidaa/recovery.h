/* One-way numeric diagnostics. No packet bytes or user identifiers. */
#pragma once
#include <stdint.h>

/* Keep 5..13 in sync with patches/core/03-recovery.patch. */
enum {
    TRACE_UDP = 1, TRACE_ASSEMBLED, TRACE_DELIVERED, TRACE_SUBMIT,
    TRACE_LOST, TRACE_FEC, TRACE_IDR_QUEUED, TRACE_IDR_FAILED, TRACE_IDR_RETRY,
    TRACE_DEPENDENCY, TRACE_RESUMED, TRACE_OVERFLOW, TRACE_REPAIRED,
    TRACE_DECODE_ERROR, TRACE_STALL, TRACE_GAP, TRACE_QUEUE_FULL, TRACE_LOCAL_IDR,
    TRACE_CLIPPED, TRACE_END
};
typedef void (*VideoTrace)(uint32_t ms, unsigned kind, uint16_t frame, uint32_t detail);

typedef struct {
    uint32_t rejected_packets, dependency_rejections, assembly_rejections;
    uint32_t stale, invalid, duplicate, decoder_rejections;
} RecoveryStats;
