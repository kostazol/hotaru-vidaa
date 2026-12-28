/* Timing and LAN address policy shared by the UI and the protocol backend. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

uint32_t vidaa_time(void);
bool vidaa_private(const char *ip);
/* One lifecycle observation from a prior opted-in diagnostic session. */
typedef enum { CHECKPOINT_NONE, CHECKPOINT_FOCUS, CHECKPOINT_FOREGROUND, CHECKPOINT_SUSPEND, CHECKPOINT_EXIT } DiagnosticCheckpoint;
void vidaa_diag_mark(DiagnosticCheckpoint event);
DiagnosticCheckpoint vidaa_diag_take(void);
