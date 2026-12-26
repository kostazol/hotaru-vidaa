/* VIDAA session boundary. Only remote.c translates libchiaki events to these results. */
#pragma once
#include "pad.h"

typedef struct {
    char ip[16];
    uint8_t account[8], registration[16], key[16], mac[6];
} Pair;

typedef enum {
    WAIT, READY, STANDBY, IO_ERROR, PAIRED, DENIED, LIVE, DISCONNECTED, LOGIN_PIN, VIDEO_FAIL,
    BAD_LOGIN_PIN, REQUEST_FAILED
} Result;

bool search_begin(const char *ip);
Result search_poll(char out[16]);
/* Number of individual SRCH datagrams accepted by the local socket during auto-discovery. */
unsigned search_direct_count(void);
bool search_matches(const uint8_t mac[6]);
void search_end(void);

bool remote_init(void);
bool remote_link(const Pair *target, uint32_t pin);
bool remote_wake(const Pair *pair);
Result remote_connect(const Pair *pair);
Result remote_poll(Pair *target);
void remote_login(const char *pin);
void remote_pad(const VidaaPad *state);
void remote_stop(void);
