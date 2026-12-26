/* Timing and LAN address policy shared by the UI and the protocol backend. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

uint32_t lp_time(void);
bool lp_private(const char *ip);
