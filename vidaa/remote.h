/* VIDAA session boundary. Only remote.c translates libchiaki events to these results. */
#pragma once
#include "pad.h"
#include "quality.h"

typedef struct {
    char ip[16];
    uint8_t account[8], registration[16], key[16], mac[6];
} Pair;

typedef enum {
    WAIT, READY, STANDBY, IO_ERROR, PAIRED, DENIED, LIVE, DISCONNECTED, LOGIN_PIN, VIDEO_FAIL,
    BAD_LOGIN_PIN, REQUEST_FAILED
} Result;

enum { VIDEO_UNKNOWN, VIDEO_AVC, VIDEO_HEVC, VIDEO_MAIN10 };
static inline const char *video_stream_name(unsigned stream) {
    static const char *const names[] = {"Wait", "AVC", "HEVC", "Main10"};
    return stream <= VIDEO_MAIN10 ? names[stream] : "Wait";
}

typedef struct {
    bool attempted, software, busy;
    uint32_t samples, errors, audio;
    unsigned height, fps, mbps, delay;
    unsigned codec, stream;
    uint32_t kib, fec_failures, idr_pending;
    uint32_t received, lost, repaired, queue_drops, queue_peak, gap_ms, push_ms, shown, paced_restarts;
    int quit;
    char hardware[27], failure[20];
} VideoStatus;

bool search_begin(const char *ip);
Result search_poll(char out[16]);
/* Number of individual SRCH datagrams accepted by the local socket during auto-discovery. */
unsigned search_direct_count(void);
bool search_matches(const uint8_t mac[6]);
void search_end(void);

bool remote_init(void);
bool remote_link(const Pair *target, uint32_t pin);
bool remote_wake(const Pair *pair);
Result remote_connect(const Pair *pair, VideoQuality quality);
/* UI-thread snapshot. The last session's diagnostics survive remote_stop. */
VideoStatus remote_video_status(void);
Result remote_poll(Pair *target);
void remote_login(const char *pin);
void remote_pad(const VidaaPad *state);
void remote_stop(void);
