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

static ChiakiLog g_log;
static ChiakiRegist g_reg;
static ChiakiSession g_session;
static ChiakiOpusDecoder g_decoder;
static ChiakiAudioSink g_sink;
static VidaaMediaQueue *g_queue;
static bool g_registering, g_active, g_stereo;
static Pair g_new;
static atomic_int g_result;
static atomic_uint g_last_video;
static unsigned g_drops;
static bool g_live;
static VideoStatus g_video;
static bool g_retry_software;
static VideoQuality g_requested_quality;
static atomic_uint g_samples, g_errors, g_audio;
static atomic_int g_quit;
static atomic_uint g_received, g_lost, g_repaired, g_gap, g_push_ms, g_restarts;
static atomic_uint g_stream, g_kib, g_fec, g_idr;
static atomic_bool g_mismatch;
static unsigned g_partial_kib;
static uint32_t g_last_rx, g_pace_start;
static bool g_had_rx, g_pace_started;
static pacer_t g_pacer;

static void record_max(atomic_uint *field, unsigned value) {
    if (value > atomic_load(field)) atomic_store(field, value);
}

static void video_stats(VideoStatus *status) {
    status->samples = atomic_load(&g_samples);
    status->errors = atomic_load(&g_errors);
    status->audio = atomic_load(&g_audio);
    status->quit = atomic_load(&g_quit);
    status->received = atomic_load(&g_received);
    status->stream = atomic_load(&g_stream);
    status->kib = atomic_load(&g_kib);
    status->fec_failures = atomic_load(&g_fec);
    status->idr_pending = atomic_load(&g_idr);
    status->lost = atomic_load(&g_lost);
    status->repaired = atomic_load(&g_repaired);
    status->gap_ms = atomic_load(&g_gap);
    status->push_ms = atomic_load(&g_push_ms);
    status->paced_restarts = atomic_load(&g_restarts);
    status->shown = status->software ? 0 : media_shown();
    hotaru_queue_stats(g_queue, &status->queue_drops, &status->queue_peak);
}

VideoStatus remote_video_status(void) {
    VideoStatus status = g_video;
    if (g_active) video_stats(&status);
    return status;
}

bool remote_init(void) {
    chiaki_log_init(&g_log, 0, NULL, NULL);
    return chiaki_lib_init() == CHIAKI_ERR_SUCCESS;
}

static void registered(ChiakiRegistEvent *e, void *unused) {
    (void)unused;
    const ChiakiRegisteredHost *h = e->registered_host;
    if (e->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && h && chiaki_target_is_ps5(h->target) &&
        memcmp(h->server_mac, (uint8_t[6]){0}, 6)) {
        memcpy(g_new.registration, h->rp_regist_key, sizeof g_new.registration);
        memcpy(g_new.key, h->rp_key, sizeof g_new.key);
        memcpy(g_new.mac, h->server_mac, sizeof g_new.mac);
        atomic_store(&g_result, PAIRED);
    } else atomic_store(&g_result, DENIED);
}

bool remote_link(const Pair *p, uint32_t pin) {
    if (g_registering || g_active || !vidaa_private(p->ip) || pin > 99999999) return false;
    g_new = *p;
    ChiakiRegistInfo info = {.host = g_new.ip, .pin = pin, .target = CHIAKI_TARGET_PS5_1};
    memcpy(info.psn_account_id, p->account, sizeof p->account);
    atomic_store(&g_result, WAIT);
    g_registering = chiaki_regist_start(&g_reg, &g_log, &info, registered, NULL) == CHIAKI_ERR_SUCCESS;
    return g_registering;
}

bool remote_wake(const Pair *p) {
    if (!vidaa_private(p->ip) || g_active || g_registering) return false;
    char hex[17] = {0}, *end;
    memcpy(hex, p->registration, sizeof p->registration);
    errno = 0;
    uint64_t credential = strtoull(hex, &end, 16);
    if (errno || !credential || *end) return false;
    return chiaki_discovery_wakeup(&g_log, NULL, p->ip, credential, true) == CHIAKI_ERR_SUCCESS;
}

static void event(ChiakiEvent *e, void *unused) {
    (void)unused;
    if (e->type == CHIAKI_EVENT_VIDEO_FEC_FAILURE) {
        ++g_fec;
        /* libchiaki also sets this flag when already waiting for an IDR. */
        if (e->video_fec_failure.idr_request_sent) ++g_idr;
    }
    if (e->type == CHIAKI_EVENT_QUIT) {
        atomic_store(&g_quit, (int)e->quit.reason);
        /* Hotaru f8db54b. UNKNOWN covers both a timeout and an unmapped refusal from the console. */
        Result result = e->quit.reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN
                        ? REQUEST_FAILED : DISCONNECTED;
        atomic_store(&g_result, result);
    }
    if (e->type == CHIAKI_EVENT_LOGIN_PIN_REQUEST)
        atomic_store(&g_result, e->login_pin_request.pin_incorrect ? BAD_LOGIN_PIN : LOGIN_PIN);
    if (e->type == CHIAKI_EVENT_CONNECTED) atomic_store(&g_result, LIVE);
}

static void format(uint32_t channels, uint32_t rate, void *unused) {
    (void)unused;
    g_stereo = channels == 2 && rate == 48000;
}

static void pcm(int16_t *samples, size_t frames, void *unused) {
    (void)unused;
    if (g_stereo && media_audio(samples, frames)) ++g_audio;
}

static void play_audio(VidaaAudioType type, uint8_t *bytes, size_t len) {
    if (type == VIDAA_AUDIO_HEADER) {
        ChiakiAudioHeader header;
        if (len != sizeof header) return;
        memcpy(&header, bytes, len);
        g_sink.header_cb(&header, g_sink.user);
    } else g_sink.frame_cb(bytes, len, g_sink.user);
}

/* libchiaki sends parameter sets separately on each profile change. Inspect
 * layer zero Annex B headers without modifying the data passed to MI. Main 10
 * is an SPS profile, not proof that the panel switched to HDR. */
static bool has_picture(const uint8_t *bytes, size_t len, bool hevc, unsigned *stream) {
    for (size_t i = 3; i < len; ++i) {
        if (bytes[i-3] || bytes[i-2] || bytes[i-1] != 1 || (bytes[i] & 0x80)) continue;
        unsigned nal = bytes[i];
        bool hevc_header = len-i >= 2 && !(nal & 1) && (bytes[i+1] & 0xf8) == 0 && (bytes[i+1] & 7);
        if (stream) {
            if (nal == 0x67) *stream = VIDEO_AVC;
            if (hevc_header && nal == 0x40) *stream = VIDEO_HEVC;
            /* SPS starts with one byte before general_profile_space/tier/idc. */
            if (hevc_header && nal == 0x42 && len-i >= 4)
                *stream = (bytes[i+3] & 31) == 2 ? VIDEO_MAIN10 : VIDEO_HEVC;
        }
        if (hevc ? hevc_header && (nal >> 1) <= 31 : (nal & 31) >= 1 && (nal & 31) <= 5)
            return true;
    }
    return false;
}

static uint32_t pace(uint32_t arrival) {
    if (!g_video.delay) return arrival;
    if (!g_pace_started) {
        g_pace_started = true;
        g_pace_start = arrival;
    }
    double offset = (uint32_t)(arrival - g_pace_start) + 1.0;
    double target = pacer_schedule(&g_pacer, offset, 1000.0/g_video.fps, g_video.delay);
    atomic_store(&g_restarts, g_pacer.restarts);
    uint32_t due = g_pace_start + (uint32_t)(target - 1.0);
    int32_t wait = (int32_t)(due - vidaa_time());
    if (wait > 0 && wait <= (int32_t)g_video.delay) {
        struct timespec nap = {.tv_nsec = (long)wait * 1000000};
        nanosleep(&nap, NULL);
    }
    return due;
}

static void play_video(const uint8_t *bytes, size_t len, uint32_t arrival) {
    if (g_video.delay && has_picture(bytes, len, g_video.codec != STREAM_AVC, NULL)) arrival = pace(arrival);
    uint32_t begin = vidaa_time();
    int result = g_video.software ? software_decode(bytes, len) :
                 media_video(bytes, len, arrival) ? 1 : -1;
    record_max(&g_push_ms, vidaa_time() - begin);
    if (result > 0) {
        ++g_samples;
        atomic_store(&g_last_video, vidaa_time());
        g_drops = 0;
    } else if (result < 0) {
        ++g_errors;
        if (++g_drops >= 12) atomic_store(&g_result, VIDEO_FAIL);
    }
}

static void audio_header(ChiakiAudioHeader *h, void *user) {
    (void)user;
    hotaru_queue_audio(g_queue, VIDAA_AUDIO_HEADER, h, sizeof *h);
}
static void audio_frame(uint8_t *buf, size_t len, void *user) {
    (void)user;
    hotaru_queue_audio(g_queue, VIDAA_AUDIO_FRAME, buf, len);
}
static bool video_frame(uint8_t *buf, size_t len, int32_t lost, bool repaired, void *user) {
    (void)user;
    bool hevc = g_video.codec != STREAM_AVC;
    unsigned stream = VIDEO_UNKNOWN;
    bool picture = has_picture(buf, len, hevc, &stream);
    if (stream) {
        atomic_store(&g_stream, stream);
        if (hevc != (stream != VIDEO_AVC)) atomic_store(&g_mismatch, true);
    }
    if (atomic_load(&g_mismatch)) return false;
    g_partial_kib += len % 1024;
    atomic_fetch_add(&g_kib, (unsigned)(len / 1024) + g_partial_kib / 1024);
    g_partial_kib %= 1024;
    if (picture) {
        uint32_t now = vidaa_time();
        if (g_had_rx) record_max(&g_gap, now - g_last_rx);
        g_had_rx = true;
        g_last_rx = now;
        ++g_received;
        if (lost > 0) atomic_fetch_add(&g_lost, (unsigned)lost);
        if (repaired) ++g_repaired;
    }
    return hotaru_queue_video(g_queue, buf, len);
}

static void release_media(void) {
    video_stats(&g_video);
    hotaru_queue_stop(g_queue);
    g_video.samples = g_samples;
    g_video.errors = g_errors;
    g_video.audio = g_audio;
    g_video.quit = atomic_load(&g_quit);
    g_queue = NULL;
    chiaki_opus_decoder_fini(&g_decoder);
    if (g_video.software) software_close();
    media_close();
    if (!g_video.software && *media_error()) {
        snprintf(g_video.hardware, sizeof g_video.hardware, "%.26s", media_error());
        /* Switch on the next explicit Play request, never reconnect silently. */
        g_retry_software = g_video.codec == STREAM_AVC;
    }
}

Result remote_connect(const Pair *p, VideoQuality quality) {
    if (g_registering || g_active || !vidaa_private(p->ip) || !quality_valid(quality)) return IO_ERROR;
    if (memcmp(&quality, &g_requested_quality, sizeof quality)) g_retry_software = false;
    g_requested_quality = quality;
    unsigned height = quality_height(quality), fps = quality_fps(quality), mbps = quality_mbps(quality);
    if (g_retry_software) {
        g_retry_software = false;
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
    g_video.codec = quality.codec;
    if (*g_video.failure) return VIDEO_FAIL;
    if (g_video.software) {
        if (!software_open()) {
            strcpy(g_video.failure, "H.264 init");
            return VIDEO_FAIL;
        }
        media_open_audio();
    }
    g_stereo = g_live = false;
    g_samples = g_errors = g_audio = 0;
    atomic_store(&g_quit, 0);
    g_received = g_lost = g_repaired = g_gap = g_push_ms = g_restarts = 0;
    g_stream = VIDEO_UNKNOWN;
    g_partial_kib = g_kib = g_fec = g_idr = 0;
    g_mismatch = false;
    g_had_rx = g_pace_started = false;
    pacer_reset(&g_pacer);
    g_drops = 0;
    atomic_store(&g_result, WAIT);
    chiaki_opus_decoder_init(&g_decoder, &g_log);
    chiaki_opus_decoder_set_cb(&g_decoder, format, pcm, NULL);
    chiaki_opus_decoder_get_sink(&g_decoder, &g_sink);
    g_queue = hotaru_queue_start(play_video, play_audio);
    if (!g_queue) {
        strcpy(g_video.failure, "Queue");
        release_media();
        return VIDEO_FAIL;
    }
    ChiakiConnectInfo info = {.host = p->ip, .ps5 = true, .enable_idr_on_fec_failure = true, .packet_loss_max = 0.05};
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
    ChiakiAudioSink sink = {.header_cb = audio_header, .frame_cb = audio_frame};
    chiaki_session_set_audio_sink(&g_session, &sink);
    chiaki_session_set_video_sample_cb(&g_session, video_frame, NULL);
    chiaki_session_set_event_cb(&g_session, event, NULL);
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
    Result r = atomic_exchange(&g_result, WAIT);
    if (g_active && atomic_load(&g_mismatch)) {
        strcpy(g_video.failure, "codec mismatch");
        return VIDEO_FAIL;
    }
    if (r == PAIRED) *target = g_new;
    if (r == LIVE) {
        g_live = true;
        atomic_store(&g_last_video, vidaa_time());
    }
    uint32_t last = atomic_load(&g_last_video);
    if (r == WAIT && g_live && vidaa_time() - last > 5000) {
        strcpy(g_video.failure, "Frame timeout");
        return VIDEO_FAIL;
    }
    if (r == VIDEO_FAIL && g_video.software) strcpy(g_video.failure, "H.264 decode");
    return r;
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
    chiaki_session_set_controller_state(&g_session, &state);
}

void remote_login(const char *pin) {
    if (g_active) chiaki_session_set_login_pin(&g_session, (const uint8_t *)pin, strlen(pin));
}

void remote_stop(void) {
    if (g_registering) {
        chiaki_regist_stop(&g_reg);
        chiaki_regist_fini(&g_reg);
        g_registering = false;
    }
    if (g_active) {
        chiaki_session_stop(&g_session);
        chiaki_session_join(&g_session);
        chiaki_session_fini(&g_session);
        release_media();
        g_active = g_live = false;
    }
    memset(&g_reg, 0, sizeof g_reg);
    memset(&g_session, 0, sizeof g_session);
    memset(&g_new, 0, sizeof g_new);
    atomic_store(&g_result, WAIT);
}
