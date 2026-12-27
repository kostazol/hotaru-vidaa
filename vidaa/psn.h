/* vidaa/psn.h - single-use PSN sign-in to obtain the local pairing ID. */
#pragma once
#include "lookup.h"

bool psn_url(char out[768]);
bool psn_valid(const char *code);
bool psn_begin(const char *code);
LookupResult psn_poll(uint8_t account[8]);
void psn_cancel(void);
