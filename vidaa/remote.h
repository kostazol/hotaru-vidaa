/* VIDAA session boundary. Only remote.c translates libchiaki events to these results. */
#pragma once
#include "pad.h"
#include "quality.h"
#include "annexb.h"
#include "media.h"

typedef struct {
    char ip[16];
    uint8_t account[8], registration[16], key[16], mac[6];
} Pair;

typedef enum {
    WAIT, READY, STANDBY, IO_ERROR, PAIRED, DENIED, LIVE, DISCONNECTED, LOGIN_PIN, VIDEO_FAIL,
    BAD_LOGIN_PIN, REQUEST_FAILED, RP_IN_USE, RP_REFUSED, RP_VERSION, RP_TIMEOUT, OUTPUT_BUSY
} Result;

enum { VIDEO_UNKNOWN, VIDEO_AVC, VIDEO_HEVC, VIDEO_MAIN10 };
static inline const char *video_stream_name(unsigned stream) {
    static const char *const names[] = {"Wait", "AVC", "HEVC", "Main10"};
    return stream <= VIDEO_MAIN10 ? names[stream] : "Wait";
}

/* The latest completed window. Reads of VideoStatus never consume or reset it. */
typedef struct {
    uint32_t ms, frames, kib, lost, fec, restarts, drops, gap_ms, queue_ms, push_ms;
    uint32_t queue_drops, audio_drops, fps10, kbps, gap50, gap100, number;
    uint32_t packets, packet_gap_ms, packet_gap50, packet_gap100;
    uint32_t submitted, output_gap_ms, output_gap50, late_frames, late_ms, pacing_clamps;
    bool drops_known;
} VideoWindow;

typedef struct {
    bool attempted, software, busy, automatic;
    uint32_t samples, errors, audio;
    unsigned height, fps, mbps, delay;
    unsigned codec, stream;
    uint32_t kib, fec_failures, idr_pending;
    uint32_t received, lost, repaired, queue_drops, queue_peak, gap_ms, push_ms, shown, paced_restarts;
    /* SO_RCVBUF values in bytes as reported by the kernel, zero if unavailable. */
    unsigned rcvbuf_before, rcvbuf_target, rcvbuf_after;
    bool rcvbuf_set, drops_known;
    uint32_t socket_drops, queue_ms, delay_ms, audio_drops, audio_peak, audio_skips, audio_errors, idr_requests;
    VideoWindow window;
    MediaStats media;
    AnnexBInfo info;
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
/* UI thread, zero until the first window has closed in this attempt. */
uint32_t remote_window_number(void);
Result remote_poll(Pair *target);
bool remote_display_blocked(void);
void remote_login(const char *pin);
void remote_pad(const VidaaPad *state);
bool remote_rumble(uint8_t *left, uint8_t *right);
bool remote_rest(void);
void remote_set_delay(unsigned ms);
void remote_stop(void);
bool remote_closing(void);
/* True once when a deferred stop finishes and the final snapshot is ready. */
bool remote_cleanup(void);
