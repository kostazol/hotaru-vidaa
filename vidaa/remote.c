/* vidaa/remote.c - libchiaki LAN backend. No PSN tokens, external requests or simulated connections. */
#include "remote.h"
#include "runtime.h"
#include "media.h"
#include "hotaru_queue.h"
#include <chiaki/session.h>
#include <chiaki/opusdecoder.h>
#include <chiaki/regist.h>
#include <chiaki/discovery.h>
#include <errno.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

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
    if (e->type == CHIAKI_EVENT_QUIT) {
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
    if (g_stereo) media_audio(samples, frames);
}

static void play_audio(VidaaAudioType type, uint8_t *bytes, size_t len) {
    if (type == VIDAA_AUDIO_HEADER) {
        ChiakiAudioHeader header;
        if (len != sizeof header) return;
        memcpy(&header, bytes, len);
        g_sink.header_cb(&header, g_sink.user);
    } else g_sink.frame_cb(bytes, len, g_sink.user);
}

static void play_video(const uint8_t *bytes, size_t len, uint32_t arrival) {
    if (media_video(bytes, len, arrival)) {
        atomic_store(&g_last_video, vidaa_time());
        g_drops = 0;
    } else if (++g_drops >= 12) atomic_store(&g_result, VIDEO_FAIL);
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
    (void)lost;
    (void)repaired;
    (void)user;
    return hotaru_queue_video(g_queue, buf, len);
}

static void release_media(void) {
    hotaru_queue_stop(g_queue);
    g_queue = NULL;
    chiaki_opus_decoder_fini(&g_decoder);
    media_close();
}

Result remote_connect(const Pair *p) {
    if (g_registering || g_active || !vidaa_private(p->ip)) return IO_ERROR;
    if (!media_open()) return VIDEO_FAIL;
    g_stereo = g_live = false;
    g_drops = 0;
    atomic_store(&g_result, WAIT);
    chiaki_opus_decoder_init(&g_decoder, &g_log);
    chiaki_opus_decoder_set_cb(&g_decoder, format, pcm, NULL);
    chiaki_opus_decoder_get_sink(&g_decoder, &g_sink);
    g_queue = hotaru_queue_start(play_video, play_audio);
    if (!g_queue) {
        release_media();
        return VIDEO_FAIL;
    }
    ChiakiConnectInfo info = {.host = p->ip, .ps5 = true, .enable_idr_on_fec_failure = true, .packet_loss_max = 0.05};
    memcpy(info.regist_key, p->registration, sizeof p->registration);
    memcpy(info.morning, p->key, sizeof p->key);
    memcpy(info.psn_account_id, p->account, sizeof p->account);
    chiaki_connect_video_profile_preset(&info.video_profile, CHIAKI_VIDEO_RESOLUTION_PRESET_720p,
                                       CHIAKI_VIDEO_FPS_PRESET_60);
    info.video_profile.codec = CHIAKI_CODEC_H264;
    info.video_profile.bitrate = 10000;
    if (chiaki_session_init(&g_session, &info, &g_log) != CHIAKI_ERR_SUCCESS) {
        release_media();
        return IO_ERROR;
    }
    ChiakiAudioSink sink = {.header_cb = audio_header, .frame_cb = audio_frame};
    chiaki_session_set_audio_sink(&g_session, &sink);
    chiaki_session_set_video_sample_cb(&g_session, video_frame, NULL);
    chiaki_session_set_event_cb(&g_session, event, NULL);
    if (chiaki_session_start(&g_session) != CHIAKI_ERR_SUCCESS) {
        chiaki_session_fini(&g_session);
        release_media();
        return IO_ERROR;
    }
    g_active = true;
    return WAIT;
}

Result remote_poll(Pair *target) {
    Result r = atomic_exchange(&g_result, WAIT);
    if (r == PAIRED) *target = g_new;
    if (r == LIVE) {
        g_live = true;
        atomic_store(&g_last_video, vidaa_time());
    }
    uint32_t last = atomic_load(&g_last_video);
    if (r == WAIT && g_live && vidaa_time() - last > 5000) return VIDEO_FAIL;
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
