/* vidaa/lookup.h - optional public PSN profile search from the UI thread. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { LOOKUP_WAIT, LOOKUP_OK, LOOKUP_MISSING, LOOKUP_ERROR } LookupResult;

bool lookup_valid(const char *name);
bool lookup_begin(const char *name);
/* Writes the little-endian account only on LOOKUP_OK. A terminal result closes the request. */
LookupResult lookup_poll(uint8_t account[8]);
void lookup_cancel(void);
