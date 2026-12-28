/* vidaa/remote.c - libchiaki LAN backend. No PSN tokens, external requests or simulated connections. */
#include "remote.h"
#include "runtime.h"
#include "media.h"
#include "software.h"
#include "hotaru_queue.h"
#include "../src/media/pacer.h"
#include <chiaki/session.h>
#include <chiaki/opusdecoder.h>
#include <chiaki/regist.h>
#include <chiaki/discovery.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include <chiaki/orientation.h>
#include "../src/input/haptic.h"
#include "session_events.h"
#include "stream_socket.h"
#include "audio_clock.h"
#include "vidaa_pacer.h"

static ChiakiLog g_log;
static ChiakiRegist g_reg;
static ChiakiSession g_session;
static ChiakiOpusDecoder g_decoder;
static ChiakiAudioSink g_sink;
static VidaaMediaQueue *g_queue;
static bool g_registering, g_active, g_live, g_wait_pin, g_stereo, g_releasing;
/* The UI owns all transitions. During shutdown it only reads this snapshot,
 * never any of the resources being joined or released by the worker. */
static struct {
    pthread_t thread;
    atomic_bool done;
    bool started, registration;
    VideoStatus snapshot;
} g_close;
static void *g_media_token;
static uint32_t g_connect_at;
static Pair g_new;
static bool g_retry_software;
static VideoQuality g_requested_quality;
static atomic_bool g_stopping, g_mismatch, g_blocked, g_auto_delay;
static atomic_uint g_last_video, g_delay, g_av_delay;

/* Protect only small value copies. No I/O, waiting for workers or library
 * calls under this lock. The session owner samples the kernel once a second. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static VideoStatus g_video, g_previous;
static StreamSocket g_socket;
static VideoWindow g_peaks;
static uint32_t g_window_start, g_partial_kib, g_last_rx;
static bool g_had_rx;
static uint32_t g_last_packet, g_last_submit;
static bool g_had_packet, g_had_submit;

static void record_max(unsigned *peak, unsigned value) {
    if (value > *peak) *peak = value;
}

static void record_time(unsigned *peak, unsigned *interval, unsigned ms) {
    record_max(peak, ms);
    record_max(interval, ms);
}
/* The observation is before frame assembly; no packet content is retained. */
static void observe_packet(void *token, bool video) {
    if (!video || token != attempt_token() || atomic_load(&g_stopping)) return;
    uint32_t now = vidaa_time();
    pthread_mutex_lock(&g_lock);
    ++g_peaks.packets;
    if (g_had_packet) {
        uint32_t gap = now - g_last_packet;
        record_max(&g_peaks.packet_gap_ms, gap);
        g_peaks.packet_gap50 += gap >= 50;
        g_peaks.packet_gap100 += gap >= 100;
    }
    g_last_packet = now;
    g_had_packet = true;
    pthread_mutex_unlock(&g_lock);
}

static void output_stats(VideoStatus *status) {
    status->media = media_stats();
    status->shown = status->software ? 0 : media_shown();
    status->delay_ms = atomic_load(&g_av_delay);
}

static void queue_stats(VideoStatus *status) {
    hotaru_queue_stats(g_queue, &status->queue_drops, &status->queue_peak);
    hotaru_queue_audio_stats(g_queue, &status->audio_drops, &status->audio_peak);
}

VideoStatus remote_video_status(void) {
    if (g_releasing) return g_close.snapshot;
    pthread_mutex_lock(&g_lock);
    VideoStatus status = g_video;
    pthread_mutex_unlock(&g_lock);
    if (g_active) {
        queue_stats(&status);
        output_stats(&status);
    }
    return status;
}

uint32_t remote_window_number(void) {
    /* Only close_window on this thread writes this member during playback. */
    return g_releasing ? g_close.snapshot.window.number : g_video.window.number;
}

static void close_window(uint32_t now, bool initial) {
    uint32_t elapsed = now - g_window_start;
    if (!initial && elapsed < 1000) return;
    /* CONNECTED published g_socket before LIVE. No worker reads procfs. */
    uint32_t drops = 0;
    pthread_mutex_lock(&g_lock);
    StreamSocket stream = g_socket;
    pthread_mutex_unlock(&g_lock);
    bool known = socket_drops(&stream, &drops);
    VideoStatus current = {0};
    queue_stats(&current);
    pthread_mutex_lock(&g_lock);
    g_video.drops_known = known;
    if (known) g_video.socket_drops = drops;
    g_video.queue_drops = current.queue_drops;
    g_video.audio_drops = current.audio_drops;
    if (!initial) {
        VideoWindow w = g_peaks;
        w.number = g_video.window.number + 1;
        w.ms = elapsed;
        w.frames = g_video.received - g_previous.received;
        w.kib = g_video.kib - g_previous.kib;
        w.fps10 = (uint32_t)(((uint64_t)w.frames * 10000 + elapsed / 2) / elapsed);
        w.kbps = (uint32_t)(((uint64_t)w.kib * 8192 + elapsed / 2) / elapsed);
        w.lost = g_video.lost - g_previous.lost;
        w.fec = g_video.fec_failures - g_previous.fec_failures;
        w.restarts = g_video.paced_restarts - g_previous.paced_restarts;
        w.queue_drops = g_video.queue_drops - g_previous.queue_drops;
        w.audio_drops = g_video.audio_drops - g_previous.audio_drops;
        w.drops_known = known && g_previous.drops_known && drops >= g_previous.socket_drops;
        if (w.drops_known) w.drops = drops - g_previous.socket_drops;
        g_video.window = w;
    }
    g_previous = g_video;
    g_peaks = (VideoWindow){0};
    g_window_start = now;
    pthread_mutex_unlock(&g_lock);
}

bool remote_init(void) {
    chiaki_log_init(&g_log, 0, NULL, NULL);
    return chiaki_lib_init() == CHIAKI_ERR_SUCCESS;
}

static void registered(ChiakiRegistEvent *e, void *token) {
    if (token != attempt_token()) return;
    const ChiakiRegisteredHost *h = e->registered_host;
    if (e->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && h && chiaki_target_is_ps5(h->target) &&
        memcmp(h->server_mac, (uint8_t[6]){0}, 6)) {
        memcpy(g_new.registration, h->rp_regist_key, sizeof g_new.registration);
        memcpy(g_new.key, h->rp_key, sizeof g_new.key);
        memcpy(g_new.mac, h->server_mac, sizeof g_new.mac);
        publish(token, PAIRED);
    } else publish(token, DENIED);
}

bool remote_link(const Pair *p, uint32_t pin) {
    remote_cleanup();
    if (g_registering || g_active || g_releasing || !vidaa_private(p->ip) || pin > 99999999) return false;
    g_new = *p;
    ChiakiRegistInfo info = {.host = g_new.ip, .pin = pin, .target = CHIAKI_TARGET_PS5_1};
    memcpy(info.psn_account_id, p->account, sizeof p->account);
    void *token = begin_attempt();
    g_registering = chiaki_regist_start(&g_reg, &g_log, &info, registered, token) == CHIAKI_ERR_SUCCESS;
    return g_registering;
}

bool remote_wake(const Pair *p) {
    remote_cleanup();
    if (!vidaa_private(p->ip) || g_active || g_registering || g_releasing) return false;
    char hex[17] = {0}, *end;
    memcpy(hex, p->registration, sizeof p->registration);
    errno = 0;
    uint64_t credential = strtoull(hex, &end, 16);
    if (errno || !credential || *end) return false;
    return chiaki_discovery_wakeup(&g_log, NULL, p->ip, credential, true) == CHIAKI_ERR_SUCCESS;
}

/* DualSense haptics use the same conversion as Hotaru. A sustained level
 * refreshes the finite-lived evdev effect, silence and idle both release it. */
static struct {
    haptic_acc_t acc;
    uint8_t left, right, sent_left, sent_right;
    uint32_t last, sent;
    bool active;
} g_rumble;
static ChiakiOrientationTracker g_orient;
static ChiakiAccelNewZero g_zero;
static bool g_motion;
static unsigned g_motion_seq, g_motion_ts;

static void haptics(uint8_t *data, size_t size, void *token) {
    if (token != attempt_token() || !data || size < 4 || size > 4096) return;
    dualsense_samples(data, size);
    pthread_mutex_lock(&g_lock);
    uint8_t level;
    if (haptic_feed(&g_rumble.acc, data, size, &level)) g_rumble.left = g_rumble.right = level;
    g_rumble.last = vidaa_time();
    g_rumble.active = true;
    pthread_mutex_unlock(&g_lock);
}

static bool rumble_locked(uint32_t now, uint8_t *left, uint8_t *right) {
    if (g_rumble.active && (int32_t)(now - g_rumble.last) >= 120) {
        haptic_reset(&g_rumble.acc);
        g_rumble.active = false;
        g_rumble.left = g_rumble.right = 0;
    }
    bool changed = g_rumble.sent_left != g_rumble.left || g_rumble.sent_right != g_rumble.right ||
                   ((g_rumble.left || g_rumble.right) && (int32_t)(now - g_rumble.sent) >= 100);
    if (changed) {
        *left = g_rumble.sent_left = g_rumble.left;
        *right = g_rumble.sent_right = g_rumble.right;
        g_rumble.sent = now;
    }
    return changed;
}

bool remote_rumble(uint8_t *left, uint8_t *right) {
    if (!g_active || !left || !right) return false;
    pthread_mutex_lock(&g_lock);
    bool changed = rumble_locked(vidaa_time(), left, right);
    pthread_mutex_unlock(&g_lock);
    return changed;
}

static Result quit_result(ChiakiQuitReason reason) {
    switch (reason) {
        case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE: return RP_IN_USE;
        case CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED:
        case CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED: return RP_REFUSED;
        case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH: return RP_VERSION;
        /* UNKNOWN includes both a timeout and an unmapped refusal. */
        case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN: return REQUEST_FAILED;
        default: return DISCONNECTED;
    }
}

static void event(ChiakiEvent *e, void *token) {
    if (token != attempt_token()) return;
    if (atomic_load(&g_stopping) && e->type != CHIAKI_EVENT_QUIT) return;
    switch (e->type) {
        case CHIAKI_EVENT_CONNECTED: {
            StreamSocket stream = stream_socket(g_session.stream_connection.takion.sock,
                                                g_requested_quality.stock_buffer);
            pthread_mutex_lock(&g_lock);
            g_socket = stream;
            g_video.rcvbuf_before = stream.before;
            g_video.rcvbuf_after = stream.after;
            g_video.rcvbuf_target = stream.target;
            g_video.rcvbuf_set = stream.applied;
            pthread_mutex_unlock(&g_lock);
            publish(token, LIVE);
            break;
        }
        case CHIAKI_EVENT_QUIT:
            pthread_mutex_lock(&g_lock);
            if (!g_video.quit) g_video.quit = (int)e->quit.reason;
            pthread_mutex_unlock(&g_lock);
            publish(token, quit_result(e->quit.reason));
            break;
        case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
            publish(token, e->login_pin_request.pin_incorrect ? BAD_LOGIN_PIN : LOGIN_PIN);
            break;
        case CHIAKI_EVENT_VIDEO_FEC_FAILURE:
            pthread_mutex_lock(&g_lock);
            ++g_video.fec_failures;
            /* libchiaki also sets this flag when already waiting for an IDR. */
            if (e->video_fec_failure.idr_request_sent) ++g_video.idr_pending;
            pthread_mutex_unlock(&g_lock);
            break;
        case CHIAKI_EVENT_RUMBLE: {
            pthread_mutex_lock(&g_lock);
            g_rumble.left = e->rumble.left;
            g_rumble.right = e->rumble.right;
            g_rumble.last = vidaa_time();
            g_rumble.active = true;
            haptic_reset(&g_rumble.acc);
            pthread_mutex_unlock(&g_lock);
            break;
        }
        case CHIAKI_EVENT_TRIGGER_EFFECTS: {
            TriggerEffects effects = {.left = {e->trigger_effects.type_left},
                                      .right = {e->trigger_effects.type_right}};
            memcpy(effects.left + 1, e->trigger_effects.left, 10);
            memcpy(effects.right + 1, e->trigger_effects.right, 10);
            dualsense_trigger(&effects);
            break;
        }
        default: break;
    }
}

static unsigned g_pace_start, g_pace_delay;
static VidaaPacer g_pacer;
static bool g_pace_auto;

void remote_set_delay(unsigned ms) {
    if (!g_active || ms > AUTO_DELAY_COMMAND) return;
    /* A saved live change must not invalidate an otherwise identical
     * software fallback attempt if MI fails later in this session. */
    VideoQuality quality = g_requested_quality;
    for (quality.smoothing = 0; quality_valid(quality); ++quality.smoothing) {
        if (quality_delay_command(quality) == ms) break;
    }
    if (!quality_valid(quality)) return;
    g_requested_quality.smoothing = quality.smoothing;
    g_video.delay = quality_delay(quality);
    g_video.automatic = quality.smoothing == QUALITY_AUTO;
    atomic_store(&g_auto_delay, g_video.automatic);
    ms = g_video.delay;
    atomic_store(&g_delay, ms);
    atomic_store(&g_av_delay, g_video.automatic ? 150u : ms);
}

/* Bound cancellation latency even if the user switches from 200 ms to off.
 * Never hold a shared lock across a sleep. */
static bool playout_wait(uint32_t due, unsigned limit) {
    for (;;) {
        if (atomic_load(&g_stopping)) return false;
        int32_t ms = (int32_t)(due - vidaa_time());
        if (ms <= 0 || ms > (int32_t)limit + 34 || atomic_load(&g_delay) != limit) return true;
        struct timespec nap = {.tv_nsec = (long)(ms > 5 ? 5 : ms) * 1000000};
        nanosleep(&nap, NULL);
    }
}

static uint32_t pace(uint32_t arrival) {
    unsigned delay = atomic_load(&g_delay);
    bool automatic = atomic_load(&g_auto_delay);
    if (g_pace_delay != delay || g_pace_auto != automatic) {
        g_pacer = (VidaaPacer){0};
        g_pace_start = arrival;
        g_pace_delay = delay;
        g_pace_auto = automatic;
    }
    if (!delay) return arrival;
    double offset = (uint32_t)(arrival - g_pace_start) + 1.0;
    unsigned restarts = g_pacer.restarts, clamps = g_pacer.forced;
    double target = vidaa_pacer_schedule(&g_pacer, offset, 1000.0 / g_video.fps, delay, automatic);
    if (g_pacer.restarts != restarts || g_pacer.forced != clamps) {
        pthread_mutex_lock(&g_lock);
        g_video.paced_restarts += g_pacer.restarts - restarts;
        g_peaks.pacing_clamps += g_pacer.forced - clamps;
        pthread_mutex_unlock(&g_lock);
    }
    unsigned estimate = (unsigned)(g_pacer.delay + 0.5);
    atomic_store(&g_av_delay, estimate > delay ? delay : estimate);
    uint32_t due = g_pace_start + (uint32_t)(target - 1.0);
    playout_wait(due, delay);
    return atomic_load(&g_delay) == delay ? due : vidaa_time();
}

static void format(uint32_t channels, uint32_t rate, void *unused) {
    (void)unused;
    g_stereo = channels == 2 && rate == 48000;
}

static void pcm(int16_t *samples, size_t frames, void *unused) {
    (void)unused;
    if (atomic_load(&g_stopping)) return;
    bool ok = g_stereo && media_audio(samples, frames);
    pthread_mutex_lock(&g_lock);
    if (ok) ++g_video.audio;
    else ++g_video.audio_errors;
    pthread_mutex_unlock(&g_lock);
}

static AudioClock g_audio_clock;

static void play_audio(VidaaAudioType type, uint8_t *bytes, size_t len, uint32_t arrival) {
    if (atomic_load(&g_stopping)) return;
    if (type == VIDAA_AUDIO_HEADER) {
        ChiakiAudioHeader header;
        if (len != sizeof header) return;
        memcpy(&header, bytes, len);
        g_audio_clock = (AudioClock){.rate = header.rate, .frames = header.frame_size};
        g_sink.header_cb(&header, g_sink.user);
        return;
    }
    unsigned limit = atomic_load(&g_delay);
    unsigned delay = atomic_load(&g_av_delay);
    if (delay > limit) delay = limit;
    int buffered = media_pcm_delay();
    uint32_t now = vidaa_time();
    if (buffered >= 0 && (int32_t)(now - arrival) > (int32_t)delay + 60) {
        g_audio_clock.started = false;
        pthread_mutex_lock(&g_lock);
        ++g_video.audio_skips;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (playout_wait(audio_due(&g_audio_clock, arrival, now, delay, limit, buffered), limit))
        g_sink.frame_cb(bytes, len, g_sink.user);
}

static ChiakiAudioHeader g_header;
static bool g_audio_pending;

static void audio_header(ChiakiAudioHeader *h, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    g_header = *h;
    g_audio_pending = !hotaru_queue_audio(g_queue, VIDAA_AUDIO_HEADER, h, sizeof *h);
}
static void audio_frame(uint8_t *buf, size_t len, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    if (g_audio_pending) {
        if (!hotaru_queue_audio(g_queue, VIDAA_AUDIO_HEADER, &g_header, sizeof g_header)) return;
        g_audio_pending = false;
    }
    hotaru_queue_audio(g_queue, VIDAA_AUDIO_FRAME, buf, len);
}

/* A rejection may happen on either side of the queue. An IDR already
 * queued before that failure cannot acknowledge recovery from it. */
static atomic_uint g_requested_epoch, g_accepted_epoch;
static uint32_t g_last_idr;
static bool g_idr_attempted;
static unsigned g_idr_epoch, g_idr_tries;
static unsigned g_drops;
typedef struct { size_t size; uint8_t bytes[65536]; } PendingHeader;
static PendingHeader g_rx_header, g_output_header; /* one owner per queue endpoint */

static void recover(void) { atomic_fetch_add(&g_requested_epoch, 1); }

static void display_changed(void *token, bool blocked) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    if (!blocked && atomic_load(&g_blocked)) {
        atomic_store(&g_last_video, vidaa_time());
        recover();
    }
    atomic_store(&g_blocked, blocked);
}

bool remote_display_blocked(void) { return g_active && atomic_load(&g_blocked); }

static void retry_keyframe(uint32_t now) {
    unsigned requested = atomic_load(&g_requested_epoch);
    if (requested == atomic_load(&g_accepted_epoch)) return;
    if (requested != g_idr_epoch) {
        g_idr_epoch = requested;
        g_idr_tries = 0;
    }
    /* A console may recover via a different intra-frame type. Never
     * request keyframes forever on the strength of one local failure. */
    if (g_idr_tries >= 4) return;
    if (g_idr_attempted && now - g_last_idr < 500) return;
    g_idr_attempted = true;
    ++g_idr_tries;
    g_last_idr = now;
    /* libchiaki tears down Takion before notifying QUIT. It disables its
     * feedback sender under this mutex first (streamconnection.c). Keep
     * that lifetime guarantee while sending, regardless of event ordering. */
    ChiakiStreamConnection *c = &g_session.stream_connection;
    if (chiaki_mutex_lock(&c->feedback_sender_mutex) != CHIAKI_ERR_SUCCESS) return;
    bool ok = c->feedback_sender_active && chiaki_session_request_idr(&g_session) == CHIAKI_ERR_SUCCESS;
    chiaki_mutex_unlock(&c->feedback_sender_mutex);
    if (ok) ++g_video.idr_requests;
}

static void remember_header(PendingHeader *pending, const uint8_t *bytes, size_t len) {
    /* Preserve separate VPS/SPS/PPS packets, even if a second parameter
     * set arrives while replay of the first one still fails. */
    if (len > sizeof pending->bytes - pending->size) {
        publish(g_media_token, VIDEO_FAIL);
        return;
    }
    memcpy(pending->bytes + pending->size, bytes, len);
    pending->size += len;
}

/* Keep only the latest SPS profile, and combine metadata from separate
 * prefix/suffix NALs within that profile. */
static void stream_info(AnnexBInfo info) {
    pthread_mutex_lock(&g_lock);
    AnnexBInfo *out = &g_video.info;
    if (info.sps) {
        /* Repeated copies of an unchanged parameter set do not invalidate
         * previously received static metadata. A new picture format does. */
        bool same_format = out->sps && out->width == info.width && out->height == info.height &&
                           out->profile == info.profile && out->pq == info.pq && out->bt2020 == info.bt2020;
        if (same_format) {
            info.sei137 |= out->sei137;
            info.sei144 |= out->sei144;
        }
        *out = info;
    }
    else {
        out->header |= info.header;
        out->sei137 |= info.sei137;
        out->sei144 |= info.sei144;
        if (!out->sps && info.stream) out->stream = info.stream;
    }
    out->picture |= info.picture;
    out->idr |= info.idr;
    if (out->stream && !atomic_load(&g_mismatch)) g_video.stream = out->stream;
    pthread_mutex_unlock(&g_lock);
}

static bool video_frame(uint8_t *buf, size_t len, int32_t lost, bool repaired, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping) || !buf || !len) return false;
    bool hevc = g_video.codec != STREAM_AVC;
    AnnexBInfo info = annexb_probe(buf, len, hevc);
    unsigned stream = info.stream;
    bool picture = info.picture;
    if (stream && hevc != (stream != VIDEO_AVC)) {
        atomic_store(&g_mismatch, true);
        publish(token, VIDEO_FAIL);
    }
    if (atomic_load(&g_mismatch)) {
        pthread_mutex_lock(&g_lock);
        if (stream) g_video.stream = stream;
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    uint32_t now = vidaa_time();
    pthread_mutex_lock(&g_lock);
    g_partial_kib += len % 1024;
    g_video.kib += (unsigned)(len / 1024) + g_partial_kib / 1024;
    g_partial_kib %= 1024;
    if (picture) {
        if (g_had_rx) {
            uint32_t gap = now - g_last_rx;
            record_time(&g_video.gap_ms, &g_peaks.gap_ms, gap);
            g_peaks.gap50 += gap >= 50;
            g_peaks.gap100 += gap >= 100;
        }
        g_had_rx = true;
        g_last_rx = now;
        ++g_video.received;
        if (lost > 0) g_video.lost += (unsigned)lost;
        if (repaired) ++g_video.repaired;
    }
    pthread_mutex_unlock(&g_lock);

    unsigned epoch = atomic_load(&g_requested_epoch);
    bool header = !picture && info.header;
    if (g_rx_header.size) {
        if (!hotaru_queue_video(g_queue, g_rx_header.bytes, g_rx_header.size, epoch)) {
            if (header) remember_header(&g_rx_header, buf, len);
            recover();
            return false;
        }
        g_rx_header.size = 0;
    }
    if (hotaru_queue_video(g_queue, buf, len, epoch)) return true;
    if (header) remember_header(&g_rx_header, buf, len);
    recover();
    return false;
}

static int output_video(const uint8_t *bytes, size_t len, uint32_t due, bool picture) {
    if (g_video.software) return software_decode(bytes, len);
    return media_video(bytes, len, due, picture) ? 1 : -1;
}

static void play_video(const uint8_t *bytes, size_t len, uint32_t arrival, unsigned epoch) {
    if (atomic_load(&g_stopping)) return;
    uint32_t waited = vidaa_time() - arrival;
    AnnexBInfo info = annexb_analyze(bytes, len, g_video.codec != STREAM_AVC);
    stream_info(info);
    uint32_t due = info.picture ? pace(arrival) : arrival;
    if (atomic_load(&g_stopping)) return;
    uint32_t begin = vidaa_time();
    bool header = !info.picture && info.header;
    if (g_output_header.size &&
        output_video(g_output_header.bytes, g_output_header.size, due, false) >= 0)
        g_output_header.size = 0;
    int result = g_output_header.size ? -1 : output_video(bytes, len, due, info.picture);
    uint32_t end = vidaa_time();
    pthread_mutex_lock(&g_lock);
    record_time(&g_video.queue_ms, &g_peaks.queue_ms, waited);
    record_time(&g_video.push_ms, &g_peaks.push_ms, end - begin);
    if (result > 0) ++g_video.samples;
    if (result < 0) ++g_video.errors;
    if (result > 0 && info.picture) {
        ++g_peaks.submitted;
        if (g_had_submit) {
            uint32_t gap = begin - g_last_submit;
            record_max(&g_peaks.output_gap_ms, gap);
            g_peaks.output_gap50 += gap >= 50;
        }
        g_had_submit = true;
        g_last_submit = begin;
        int32_t late = (int32_t)(begin - due);
        if (late > 0) record_max(&g_peaks.late_ms, (unsigned)late);
        g_peaks.late_frames += late >= 8;
    }
    pthread_mutex_unlock(&g_lock);
    if (result < 0) {
        if (header) remember_header(&g_output_header, bytes, len);
        recover();
        if (++g_drops >= 12) publish(g_media_token, VIDEO_FAIL);
    } else if (info.picture) {
        if (result > 0) atomic_store(&g_last_video, end);
        if (info.idr) atomic_store(&g_accepted_epoch, epoch);
        g_drops = 0;
    }
}

static void release_media(void) {
    atomic_store(&g_stopping, true);
    queue_stats(&g_video);
    hotaru_queue_stop(g_queue);
    g_queue = NULL;
    output_stats(&g_video);
    chiaki_opus_decoder_fini(&g_decoder);
    if (g_video.software) software_close();
    media_close();
    if (!g_video.software && *media_error()) {
        snprintf(g_video.hardware, sizeof g_video.hardware, "%.26s", media_error());
        g_retry_software = g_video.codec == STREAM_AVC;
    }
}

Result remote_connect(const Pair *p, VideoQuality quality) {
    remote_cleanup();
    if (g_releasing) {
        strcpy(g_close.snapshot.failure, "Decoder closing");
        return OUTPUT_BUSY;
    }
    if (g_registering || g_active || !vidaa_private(p->ip) || !quality_valid(quality)) return IO_ERROR;
    if (memcmp(&quality, &g_requested_quality, sizeof quality)) g_retry_software = false;
    g_requested_quality = quality;
    unsigned height = quality_height(quality), fps = quality_fps(quality), mbps = quality_mbps(quality);
    if (g_retry_software) {
        char reason[sizeof g_video.hardware];
        memcpy(reason, g_video.hardware, sizeof reason);
        g_video = (VideoStatus){.attempted=true, .software=true};
        memcpy(g_video.hardware, reason, sizeof reason);
    } else {
        g_video = (VideoStatus){.attempted=true};
        if (!media_open(height*16/9, height, fps, quality.codec != STREAM_AVC)) {
            g_video.busy = media_busy();
            snprintf(g_video.hardware, sizeof g_video.hardware, "%.26s", media_error());
            if (quality.codec == STREAM_AVC) g_video.software = true;
            else strcpy(g_video.failure, "HEVC needs MI");
        }
    }
    if (g_video.software) {
        if (height > 540) height = 540;
        fps = 30;
        if (mbps > 5) mbps = 5;
    }
    g_video.height = height;
    g_video.fps = fps;
    g_video.mbps = mbps;
    g_video.delay = quality_delay(quality);
    g_video.automatic = quality.smoothing == QUALITY_AUTO;
    g_video.codec = quality.codec;
    if (*g_video.failure) return VIDEO_FAIL;
    if (g_video.software) {
        if (!software_open()) {
            strcpy(g_video.failure, "H.264 init");
            return VIDEO_FAIL;
        }
        g_retry_software = true;
        media_open_audio();
    }
    g_stereo = g_live = g_wait_pin = g_motion = false;
    dualsense_reset();
    g_stopping = g_mismatch = g_blocked = false;
    g_drops = g_partial_kib = g_pace_delay = 0;
    g_had_rx = g_audio_pending = g_idr_attempted = false;
    g_had_packet = g_had_submit = false;
    g_audio_clock = (AudioClock){0};
    g_rx_header.size = g_output_header.size = 0;
    g_requested_epoch = g_accepted_epoch = 0;
    g_idr_epoch = g_idr_tries = 0;
    g_delay = g_video.delay;
    g_av_delay = g_video.automatic ? 150u : g_video.delay;
    g_auto_delay = g_video.automatic;
    g_pace_auto = false;
    memset(&g_rumble, 0, sizeof g_rumble);
    g_socket = (StreamSocket){.fd = -1};
    g_peaks = (VideoWindow){0};
    g_connect_at = vidaa_time();
    void *token = begin_attempt();
    chiaki_opus_decoder_init(&g_decoder, &g_log);
    chiaki_opus_decoder_set_cb(&g_decoder, format, pcm, NULL);
    chiaki_opus_decoder_get_sink(&g_decoder, &g_sink);
    g_media_token = token;
    g_queue = hotaru_queue_start(play_video, play_audio);
    if (!g_queue) {
        strcpy(g_video.failure, "Queue");
        release_media();
        return VIDEO_FAIL;
    }
    ChiakiConnectInfo info = {.host = p->ip, .ps5 = true, .enable_dualsense = true,
                              .enable_idr_on_fec_failure = true, .packet_loss_max = 0.05};
    memcpy(info.regist_key, p->registration, sizeof p->registration);
    memcpy(info.morning, p->key, sizeof p->key);
    memcpy(info.psn_account_id, p->account, sizeof p->account);
    ChiakiVideoResolutionPreset resolution = height == 360 ? CHIAKI_VIDEO_RESOLUTION_PRESET_360p :
        height == 540 ? CHIAKI_VIDEO_RESOLUTION_PRESET_540p :
        height == 720 ? CHIAKI_VIDEO_RESOLUTION_PRESET_720p : CHIAKI_VIDEO_RESOLUTION_PRESET_1080p;
    chiaki_connect_video_profile_preset(&info.video_profile, resolution,
        fps == 30 ? CHIAKI_VIDEO_FPS_PRESET_30 : CHIAKI_VIDEO_FPS_PRESET_60);
    static const ChiakiCodec codecs[] = {CHIAKI_CODEC_H264, CHIAKI_CODEC_H265, CHIAKI_CODEC_H265_HDR};
    info.video_profile.codec = codecs[quality.codec];
    info.video_profile.bitrate = mbps * 1000;
    if (chiaki_session_init(&g_session, &info, &g_log) != CHIAKI_ERR_SUCCESS) {
        strcpy(g_video.failure, "Session init");
        release_media();
        return IO_ERROR;
    }
    ChiakiAudioSink sink = {.user = token, .header_cb = audio_header, .frame_cb = audio_frame};
    chiaki_session_set_audio_sink(&g_session, &sink);
    ChiakiAudioSink rumble = {.user = token, .frame_cb = haptics};
    chiaki_session_set_haptics_sink(&g_session, &rumble);
    ChiakiCtrlDisplaySink display = {.user = token, .cantdisplay_cb = display_changed};
    chiaki_session_ctrl_set_display_sink(&g_session, &display);
    chiaki_session_set_video_sample_cb(&g_session, video_frame, token);
    chiaki_session_set_event_cb(&g_session, event, token);
    g_session.av_observer = observe_packet;
    g_session.av_observer_user = token;
    if (chiaki_session_start(&g_session) != CHIAKI_ERR_SUCCESS) {
        strcpy(g_video.failure, "Session start");
        chiaki_session_fini(&g_session);
        release_media();
        return IO_ERROR;
    }
    g_active = true;
    return WAIT;
}

Result remote_poll(Pair *target) {
    Result r = next_result();
    uint32_t now = vidaa_time();
    if (r == PAIRED) *target = g_new;
    if (r == LIVE) {
        g_live = true;
        g_wait_pin = false;
        /* A refusal before this point must not consume the software retry. */
        if (g_video.software) g_retry_software = false;
        atomic_store(&g_last_video, now);
        close_window(now, true);
    } else if (r == LOGIN_PIN || r == BAD_LOGIN_PIN) {
        g_wait_pin = true;
    } else if (r == VIDEO_FAIL) {
        if (atomic_load(&g_mismatch)) strcpy(g_video.failure, "codec mismatch");
        else if (g_video.software) strcpy(g_video.failure, "H.264 decode");
    }
    if (r != WAIT || !g_active) return r;
    if (!g_live) return !g_wait_pin && now - g_connect_at >= 30000 ? RP_TIMEOUT : WAIT;
    close_window(now, false);
    if (remote_display_blocked()) return WAIT;
    retry_keyframe(now);
    /* A worker can publish a later timestamp while we are reading procfs. */
    uint32_t last = atomic_load(&g_last_video);
    if ((int32_t)(vidaa_time() - last) > 5000 && !remote_display_blocked()) {
        strcpy(g_video.failure, "Frame timeout");
        return VIDEO_FAIL;
    }
    return WAIT;
}

void remote_pad(const VidaaPad *p) {
    if (!g_active) return;
    ChiakiControllerState state;
    chiaki_controller_state_set_idle(&state);
    state.buttons = p->buttons;
    state.left_x = p->lx;
    state.left_y = p->ly;
    state.right_x = p->rx;
    state.right_y = p->ry;
    state.l2_state = p->l2;
    state.r2_state = p->r2;
    if (p->touch_down) {
        state.touches[0].x = p->touch_x;
        state.touches[0].y = p->touch_y;
        state.touches[0].id = 0;
        state.touch_id_next = 1;
    }
    if (p->motion) {
        if (!g_motion || (int32_t)(p->motion_seq - g_motion_seq) < 0) {
            chiaki_orientation_tracker_init(&g_orient);
            chiaki_accel_new_zero_set_inactive(&g_zero, false);
            g_motion_seq = p->motion_seq - 1;
        } else if (p->motion_seq != g_motion_seq && p->motion_ts - g_motion_ts > 100000) {
            g_orient.timestamp = p->motion_ts;
        }
        if (p->motion_seq != g_motion_seq) {
            g_motion_seq = p->motion_seq;
            g_motion_ts = p->motion_ts;
            chiaki_orientation_tracker_update(&g_orient, p->gyro_x, p->gyro_y, p->gyro_z, p->accel_x,
                                              p->accel_y, p->accel_z, &g_zero, false, p->motion_ts);
        }
        chiaki_orientation_tracker_apply_to_controller_state(&g_orient, &state);
    }
    g_motion = p->motion;
    chiaki_session_set_controller_state(&g_session, &state);
}

bool remote_rest(void) {
    return g_active && g_live && chiaki_session_goto_bed(&g_session) == CHIAKI_ERR_SUCCESS;
}

void remote_login(const char *pin) {
    if (!g_active) return;
    g_wait_pin = false;
    g_connect_at = vidaa_time();
    chiaki_session_set_login_pin(&g_session, (const uint8_t *)pin, strlen(pin));
}

static void *close_attempt(void *unused) {
    (void)unused;
    if (g_close.registration) {
        chiaki_regist_stop(&g_reg);
        chiaki_regist_fini(&g_reg);
    } else {
        chiaki_session_stop(&g_session);
        chiaki_session_join(&g_session);
        /* The UI invalidated the token before stop. Preserve the final quit
         * reason without publishing a stale event to the next attempt. */
        if (!g_video.quit) g_video.quit = (int)g_session.quit_reason;
        chiaki_session_fini(&g_session);
        /* Network callbacks have stopped. feeder_stop joins both output
         * workers before MI, ALSA and the decoders are released. */
        release_media();
    }
    memset(&g_reg, 0, sizeof g_reg);
    memset(&g_session, 0, sizeof g_session);
    memset(&g_new, 0, sizeof g_new);
    atomic_store(&g_close.done, true);
    return NULL;
}

bool remote_closing(void) { return g_releasing; }

bool remote_cleanup(void) {
    if (!g_releasing) return false;
    if (!g_close.started) {
        /* Retry on the next tick if the TV temporarily ran out of threads. */
        g_close.started = pthread_create(&g_close.thread, NULL, close_attempt, NULL) == 0;
        return false;
    }
    if (!atomic_load(&g_close.done)) return false;
    pthread_join(g_close.thread, NULL);
    g_releasing = false;
    return true;
}

void remote_stop(void) {
    if (g_releasing || (!g_active && !g_registering)) return;
    atomic_store(&g_stopping, true);
    begin_attempt();
    dualsense_play(false, false);
    g_close.snapshot = remote_video_status();
    g_close.registration = g_registering;
    g_close.started = false;
    atomic_store(&g_close.done, false);
    g_active = g_live = g_registering = false;
    g_releasing = true;
    remote_cleanup();
}
