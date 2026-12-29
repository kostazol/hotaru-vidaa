/* Optional, in-memory diagnostics for a user-selected LAN receiver.
 * Run all calls on the UI thread, including ticks while connecting. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { LOG_OFF, LOG_CONNECTING, LOG_ACTIVE, LOG_FAILED } LanlogState;

bool lanlog_begin(const char *ip, uint32_t now);
enum { LAN_REPORT_SIZE = 1600 };
/* The 12-line QR report followed by the numeric diagnostic snapshot. */
void lanlog_send(const char *report, uint32_t now);
void lanlog_tick(uint32_t now);
void lanlog_stop(void);
LanlogState lanlog_state(void);
