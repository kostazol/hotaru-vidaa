/* Optional, in-memory diagnostics for a user-selected LAN receiver.
 * Run all calls on the UI thread, including ticks while connecting. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { LOG_OFF, LOG_CONNECTING, LOG_ACTIVE, LOG_FAILED } LanlogState;

bool lanlog_begin(const char *ip, uint32_t now);
/* T11 rows including NUL. The sender alone adds the optional trace. */
enum { LAN_REPORT_SIZE = 3584 };
void lanlog_capture(bool enable);
void lanlog_capture_end(uint32_t now);
/* Only this numeric callback is also called by media and network workers. */
void lanlog_video(uint32_t ms, unsigned kind, uint16_t frame, uint32_t detail);
void lanlog_send(const char *report, uint32_t now);
void lanlog_tick(uint32_t now);
void lanlog_stop(void);
LanlogState lanlog_state(void);
