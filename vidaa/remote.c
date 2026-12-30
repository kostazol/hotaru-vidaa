/* VIDAA media and session adapter for libchiaking 2.0. */
#include "remote.h"
#include "hotaru.h"
#include "runtime.h"
#include "media.h"
#include "software.h"
#include "hotaru_queue.h"
#include "../src/media/pacer.h"
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#include "../src/input/haptic.h"
#include "session_events.h"
#include "core_bridge.h"
#include <opus/opus.h>
#include "audio_clock.h"
#include "vidaa_pacer.h"

static OpusDecoder *g_decoder;
static bool g_raw_pcm;
static VidaaMediaQueue *g_queue;
static bool g_registering, g_active, g_live, g_wait_pin, g_stereo, g_releasing, g_headless_rest;
/* The UI owns all transitions. During shutdown it only reads this snapshot,
 * never any of the resources being joined or released by the worker. */
static struct {
    pthread_t thread;
    atomic_bool done;
    bool started, registration, headless, leaving_players;
    VideoStatus snapshot;
} g_close;
static void *g_media_token;
static uint32_t g_connect_at;
static Pair g_new;
static bool g_retry_software, g_ps4;
static RouteMode g_route = ROUTE_LAN_ONLY;
static VideoQuality g_requested_quality;
static atomic_bool g_stopping, g_mismatch, g_blocked;
static atomic_uint g_last_video, g_delay_command, g_av_delay;

/* Protect only small value copies. No I/O, waiting for workers or library
 * calls under this lock. The session owner samples the kernel once a second. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static VideoStatus g_video, g_previous;
static uint64_t g_previous_units;
static VideoWindow g_peaks;
static uint32_t g_window_start, g_partial_kib, g_last_rx;
static uint32_t g_last_sound, g_last_poll;
static bool g_had_sound;
static bool g_had_rx;
static uint32_t g_last_submit;
static bool g_had_submit;

static void record_max(unsigned *peak, unsigned value) {
    if (value > *peak) *peak = value;
}

static void record_time(unsigned *peak, unsigned *interval, unsigned ms) {
    record_max(peak, ms);
    record_max(interval, ms);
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

static void snapshot_seats_locked(VideoStatus *status);

VideoStatus remote_video_status(void) {
    if (g_releasing) return g_close.snapshot;
    pthread_mutex_lock(&g_lock);
    VideoStatus status = g_video;
    if (g_live && !g_headless_rest && !atomic_load(&g_stopping)) snapshot_seats_locked(&status);
    pthread_mutex_unlock(&g_lock);
    if (g_active && !g_headless_rest) {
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
    /* This loop is independent of the receive and media workers. */
    if (!initial && now - g_last_poll > g_peaks.poll_ms) g_peaks.poll_ms = now - g_last_poll;
    g_last_poll = now;
    uint32_t elapsed = now - g_window_start;
    if (!initial && elapsed < 1000) return;
    CoreStats stats = core_stats();
    VideoStatus current = {0};
    queue_stats(&current);
    pthread_mutex_lock(&g_lock);
    g_video.drops_known = (stats.rx.flags & RX_OVERFLOW) != 0;
    g_video.socket_drops = stats.rx.total_drops;
    if (stats.available) {
        g_video.recovery = stats.recovery;
        g_video.idr_requests = (uint32_t)stats.keyframes;
        g_video.core.available = true;
        g_video.core.assembled_video = (uint32_t)(stats.assembled_video > UINT32_MAX ? UINT32_MAX : stats.assembled_video);
        g_video.core.fec_repaired = (uint32_t)(stats.fec_repaired > UINT32_MAX ? UINT32_MAX : stats.fec_repaired);
        g_video.core.dropped_posts = (uint32_t)(stats.dropped_posts > UINT32_MAX ? UINT32_MAX : stats.dropped_posts);
        g_video.core.reorder_skipped = (uint32_t)(stats.reorder_skipped > UINT32_MAX ? UINT32_MAX : stats.reorder_skipped);
        g_video.core.reorder_dropped = (uint32_t)(stats.reorder_dropped > UINT32_MAX ? UINT32_MAX : stats.reorder_dropped);
        g_video.core.loop_errors = (uint32_t)(stats.loop_errors > UINT32_MAX ? UINT32_MAX : stats.loop_errors);
        g_video.core.audio_failures = (uint32_t)(stats.audio_failures > UINT32_MAX ? UINT32_MAX : stats.audio_failures);
        g_video.core.controller_pending = stats.controller_pending;
        g_video.core.rtt_present = stats.rtt_present;
        g_video.core.rtt_us = stats.rtt_us;
        g_video.core.rtt_var_us = stats.rtt_var_us;
        g_video.core.rtt_recent_max_us = stats.rtt_recent_max_us;
        g_video.core.rx_present = stats.rx_present;
        g_video.core.rx_jitter_us = stats.rx_jitter_us;
        g_video.core.rx_received = stats.rx_received;
        g_video.core.rx_lost = stats.rx_lost;
        g_video.core.vm_present = stats.vm_present;
        g_video.core.vm_throughput_bps = stats.vm_throughput_bps;
        g_video.core.vm_send_interval_us = stats.vm_send_interval_us;
        g_video.core.vm_recv_interval_us = stats.vm_recv_interval_us;
        g_video.core.vm_transfer_time_us = stats.vm_transfer_time_us;
    }
    if (stats.socket_present) {
        g_video.core.socket_present = true;
        g_video.core.socket_buffer = stats.socket_buffer;
        g_video.core.late_reads = stats.late_reads;
        g_video.core.longest_read_gap_us = stats.longest_read_gap_us;
        g_video.rcvbuf_after = stats.socket_buffer;
    }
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
        w.end_ms = now;
        w.rx = stats.rx;
        w.drops_known = g_video.drops_known;
        w.drops = stats.rx.drops;
        w.packet_gap_ms = stats.rx.video_read_us / 1000;
        w.packet_gap50 = stats.rx.video_read50;
        w.packet_gap100 = stats.rx.video_read100;
        if (stats.available && stats.video_units >= g_previous_units)
            w.packets = (uint32_t)(stats.video_units - g_previous_units);
        g_video.window = w;
    }
    g_previous_units = stats.video_units;
    g_previous = g_video;
    g_peaks = (VideoWindow){0};
    g_window_start = now;
    pthread_mutex_unlock(&g_lock);
}

static const CoreCallbacks callbacks;

bool remote_init(void) { return core_init(); }
bool remote_storage_dir(const char *dir, const Pair *legacy_pair) {
    core_set_data_dir(dir);
    if (!legacy_pair) return true;
    return dir && *dir && vidaa_private(legacy_pair->ip) && core_migrate_pair(dir, legacy_pair);
}
void remote_set_ps4(bool ps4) {
    g_ps4 = ps4;
    core_set_ps4(ps4);
}
void remote_set_route(RouteMode mode) {
    if (mode >= ROUTE_LAN_ONLY && mode <= ROUTE_INTERNET) g_route = mode;
}
RouteMode remote_route(void) { return g_route; }
bool remote_wan_ready(const Pair *pair) {
    return pair && core_wan_ready(NULL, pair->account, pair->mac);
}

static void registered(const Pair *paired, void *token) {
    if (token != attempt_token()) return;
    if (paired && vidaa_private(paired->ip) && memcmp(paired->mac, (uint8_t[6]){0}, 6)) {
        g_new = *paired;
        publish(token, PAIRED);
    } else publish(token, DENIED);
}

bool remote_link(const Pair *p, uint32_t pin) {
    remote_cleanup();
    if (g_registering || g_active || g_releasing || !vidaa_private(p->ip) || pin > 99999999) return false;
    void *token = begin_attempt();
    g_registering = core_pair_start(p, pin, &callbacks, token);
    return g_registering;
}

bool remote_wake(const Pair *p) {
    remote_cleanup();
    return vidaa_private(p->ip) && !g_active && !g_registering && !g_releasing && core_wake(p);
}

/* DualSense haptics use the same conversion as Hotaru. A sustained level
 * refreshes the finite-lived evdev effect, silence and idle both release it. */
static struct {
    haptic_acc_t acc;
    uint8_t left, right, sent_left, sent_right;
    uint32_t last, sent;
    bool active;
} g_rumble;
static void haptics(const uint8_t *data, size_t size, void *token) {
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

static void event(Result result, int reason, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    if (reason && !g_headless_rest) {
        pthread_mutex_lock(&g_lock);
        if (!g_video.quit) g_video.quit = reason;
        pthread_mutex_unlock(&g_lock);
    }
    publish(token, result);
}
static void gap(void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    pthread_mutex_lock(&g_lock);
    ++g_video.fec_failures;
    pthread_mutex_unlock(&g_lock);
}
static void rumble(uint8_t left, uint8_t right, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    pthread_mutex_lock(&g_lock);
    g_rumble.left = left;
    g_rumble.right = right;
    g_rumble.last = vidaa_time();
    g_rumble.active = true;
    haptic_reset(&g_rumble.acc);
    pthread_mutex_unlock(&g_lock);
}
typedef struct {
    bool active, joined, has_account, needs_account, passcode_needed, passcode_rejected, rumble_active;
    bool cancelled, remove_pending;
    uint32_t retry_at, rumble_last, rumble_sent;
    uint8_t account[8];
    haptic_acc_t acc;
    uint8_t left, right, sent_left, sent_right;
} ExtraSeat;
/* The session thread publishes join/PIN results while the UI polls evdev.
 * Guard the whole seat state with g_lock, never call core with it held. */
static ExtraSeat g_extra_seats[VIDAA_MAX_PADS - 1];
static bool g_second_manual;
static uint8_t g_second_account[8];
/* UI thread only. Keep the previous logical controls locally, never in the
 * report. Count new actuations, not identical polls, idle drift or gyro noise. */
static uint64_t g_last_controls[VIDAA_MAX_PADS];
/* On a primary profile change a still-connected idle pad must not sign
 * the previous user straight back in. These masks belong to the UI thread. */
static unsigned g_wait_for_press, g_released;
static void observe_input(unsigned seat, const VidaaPad *pad) {
    uint64_t controls = pad->buttons;
    const int16_t axes[] = { pad->lx, pad->ly, pad->rx, pad->ry };
    for (unsigned i = 0; i < 4; ++i) {
        if (axes[i] < -8192) controls |= UINT64_C(1) << (32 + 2*i);
        if (axes[i] >  8192) controls |= UINT64_C(1) << (33 + 2*i);
    }
    if (pad->l2 > 32) controls |= UINT64_C(1) << 40;
    if (pad->r2 > 32) controls |= UINT64_C(1) << 41;
    if (pad->touch_down) controls |= UINT64_C(1) << 42;
    if (controls & ~g_last_controls[seat]) ++g_video.seats.inputs[seat];
    g_last_controls[seat] = controls;
}

static void snapshot_seats_locked(VideoStatus *status) {
    status->seats.joined = 1u; /* The primary session has reached LIVE. */
    for (unsigned seat = 1; seat < VIDAA_MAX_PADS; ++seat) {
        const ExtraSeat *s = &g_extra_seats[seat - 1];
        if (s->joined) status->seats.joined |= 1u << seat;
        if (s->passcode_needed) status->seats.pin |= 1u << seat;
        if (s->needs_account) status->seats.missing |= 1u << seat;
    }
}

static void reset_extra_seats(void) {
    memset(g_last_controls, 0, sizeof g_last_controls);
    g_wait_for_press = g_released = 0;
    pthread_mutex_lock(&g_lock);
    memset(g_extra_seats, 0, sizeof g_extra_seats);
    g_second_manual = false;
    memset(g_second_account, 0, sizeof g_second_account);
    pthread_mutex_unlock(&g_lock);
}
static void seat_haptics(unsigned seat, const uint8_t *data, size_t size, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    dualsense_samples_slot(seat, data, size);
    pthread_mutex_lock(&g_lock);
    uint8_t level;
    if (seat == 0) {
        if (haptic_feed(&g_rumble.acc, data, size, &level)) g_rumble.left = g_rumble.right = level;
        g_rumble.last = vidaa_time();
        g_rumble.active = true;
    } else if (seat < VIDAA_MAX_PADS) {
        if (haptic_feed(&g_extra_seats[seat - 1].acc, data, size, &level))
            g_extra_seats[seat - 1].left = g_extra_seats[seat - 1].right = level;
        g_extra_seats[seat - 1].rumble_last = vidaa_time();
        g_extra_seats[seat - 1].rumble_active = true;
    }
    pthread_mutex_unlock(&g_lock);
}
static Pair g_connect_pair;
static bool g_wan_tried;
static bool g_rumble_enabled = true;
void remote_set_rumble(bool enabled) { g_rumble_enabled = enabled; }
static void seat_event(unsigned seat, bool joined, int refusal, void *token) {
    if (token != attempt_token() || seat == 0 || seat >= VIDAA_MAX_PADS) return;
    uint32_t now = vidaa_time();
    ExtraSeat *s = &g_extra_seats[seat - 1];
    pthread_mutex_lock(&g_lock);
    if (!s->active || token != attempt_token() || atomic_load(&g_stopping)) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (refusal < 0) {
        s->passcode_needed = true;
        s->passcode_rejected = (refusal == -2);
        pthread_mutex_unlock(&g_lock);
        return;
    }
    s->joined = joined;
    if (!joined && refusal > 0) ++g_video.seats.refused;
    s->passcode_needed = s->passcode_rejected = false;
    if (!joined) *s = (ExtraSeat){.retry_at = now + 5000u};
    pthread_mutex_unlock(&g_lock);
    if (!joined) dualsense_play_slot(seat, false, false);
}
static void seat_rumble(unsigned seat, uint8_t left, uint8_t right, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    if (seat == 0) { rumble(left, right, token); return; }
    if (seat >= VIDAA_MAX_PADS) return;
    pthread_mutex_lock(&g_lock);
    g_extra_seats[seat - 1].left = left;
    g_extra_seats[seat - 1].right = right;
    g_extra_seats[seat - 1].rumble_last = vidaa_time();
    g_extra_seats[seat - 1].rumble_active = true;
    haptic_reset(&g_extra_seats[seat - 1].acc);
    pthread_mutex_unlock(&g_lock);
}
static void seat_triggers(unsigned seat, const TriggerEffects *effects, void *token) {
    if (token == attempt_token() && !atomic_load(&g_stopping)) dualsense_trigger_slot(seat, effects);
}
static void seat_lightbar(unsigned seat, uint8_t r, uint8_t g, uint8_t b, void *token) {
    if (token == attempt_token() && !atomic_load(&g_stopping)) dualsense_lightbar_slot(seat, r, g, b);
}
static void seat_player_leds(unsigned seat, uint8_t player, void *token) {
    if (token == attempt_token() && !atomic_load(&g_stopping)) dualsense_player_leds_slot(seat, player);
}

static unsigned g_pace_start, g_pace_delay;
static VidaaPacer g_pacer;
static bool g_pace_auto;

/* Publish Auto and its limit together, including during a live switch. */
static unsigned delay_limit(unsigned command) {
    return command == AUTO_DELAY_COMMAND ? quality_delay((VideoQuality){.smoothing=QUALITY_AUTO}) : command;
}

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
    unsigned previous = delay_limit(atomic_exchange(&g_delay_command, ms));
    /* Keep audio on the measured video lead while a larger buffer fills. */
    if (!previous || g_video.delay < previous)
        atomic_store(&g_av_delay, g_video.automatic ? 150u : g_video.delay);
}

/* Bound cancellation latency even if the user switches from 200 ms to off.
 * Never hold a shared lock across a sleep. */
static bool playout_wait(uint32_t due, unsigned limit) {
    for (;;) {
        if (atomic_load(&g_stopping)) return false;
        int32_t ms = (int32_t)(due - vidaa_time());
        if (ms <= 0 || ms > (int32_t)limit + 34 ||
            delay_limit(atomic_load(&g_delay_command)) < limit) return true;
        struct timespec nap = {.tv_nsec = (long)(ms > 5 ? 5 : ms) * 1000000};
        nanosleep(&nap, NULL);
    }
}

static uint32_t pace(uint32_t arrival) {
    unsigned command = atomic_load(&g_delay_command);
    unsigned delay = delay_limit(command);
    bool automatic = command == AUTO_DELAY_COMMAND;
    if (g_pace_delay != delay || g_pace_auto != automatic) {
        if (g_pace_delay && delay >= g_pace_delay && g_pacer.started) {
            vidaa_pacer_retarget(&g_pacer, delay, automatic);
        } else {
            g_pacer = (VidaaPacer){0};
            g_pace_start = arrival;
        }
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
    return delay_limit(atomic_load(&g_delay_command)) >= delay ? due : vidaa_time();
}

static void pcm(const int16_t *samples, size_t frames) {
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
        CoreAudioFormat header;
        if (len != sizeof header) return;
        memcpy(&header, bytes, len);
        g_audio_clock = (AudioClock){.rate = header.rate, .frames = header.frames};
        if (g_decoder) opus_decoder_destroy(g_decoder);
        g_decoder = NULL;
        g_raw_pcm = header.raw_pcm;
        g_stereo = header.channels == 2 && header.rate == 48000;
        if (g_stereo && !g_raw_pcm) {
            int error = OPUS_OK;
            g_decoder = opus_decoder_create(48000, 2, &error);
            if (error != OPUS_OK) g_stereo = false;
        }
        return;
    }
    unsigned limit = delay_limit(atomic_load(&g_delay_command));
    unsigned delay = atomic_load(&g_av_delay);
    if (delay > limit) delay = limit;
    int buffered = media_pcm_delay();
    uint32_t now = vidaa_time();
    /* A burst can suddenly lower the video reserve. The running PCM clock
     * follows it by 1 ms/block. Keep its grace only while it can still play
     * on time, never across a manual reduction or an empty output buffer. */
    unsigned reserve = delay;
    if (buffered > 0 && g_audio_clock.started && g_audio_clock.limit == limit &&
        g_audio_clock.delay > reserve && (int32_t)(now - g_audio_clock.next) <= 1)
        reserve = g_audio_clock.delay;
    if (buffered >= 0 && (int32_t)(now - arrival) > (int32_t)reserve + 60) {
        g_audio_clock.started = false;
        pthread_mutex_lock(&g_lock);
        ++g_video.audio_skips;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (!playout_wait(audio_due(&g_audio_clock, arrival, now, delay, limit, buffered), limit)) return;
    if (g_raw_pcm && len % 4 == 0) {
        pcm((const int16_t *)bytes, len / 4);
    } else if (g_decoder && len <= INT32_MAX) {
        int16_t samples[5760 * 2];
        int frames = opus_decode(g_decoder, bytes, (opus_int32)len, samples, 5760, 0);
        if (frames > 0) pcm(samples, (size_t)frames);
        else { pthread_mutex_lock(&g_lock); ++g_video.audio_errors; pthread_mutex_unlock(&g_lock); }
    }
}

static CoreAudioFormat g_header;
static bool g_audio_pending;

static void audio_header(CoreAudioFormat h, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    g_header = h;
    g_audio_pending = !hotaru_queue_audio(g_queue, VIDAA_AUDIO_HEADER, &h, sizeof h);
}
static bool audio_frame(const uint8_t *buf, size_t len, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return false;
    if (len) {
        uint32_t now = vidaa_time();
        pthread_mutex_lock(&g_lock);
        ++g_peaks.sound_blocks;
        if (g_had_sound && now - g_last_sound > g_peaks.sound_gap_ms) {
            g_peaks.sound_gap_ms = now - g_last_sound;
            g_peaks.sound_at = now;
        }
        g_had_sound = true;
        g_last_sound = now;
        pthread_mutex_unlock(&g_lock);
    }
    if (g_audio_pending) {
        if (!hotaru_queue_audio(g_queue, VIDAA_AUDIO_HEADER, &g_header, sizeof g_header)) return false;
        g_audio_pending = false;
    }
    return !len || hotaru_queue_audio(g_queue, VIDAA_AUDIO_FRAME, buf, len);
}

/* A rejection may happen on either side of the queue. An IDR already
 * queued before that failure cannot acknowledge recovery from it. */
static atomic_uint g_requested_epoch, g_accepted_epoch;
/* MI counts FRAME_SHOWN asynchronously. Snapshot that counter alongside each
 * rejection to preserve the order of both event types across UI polls. */
typedef struct { unsigned shown; uint16_t frame; } VideoRejection;
enum { REJECTION_LIMIT = 64 };
static VideoRejection g_rejections[REJECTION_LIMIT];
static unsigned g_rejection_count, g_reported_shown;
static atomic_uint g_software_shown;
static uint32_t g_last_idr;
static bool g_idr_attempted;
static unsigned g_idr_epoch, g_idr_tries;
static unsigned g_drops;
typedef struct { size_t size; uint8_t bytes[65536]; } PendingHeader;
static PendingHeader g_rx_header, g_output_header; /* one owner per queue endpoint */

static void recover(void) { atomic_fetch_add(&g_requested_epoch, 1); }

static void display_changed(bool blocked, void *token) {
    if (token != attempt_token() || atomic_load(&g_stopping)) return;
    if (!blocked && atomic_load(&g_blocked)) {
        atomic_store(&g_last_video, vidaa_time());
        recover();
    }
    atomic_store(&g_blocked, blocked);
}

bool remote_display_blocked(void) { return g_active && atomic_load(&g_blocked); }

static unsigned shown_count(void) {
    return g_video.software ? atomic_load(&g_software_shown) : media_shown();
}

void remote_software_presented(void) {
    if (g_active && g_live && !g_headless_rest && g_video.software)
        atomic_fetch_add(&g_software_shown, 1);
}

static void report_shown(unsigned shown) {
    while (g_reported_shown != shown) {
        ++g_reported_shown;
        core_video_presented();
    }
}

static void sync_video_feedback(void) {
    VideoRejection pending[REJECTION_LIMIT];
    pthread_mutex_lock(&g_lock);
    unsigned n = g_rejection_count;
    memcpy(pending, g_rejections, n * sizeof *pending);
    g_rejection_count = 0;
    unsigned shown = shown_count();
    pthread_mutex_unlock(&g_lock);
    for (unsigned i = 0; i < n; ++i) {
        report_shown(pending[i].shown);
        core_video_rejected(pending[i].frame, -1);
    }
    report_shown(shown);
}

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
    bool queued = core_request_idr();
    lanlog_video(now, TRACE_LOCAL_IDR, 0, queued);
    if (queued) ++g_video.idr_requests;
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

static bool video_frame(const uint8_t *buf, size_t len, int32_t lost, bool repaired,
                        uint16_t frame, void *token) {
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
            if (gap > g_peaks.gap_ms) g_peaks.frame_at = now;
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
        if (!hotaru_queue_video(g_queue, g_rx_header.bytes, g_rx_header.size, epoch, frame)) {
            lanlog_video(vidaa_time(), TRACE_QUEUE_FULL, frame, 1);
            if (header) remember_header(&g_rx_header, buf, len);
            return false;
        }
        g_rx_header.size = 0;
    }
    if (hotaru_queue_video(g_queue, buf, len, epoch, frame)) return true;
    lanlog_video(vidaa_time(), TRACE_QUEUE_FULL, frame, header);
    if (header) remember_header(&g_rx_header, buf, len);
    return false;
}

static int output_video(const uint8_t *bytes, size_t len, uint32_t due, bool picture) {
    if (g_video.software) return software_decode(bytes, len);
    return media_video(bytes, len, due, picture) ? 1 : -1;
}

static void play_video(const uint8_t *bytes, size_t len, uint32_t arrival, unsigned epoch, uint16_t frame) {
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
    if (info.picture && result)
        lanlog_video(begin, result > 0 ? TRACE_SUBMIT : TRACE_DECODE_ERROR, frame, end - begin);
    pthread_mutex_lock(&g_lock);
    record_time(&g_video.queue_ms, &g_peaks.queue_ms, waited);
    record_time(&g_video.push_ms, &g_peaks.push_ms, end - begin);
    if (result > 0) ++g_video.samples;
    bool overflow = false;
    if (result < 0) {
        ++g_video.errors;
        if (info.picture) {
            overflow = g_rejection_count == REJECTION_LIMIT;
            if (!overflow) g_rejections[g_rejection_count++] = (VideoRejection){shown_count(), frame};
        }
    }
    if (result > 0 && info.picture) {
        ++g_peaks.submitted;
        if (g_had_submit) {
            uint32_t gap = begin - g_last_submit;
            if (gap > g_peaks.output_gap_ms) g_peaks.submit_at = begin;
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
        if (++g_drops >= 12 || overflow) publish(g_media_token, VIDEO_FAIL);
    } else if (info.picture) {
        if (result > 0) {
            atomic_store(&g_last_video, end);
        }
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
    if (g_decoder) opus_decoder_destroy(g_decoder);
    g_decoder = NULL;
    if (g_video.software) software_close();
    media_close();
    if (!g_video.software && *media_error()) {
        snprintf(g_video.hardware, sizeof g_video.hardware, "%.26s", media_error());
        g_retry_software = g_video.codec == STREAM_AVC;
    }
}

static Result connect_impl(const Pair *p, VideoQuality quality, bool force_wan) {
    remote_cleanup();
    if (g_releasing) {
        strcpy(g_close.snapshot.failure, "Decoder closing");
        return OUTPUT_BUSY;
    }
    bool use_wan = force_wan || g_route == ROUTE_INTERNET;
    if (g_registering || g_active || (!use_wan && !vidaa_private(p->ip)) || !quality_valid(quality)) return IO_ERROR;
    if (memcmp(&quality, &g_requested_quality, sizeof quality)) g_retry_software = false;
    g_requested_quality = quality;
    /* PS4 Remote Play only supports H.264. Clamp before opening the decoder. */
    if (g_ps4) quality.codec = STREAM_AVC;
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
    g_stereo = g_live = g_wait_pin = g_raw_pcm = g_headless_rest = false;
    for (unsigned s = 0; s < VIDAA_MAX_PADS; ++s) dualsense_reset_slot(s);
    reset_extra_seats();
    g_stopping = g_mismatch = g_blocked = false;
    g_drops = g_partial_kib = g_pace_delay = 0;
    g_had_rx = g_audio_pending = g_idr_attempted = false;
    g_had_submit = false;
    g_audio_clock = (AudioClock){0};
    g_rx_header.size = g_output_header.size = 0;
    g_requested_epoch = g_accepted_epoch = 0;
    g_software_shown = 0;
    g_rejection_count = 0;
    g_reported_shown = shown_count();
    g_idr_epoch = g_idr_tries = 0;
    g_delay_command = quality_delay_command(g_requested_quality);
    g_av_delay = g_video.automatic ? 150u : g_video.delay;
    g_pace_auto = false;
    memset(&g_rumble, 0, sizeof g_rumble);
    g_previous_units = 0;
    g_peaks = (VideoWindow){0};
    g_connect_at = vidaa_time();
    void *token = begin_attempt();
    g_media_token = token;
    g_queue = hotaru_queue_start(play_video, play_audio);
    if (!g_queue) {
        strcpy(g_video.failure, "Queue");
        release_media();
        return VIDEO_FAIL;
    }
    g_had_sound = false;
    g_connect_pair = *p;
    g_wan_tried = use_wan;
    CoreCallbacks stream = callbacks;
    LanlogState logging = lanlog_state();
    stream.measure_lan = !use_wan && (logging == LOG_ACTIVE || logging == LOG_CONNECTING);
    lanlog_capture(stream.measure_lan);
    if (stream.measure_lan) stream.trace = lanlog_video;
    Result started = use_wan
        ? core_start_wan(p, height, fps, mbps, quality.codec, &callbacks, token)
        : core_start(p, height, fps, mbps, quality.codec, &stream, token);
    if (started != WAIT) {
        lanlog_capture_end(vidaa_time());
        strcpy(g_video.failure, "Session start");
        release_media();
        return started;
    }
    g_active = true;
    return WAIT;
}

Result remote_connect(const Pair *p, VideoQuality quality) { return connect_impl(p, quality, false); }
Result remote_connect_wan(const Pair *p, VideoQuality quality) { return connect_impl(p, quality, true); }

Result remote_rest_console(const Pair *p) {
    remote_cleanup();
    if (g_releasing) return OUTPUT_BUSY;
    if (g_registering || g_active || !vidaa_private(p->ip)) return IO_ERROR;
    g_live = g_wait_pin = false;
    g_headless_rest = true;
    atomic_store(&g_stopping, false);
    atomic_store(&g_blocked, false);
    g_connect_at = vidaa_time();
    void *token = begin_attempt();
    g_media_token = token;
    Result started = core_rest_start(p, &callbacks, token);
    if (started != WAIT) {
        g_headless_rest = false;
        return started;
    }
    g_active = true;
    return WAIT;
}

Result remote_poll(Pair *target) {
    Result r = next_result();
    uint32_t now = vidaa_time();
    if (r == PAIRED) *target = g_new;
    if (r == LIVE && g_headless_rest) {
        g_wait_pin = false;
        return core_rest() ? WAIT : REQUEST_FAILED;
    }
    if (r == LIVE) {
        g_live = true;
        g_wait_pin = false;
        /* A refusal before this point must not consume the software retry. */
        if (g_video.software) g_retry_software = false;
        atomic_store(&g_last_video, now);
        close_window(now, true);
    } else if (g_route == ROUTE_AUTO && !g_wan_tried && !g_live && !g_headless_rest &&
               (r == RP_TIMEOUT || r == REQUEST_FAILED) && remote_wan_ready(&g_connect_pair)) {
        lanlog_capture(false);
        core_stop();
        g_wan_tried = true;
        g_connect_at = now;
        void *token = begin_attempt();
        g_media_token = token;
        Result started = core_start_wan(&g_connect_pair, g_video.height, g_video.fps, g_video.mbps,
                                         g_video.codec, &callbacks, token);
        if (started != WAIT) {
            strcpy(g_video.failure, "WAN start");
            remote_stop();
        }
        return started;
    } else if (r == LOGIN_PIN || r == BAD_LOGIN_PIN) {
        g_wait_pin = true;
    } else if (r == VIDEO_FAIL && !g_headless_rest) {
        if (atomic_load(&g_mismatch)) strcpy(g_video.failure, "codec mismatch");
        else if (g_video.software) strcpy(g_video.failure, "H.264 decode");
    }
    if (r != WAIT || !g_active) return r;
    if (g_headless_rest) return !g_wait_pin && now - g_connect_at >= 15000 ? RP_TIMEOUT : WAIT;
    if (!g_live) return !g_wait_pin && now - g_connect_at >= 30000 ? RP_TIMEOUT : WAIT;
    if (core_connecting()) return WAIT;
    close_window(now, false);
    sync_video_feedback();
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

static bool pick_secondary_account(unsigned seat, uint8_t out[8]) {
    if (seat == 1) {
        pthread_mutex_lock(&g_lock);
        bool assigned = g_second_manual;
        if (assigned) memcpy(out, g_second_account, 8);
        pthread_mutex_unlock(&g_lock);
        if (assigned) return true;
    }
    CoreUserEntry users[16];
    size_t n = core_list_users(NULL, users, 16);
    bool found = false;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < n; ++i) {
        if (!memcmp(users[i].account, g_connect_pair.account, 8)) continue;
        if (g_second_manual && !memcmp(users[i].account, g_second_account, 8)) continue;
        bool used = false;
        for (unsigned s = 0; s < VIDAA_MAX_PADS - 1; ++s)
            if (g_extra_seats[s].active && g_extra_seats[s].has_account &&
                !memcmp(g_extra_seats[s].account, users[i].account, 8)) { used = true; break; }
        if (!used) {
            memcpy(out, users[i].account, 8);
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

static void leave_seat(unsigned seat, bool cancelled) {
    ExtraSeat *s = &g_extra_seats[seat - 1];
    pthread_mutex_lock(&g_lock);
    bool remove = s->active || s->remove_pending;
    *s = (ExtraSeat){.cancelled = cancelled};
    pthread_mutex_unlock(&g_lock);
    if (!remove) return;
    if (!core_seat_remove(seat)) {
        pthread_mutex_lock(&g_lock);
        s->remove_pending = true;
        pthread_mutex_unlock(&g_lock);
    }
    dualsense_play_slot(seat, false, false);
    pad_slot_rumble(seat, 0, 0);
}

/* Called on the input thread. A preview never reaches this function.
 * Wait for the next physical pad poll to rejoin after an explicit change. */
bool remote_select_second(const uint8_t *account) {
    if (!g_live || g_ps4 || atomic_load(&g_stopping) ||
        (account && !memcmp(account, g_connect_pair.account, 8))) return false;
    pthread_mutex_lock(&g_lock);
    for (unsigned i = 1; account && i < VIDAA_MAX_PADS-1; ++i) {
        const ExtraSeat *s = &g_extra_seats[i];
        if (s->active && s->has_account && !memcmp(s->account, account, 8)) {
            pthread_mutex_unlock(&g_lock);
            return false;
        }
    }
    const ExtraSeat *second = &g_extra_seats[0];
    bool keep = account && second->active && second->has_account && !memcmp(account, second->account, 8);
    bool changed = g_second_manual != (account != NULL) ||
                   (account && memcmp(account, g_second_account, 8));
    g_second_manual = account != NULL;
    if (account) memcpy(g_second_account, account, 8);
    else memset(g_second_account, 0, 8);
    pthread_mutex_unlock(&g_lock);
    if (changed && !keep) leave_seat(1, false);
    if (account) g_wait_for_press &= ~(1u << 1);
    return true;
}

bool remote_go_home(void) {
    return g_live && !g_headless_rest && !atomic_load(&g_stopping) && core_go_home();
}

void remote_wait_for_extra_input(void) {
    if (!g_live || g_ps4 || g_headless_rest) return;
    g_wait_for_press = ((1u << VIDAA_MAX_PADS) - 1u) & ~1u;
    g_released = 0;
}

static void join_seat(unsigned seat, uint32_t now) {
    ExtraSeat *s = &g_extra_seats[seat - 1];
    uint8_t account[8];
    if (!g_ps4 && !pick_secondary_account(seat, account)) {
        pthread_mutex_lock(&g_lock);
        s->needs_account = true;
        s->retry_at = now + 5000u;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    dualsense_reset_slot(seat);
    /* add_player only queues a request. Publish the reservation first so
     * even a refusal delivered before the call returns wins. */
    pthread_mutex_lock(&g_lock);
    *s = (ExtraSeat){.active = true, .has_account = !g_ps4};
    if (!g_ps4) memcpy(s->account, account, sizeof account);
    pthread_mutex_unlock(&g_lock);
    if (!core_seat_add(seat, pad_slot_is_dualsense(seat), g_ps4 ? NULL : account)) {
        pthread_mutex_lock(&g_lock);
        *s = (ExtraSeat){.retry_at = now + 5000u};
        pthread_mutex_unlock(&g_lock);
    }
}

static VidaaPad filter_input(VidaaPad pad, bool touch_off) {
    if (touch_off) {
        pad.touch_down = false;
        pad.touch_x = pad.touch_y = 0;
        pad.buttons &= ~VIDAA_PAD_TOUCH;
    }
    return pad;
}

static void sync_extra_seats(bool playing, bool touch_off) {
    if (!g_live) return;
    uint32_t now = vidaa_time();
    for (unsigned seat = 1; seat < VIDAA_MAX_PADS; ++seat) {
        ExtraSeat *s = &g_extra_seats[seat - 1];
        pthread_mutex_lock(&g_lock);
        bool active = s->active, joined = s->joined, cancelled = s->cancelled;
        bool remove_pending = s->remove_pending;
        bool tracked = active || remove_pending || cancelled || s->needs_account || s->retry_at;
        bool retry_later = s->retry_at && (int32_t)(now - s->retry_at) < 0;
        pthread_mutex_unlock(&g_lock);
        if (!playing) {
            if (active) core_input_seat(seat, &(VidaaPad){0});
            continue;
        }
        VidaaPad pad;
        if (!pad_slot_poll(seat, &pad)) {
            g_last_controls[seat] = 0;
            g_released |= 1u << seat;
            if (tracked) leave_seat(seat, false);
            continue;
        }
        if (!active && (g_wait_for_press & (1u << seat))) {
            if (!pad.buttons) g_released |= 1u << seat;
            if (!pad.buttons || !(g_released & (1u << seat))) continue;
            g_wait_for_press &= ~(1u << seat);
        }
        if (remove_pending) {
            leave_seat(seat, cancelled);
            continue;
        }
        dualsense_play_slot(seat, joined, g_rumble_enabled);
        if (!active) {
            if (!cancelled && !retry_later) join_seat(seat, now);
            continue;
        }
        if (!joined) continue;
        pad = filter_input(pad, touch_off);
        core_input_seat(seat, &pad);
        observe_input(seat, &pad);
        uint8_t l = 0, r = 0;
        if (!g_rumble_enabled || dualsense_status_slot(seat).hd) pad_slot_rumble(seat, 0, 0);
        else if (remote_seat_rumble(seat, &l, &r)) pad_slot_rumble(seat, l, r);
    }
}

bool remote_seat_needs_account(void) {
    bool needed = false;
    pthread_mutex_lock(&g_lock);
    for (unsigned s = 0; s < VIDAA_MAX_PADS - 1; ++s)
        needed |= g_extra_seats[s].needs_account;
    pthread_mutex_unlock(&g_lock);
    return needed;
}
unsigned remote_seat_passcode_needed(bool *rejected) {
    pthread_mutex_lock(&g_lock);
    unsigned out = 0;
    bool rej = false;
    for (unsigned s = 0; s < VIDAA_MAX_PADS - 1; ++s) {
        if (g_extra_seats[s].passcode_needed) {
            out = s + 1;
            rej = g_extra_seats[s].passcode_rejected;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (rejected) *rejected = rej;
    return out;
}
void remote_seat_login(unsigned seat, const char *pin) {
    if (!g_active || g_headless_rest || !pin || !seat || seat >= VIDAA_MAX_PADS) return;
    ExtraSeat *s = &g_extra_seats[seat - 1];
    pthread_mutex_lock(&g_lock);
    bool waiting = s->active && s->passcode_needed;
    s->passcode_needed = s->passcode_rejected = false;
    pthread_mutex_unlock(&g_lock);
    if (waiting) core_seat_pin(seat, pin);
}
void remote_seat_cancel(unsigned seat) {
    /* Back and timeout opt this controller out until it disconnects or a
     * fresh session starts. A delayed seat-left event cannot re-arm it. */
    if (g_active && !g_headless_rest && seat && seat < VIDAA_MAX_PADS)
        leave_seat(seat, true);
}
int remote_nat_type(void) { return core_nat_type(); }
bool remote_save_home_user(const uint8_t account[8], const char *name) {
    return account && core_save_home_user(NULL, account, name);
}
size_t remote_user_count(void) {
    CoreUserEntry users[16];
    return core_list_users(NULL, users, 16);
}
bool remote_psn_qr_start(void) { return core_psn_qr_start(); }
int remote_psn_qr_poll(char url[768], char user_code[16], uint8_t account[8]) {
    CoreQrStatus st;
    CoreQrStep step = core_psn_qr_poll(&st);
    if (url && st.url[0]) snprintf(url, 768, "%s", st.url);
    if (user_code && st.user_code[0]) snprintf(user_code, 16, "%s", st.user_code);
    if (account && step == CORE_QR_SIGNED_IN) memcpy(account, st.account, 8);
    return (int)step;
}
void remote_psn_qr_cancel(void) { core_psn_qr_cancel(); }

void remote_pad(const VidaaPad *p, bool touch_off) {
    if (!g_active || g_headless_rest) return;
    VidaaPad input = p ? filter_input(*p, touch_off) : (VidaaPad){0};
    core_input(&input);
    if (g_live && p) observe_input(0, &input);
    sync_extra_seats(p != NULL, touch_off);
}
bool remote_seat_rumble(unsigned seat, uint8_t *left, uint8_t *right) {
    if (seat == 0) return remote_rumble(left, right);
    if (!g_active || seat >= VIDAA_MAX_PADS || !left || !right) return false;
    uint32_t now = vidaa_time();
    pthread_mutex_lock(&g_lock);
    if (g_extra_seats[seat - 1].rumble_active && (int32_t)(now - g_extra_seats[seat - 1].rumble_last) >= 120) {
        haptic_reset(&g_extra_seats[seat - 1].acc);
        g_extra_seats[seat - 1].rumble_active = false;
        g_extra_seats[seat - 1].left = g_extra_seats[seat - 1].right = 0;
    }
    bool changed = g_extra_seats[seat - 1].sent_left != g_extra_seats[seat - 1].left ||
                   g_extra_seats[seat - 1].sent_right != g_extra_seats[seat - 1].right ||
                   ((g_extra_seats[seat - 1].left || g_extra_seats[seat - 1].right) &&
                    (int32_t)(now - g_extra_seats[seat - 1].rumble_sent) >= 100);
    if (changed) {
        *left = g_extra_seats[seat - 1].sent_left = g_extra_seats[seat - 1].left;
        *right = g_extra_seats[seat - 1].sent_right = g_extra_seats[seat - 1].right;
        g_extra_seats[seat - 1].rumble_sent = now;
    }
    pthread_mutex_unlock(&g_lock);
    return changed;
}
unsigned remote_seat_count(void) {
    if (!g_active || g_headless_rest) return 0;
    return core_seat_count();
}
size_t remote_list_consoles(SavedConsoleInfo *out, size_t max) {
    if (!out || !max) return 0;
    CoreConsoleEntry entries[VIDAA_MAX_CONSOLES];
    size_t limit = max < VIDAA_MAX_CONSOLES ? max : VIDAA_MAX_CONSOLES;
    size_t n = core_list_consoles(NULL, entries, limit);
    for (size_t i = 0; i < n; ++i) {
        out[i].pair = entries[i].pair;
        out[i].ps4 = entries[i].ps4;
        snprintf(out[i].name, sizeof out[i].name, "%s", entries[i].name);
        snprintf(out[i].user, sizeof out[i].user, "%s", entries[i].user);
    }
    return n;
}
bool remote_save_console(const Pair *pair, bool ps4, const char *name) {
    if (!pair) return false;
    CoreConsoleEntry entry = {.pair = *pair, .ps4 = ps4};
    if (name && *name) snprintf(entry.name, sizeof entry.name, "%s", name);
    return core_save_console(NULL, &entry);
}
bool remote_remove_console(const Pair *pair) {
    return pair && core_remove_console(NULL, pair->account, pair->mac);
}
bool remote_update_console_address(const Pair *pair, bool ps4) {
    return pair && vidaa_private(pair->ip) && core_update_console_address(pair, ps4);
}
bool remote_has_psn_session(void) { return core_has_psn_session(NULL); }
bool remote_sign_out_all(void) {
    return !g_active && !g_registering && !g_releasing && core_sign_out_all(NULL);
}

bool remote_rest(void) { return g_active && g_live && core_rest(); }

void remote_login(const char *pin) {
    if (!g_active) return;
    g_wait_pin = false;
    g_connect_at = vidaa_time();
    core_pin(pin);
}

static void triggers(const TriggerEffects *effects, void *token) { seat_triggers(0, effects, token); }
static void lightbar(uint8_t r, uint8_t g, uint8_t b, void *token) { seat_lightbar(0, r, g, b, token); }
static void player_leds(uint8_t player, void *token) { seat_player_leds(0, player, token); }

static const CoreCallbacks callbacks = {
    .paired = registered, .event = event, .video = video_frame, .gap = gap,
    .format = audio_header, .audio = audio_frame, .haptics = haptics,
    .rumble = rumble, .triggers = triggers, .lightbar = lightbar,
    .player_leds = player_leds, .blocked = display_changed,
    .seat_event = seat_event, .seat_haptics = seat_haptics, .seat_rumble = seat_rumble,
    .seat_triggers = seat_triggers, .seat_lightbar = seat_lightbar, .seat_player_leds = seat_player_leds,
};

static void *close_attempt(void *unused) {
    (void)unused;
    /* remove_player empties the local seat immediately but queues the wire
     * request. Give the session thread a bounded opportunity to send it
     * before leave() cancels the link. This is not a console logout ACK. */
    if (g_close.leaving_players)
        nanosleep(&(struct timespec){.tv_nsec = 100000000}, NULL);
    core_stop();
    if (!g_close.registration && !g_close.headless) release_media();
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
    lanlog_capture_end(vidaa_time());
    g_close.snapshot = remote_video_status();
    atomic_store(&g_stopping, true);
    begin_attempt();
    g_close.leaving_players = false;
    if (g_live && !g_headless_rest) {
        core_input(&(VidaaPad){0});
        for (unsigned seat = 1; seat < VIDAA_MAX_PADS; ++seat) {
            pthread_mutex_lock(&g_lock);
            ExtraSeat *s = &g_extra_seats[seat-1];
            bool held = s->active || s->remove_pending;
            pthread_mutex_unlock(&g_lock);
            if (!held) continue;
            core_input_seat(seat, &(VidaaPad){0});
            if (core_seat_remove(seat)) g_close.leaving_players = true;
            pad_slot_rumble(seat, 0, 0);
        }
    }
    for (unsigned s = 0; s < VIDAA_MAX_PADS; ++s) dualsense_play_slot(s, false, false);
    reset_extra_seats();
    g_close.registration = g_registering;
    g_close.headless = g_headless_rest;
    g_close.started = false;
    atomic_store(&g_close.done, false);
    g_active = g_live = g_registering = g_headless_rest = false;
    g_releasing = true;
    remote_cleanup();
}
