/* Optional, in-memory diagnostics for a user-selected LAN receiver.
 * Run all calls on the UI thread, including ticks while connecting. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { LOG_OFF, LOG_CONNECTING, LOG_ACTIVE, LOG_FAILED } LanlogState;

bool lanlog_begin(const char *ip, uint32_t now);
/* Includes NUL. Keep the receiver's 2336-byte limit including the sequence
 * and time prefix. Only LAN reports carry the 16 numeric rows of T10. */
enum { LAN_REPORT_SIZE = 2304 };
void lanlog_send(const char *report, uint32_t now);
void lanlog_tick(uint32_t now);
void lanlog_stop(void);
LanlogState lanlog_state(void);
