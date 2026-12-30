/* VIDAA session boundary. Only remote.c translates Core events to these results. */
#pragma once
#include "pad.h"
#include "quality.h"
#include "annexb.h"
#include "media.h"
#include "rx_metrics.h"
#include "recovery.h"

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
    RxMetrics rx;
    uint32_t end_ms, frame_at, sound_blocks, sound_gap_ms, sound_at, submit_at, poll_ms;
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
    RecoveryStats recovery;
    MediaStats media;
    struct {
        unsigned joined, pin, missing, refused;
        unsigned inputs[VIDAA_MAX_PADS];
    } seats;
    AnnexBInfo info;
    struct {
        bool available, rtt_present, rx_present, vm_present, socket_present;
        uint32_t assembled_video, fec_repaired, dropped_posts, reorder_skipped, reorder_dropped;
        uint32_t loop_errors, audio_failures, controller_pending;
        uint32_t rtt_us, rtt_var_us, rtt_recent_max_us;
        uint32_t rx_jitter_us, rx_received, rx_lost;
        uint32_t vm_throughput_bps, vm_send_interval_us, vm_recv_interval_us, vm_transfer_time_us;
        uint32_t socket_buffer, late_reads, longest_read_gap_us;
    } core;
    int quit;
    char hardware[27], failure[20];
} VideoStatus;

bool search_begin(const char *ip);
void search_set_ps4(bool ps4);
void search_set_dual(bool dual);
bool search_last_ps4(void);
Result search_poll(char out[16]);
/* Number of individual SRCH datagrams accepted by the local socket during auto-discovery. */
unsigned search_direct_count(void);
bool search_matches(const uint8_t mac[6]);
void search_end(void);

typedef enum {
    ROUTE_LAN_ONLY = 0,
    ROUTE_AUTO = 1,
    ROUTE_INTERNET = 2
} RouteMode;

bool remote_init(void);
bool remote_storage_dir(const char *dir, const Pair *legacy_pair);
void remote_set_ps4(bool ps4);
void remote_set_route(RouteMode mode);
RouteMode remote_route(void);
bool remote_wan_ready(const Pair *pair);
bool remote_link(const Pair *target, uint32_t pin);
bool remote_wake(const Pair *pair);
Result remote_connect(const Pair *pair, VideoQuality quality);
Result remote_connect_wan(const Pair *pair, VideoQuality quality);
/* Control-only session for putting a ready console into rest mode without opening MI/ALSA. */
Result remote_rest_console(const Pair *pair);
/* UI-thread snapshot. The last session's diagnostics survive remote_stop. */
VideoStatus remote_video_status(void);
/* UI thread, zero until the first window has closed in this attempt. */
uint32_t remote_window_number(void);
Result remote_poll(Pair *target);
bool remote_display_blocked(void);
/* UI thread, after a software picture reached the DirectFB front buffer. */
void remote_software_presented(void);
void remote_login(const char *pin);
/* NULL pauses gameplay input on every seat, including before releasing evdev. */
void remote_pad(const VidaaPad *state, bool touch_off);
bool remote_rumble(uint8_t *left, uint8_t *right);
bool remote_seat_rumble(unsigned seat, uint8_t *left, uint8_t *right);
void remote_set_rumble(bool enabled);
unsigned remote_seat_count(void);
bool remote_seat_needs_account(void);
bool remote_select_second(const uint8_t *account);
bool remote_go_home(void);
void remote_wait_for_extra_input(void);
unsigned remote_seat_passcode_needed(bool *rejected);
void remote_seat_login(unsigned seat, const char *pin);
void remote_seat_cancel(unsigned seat);
int remote_nat_type(void);
bool remote_save_home_user(const uint8_t account[8], const char *name);
bool remote_sign_out_all(void);
bool remote_has_psn_session(void);
bool remote_update_console_address(const Pair *pair, bool ps4);
size_t remote_user_count(void);
bool remote_psn_qr_start(void);
int remote_psn_qr_poll(char url[768], char user_code[16], uint8_t account[8]);
void remote_psn_qr_cancel(void);
bool remote_rest(void);
void remote_set_delay(unsigned ms);
void remote_stop(void);
bool remote_closing(void);
/* True once when a deferred stop finishes and the final snapshot is ready. */
bool remote_cleanup(void);
