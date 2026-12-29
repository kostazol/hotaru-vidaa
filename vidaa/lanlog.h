/* Optional, in-memory diagnostics for a user-selected LAN receiver.
 * Run all calls on the UI thread, including ticks while connecting. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { LOG_OFF, LOG_CONNECTING, LOG_ACTIVE, LOG_FAILED } LanlogState;

bool lanlog_begin(const char *ip, uint32_t now);
/* Includes NUL. Keep the receiver's 1632-byte limit including the sequence
 * and time prefix. Only LAN reports carry the 13 numeric rows of T7. */
enum { LAN_REPORT_SIZE = 1600 };
void lanlog_send(const char *report, uint32_t now);
void lanlog_tick(uint32_t now);
void lanlog_stop(void);
LanlogState lanlog_state(void);
