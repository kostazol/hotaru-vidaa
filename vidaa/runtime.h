/* Timing and LAN address policy shared by the UI and the protocol backend. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

uint32_t vidaa_time(void);
bool vidaa_private(const char *ip);
