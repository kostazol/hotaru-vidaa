/* vidaa/test_media.c - deterministic MI and ALSA integration tests, no TV or audio device required.
 * cc -std=c11 -Wall -Wextra -Werror vidaa/test_media.c -ldl -o test_media */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

static void *fake_library(const char *, int);
static void *fake_symbol(void *, const char *);
static int fake_access(const char *, int);
#define HOTARU_MEDIA_TEST
#define dlopen fake_library
#define dlsym  fake_symbol
#define access fake_access
#include "media.c"
#undef access
#undef dlopen
#undef dlsym

enum { DECODER = 48, DISPLAY = 89, AUDIO_ROUTE = 69 };
static const uint8_t g_unit[] = { 0, 0, 0, 1, 0x65, 0x88 };
static const int16_t g_samples[] = { 1, -1, 2, -2, 3, -3, 4, -4 };
static struct {
    bool hevc, denied, no_lib, no_client, no_resume, busy, subscription_failure, display_owned, start_failure;
    bool resume_failure, push_failure, show_failure, display_failure, invalid_decoder, error_at_start;
    bool no_helpers, hint_failure, route_failure, route_init_failure, format_failure;
    status_t sys_rc, mm_rc, open_rc;
    bool no_audio, bad_pcm, starve, xrun, recover_xrun;
    unsigned init, deinit, closed, unsubscribed, stopped, display_closed, started, resumed, shown, pushed;
    unsigned system, caps, route_init, aspect, route_open, route_close, hints, fits;
    unsigned pcm_close, pcm_drop, waits, prepares, written;
    int64_t pts, video_ms;
    unsigned now, clock_calls;
    bool no_clock, no_delay;
    long queued;
    event_fn notify;
} g_test;

uint32_t vidaa_time(void) { return g_test.now; }

static status_t read_clock(handle_t decoder, uint32_t id, const void *input, void *result) {
    assert(decoder == DECODER && id == 0x2003 && !input && !((uintptr_t)result % 8));
    ++g_test.clock_calls;
    if (g_test.no_clock) return 7;
    memcpy(result, &g_test.video_ms, sizeof g_test.video_ms);
    return 0;
}

static int pcm_delay(pcm_t *pcm, long *delay) {
    assert(pcm);
    if (g_test.no_delay) return -EINVAL;
    if (g_test.xrun) return -EPIPE;
    *delay = g_test.queued;
    return 0;
}

static int fake_access(const char *path, int mode) {
    assert(!strcmp(path, "/dev/binder") && mode == (R_OK | W_OK));
    if (!g_test.denied) return 0;
    errno = EACCES;
    return -1;
}

static status_t init_system(void *args) {
    assert(!args);
    ++g_test.system;
    return g_test.sys_rc;
}

static status_t display_caps(void *out) {
    assert(g_test.system > g_test.init && out && !((uintptr_t)out % 8));
    memset(out, 0x55, 36);
    ++g_test.caps;
    return 0;
}

static status_t route_init(void *args) {
    assert(g_test.caps > g_test.init && args && !((uintptr_t)args % 8));
    assert(!memcmp(args, (uint8_t[36]){0}, 36));
    ++g_test.route_init;
    return g_test.route_init_failure ? 3 : 0;
}

static status_t initialize(void *args) {
    assert(!args);
    if (!g_test.no_helpers) assert(g_test.route_init > g_test.init);
    ++g_test.init;
    return g_test.mm_rc;
}

static status_t deinitialize(void) {
    ++g_test.deinit;
    return 0;
}

static status_t open_decoder(const void *request, handle_t *decoder) {
    const char *name = NULL;
    memcpy(&name, request, sizeof(name));
    assert(strcmp(name, "Hotaru") == 0);
    *decoder = g_test.invalid_decoder ? 0 : DECODER;
    return g_test.busy ? 9 : g_test.open_rc;
}

static status_t close_decoder(handle_t decoder) {
    assert(decoder == DECODER);
    ++g_test.closed;
    return 0;
}

static status_t subscribe(handle_t decoder, const void *input, void *token) {
    assert(decoder == DECODER);
    if (g_test.subscription_failure) return 3;
    g_test.notify = ((const subscription_t *)input)->notify;
    ((uint32_t *)token)[0] = 71;
    return 0;
}

static status_t unsubscribe(handle_t decoder, const void *token) {
    assert(decoder == DECODER && *(const uint32_t *)token == 71);
    ++g_test.unsubscribed;
    return 0;
}

static status_t find_display(const void *request, handle_t *display) {
    assert(!strcmp(*(const char *const *)request, "MI_DISP_HD0"));
    *display = g_test.display_owned ? 0 : DISPLAY;
    return 0;
}

static status_t open_display(const void *request, handle_t *display) {
    assert(request && g_test.display_owned);
    *display = DISPLAY;
    return g_test.display_failure ? 9 : 0;
}

static status_t close_display(handle_t display) {
    assert(display == DISPLAY && g_test.display_owned);
    ++g_test.display_closed;
    return 0;
}

static status_t aspect(handle_t display, uint32_t type, uint32_t flags) {
    assert(display == DISPLAY && type == 2 && !flags);
    ++g_test.aspect;
    return 0;
}

static status_t open_route(const void *config, handle_t *out) {
    assert(g_test.aspect && !g_test.route_init_failure && !memcmp(config, (uint32_t[4]){0}, 16));
    *out = AUDIO_ROUTE;
    ++g_test.route_open;
    return g_test.route_failure ? 9 : 0;
}

static status_t close_route(handle_t route) {
    assert(route == AUDIO_ROUTE && g_test.closed && !g_test.route_failure);
    ++g_test.route_close;
    return 0;
}

static status_t screen(handle_t display, void *out) {
    assert(display == DISPLAY && g_test.started);
    *(screen_rect_t *)out = (screen_rect_t){3, 5, 3840, 2160};
    return 0;
}

static status_t position(handle_t display, const void *input) {
    const screen_rect_t *rect = input;
    assert(display == DISPLAY && !rect->x && !rect->y && rect->width == 3840 && rect->height == 2160);
    return 0;
}

static status_t apply(handle_t display) {
    assert(display == DISPLAY);
    ++g_test.fits;
    return 0;
}

static status_t set_format(handle_t decoder, uint32_t property, const void *data) {
    assert(decoder == DECODER);
    if (property == 0x1014) {
        const video_format_t *f = data;
        assert(f->codec == (g_test.hevc ? 12u : 2u) && f->rate_millihz == 60000);
        assert(f->width == (g_test.hevc ? 1920u : 1280u) && f->height == (g_test.hevc ? 1080u : 720u));
        assert(((const uint8_t *)data)[19] == 1 && f->buffering == 4);
        if (g_test.format_failure) return 7;
    } else {
        if (property == 0x1013) assert(!memcmp(data, (uint32_t[2]){1, 0}, 8));
        else assert(property == 0x1022 && (uintptr_t)data == 1);
        ++g_test.hints;
        if (g_test.hint_failure) return 3;
    }
    return 0;
}

static status_t start_decoder(handle_t decoder, const void *request) {
    const output_config_t *out = request;
    assert(decoder == DECODER && out->video && out->mode == 7 && out->display == DISPLAY);
    bool route = !g_test.no_helpers && !g_test.route_failure && !g_test.route_init_failure;
    assert(out->audio == (route ? AUDIO_ROUTE : 0));
    ++g_test.started;
    if (g_test.error_at_start) g_test.notify(decoder, MI_ERROR, NULL, NULL);
    return g_test.start_failure ? 3 : 0;
}

static status_t resume_decoder(handle_t decoder) {
    assert(decoder == DECODER && g_test.pushed && g_test.shown);
    ++g_test.resumed;
    return g_test.resume_failure ? 3 : 0;
}

static status_t show_display(handle_t display, uint32_t show) {
    assert(display == DISPLAY && show == 1);
    ++g_test.shown;
    return g_test.show_failure ? 3 : 0;
}

static status_t push_packet(handle_t decoder, void *data) {
    packet_t *packet = data;
    assert(decoder == DECODER && packet->track == 1 && packet->bytes >= 4);
    assert(packet->payload[0] == 0 && packet->payload[1] == 0);
    if (g_test.push_failure) return 3;
    g_test.pts = packet->pts_ms;
    ++g_test.pushed;
    return 0;
}

static status_t stop_decoder(handle_t decoder) {
    assert(decoder == DECODER);
    ++g_test.stopped;
    g_test.notify(DECODER, MI_STOPPED, NULL, NULL);
    return 0;
}

static int pcm_open(pcm_t **pcm, const char *device, int direction, int flags) {
    assert(!strcmp(device, "tvavs") && direction == 0 && flags == 1);
    *pcm = (pcm_t *)&g_test;
    return 0;
}

static int pcm_configure(pcm_t *pcm, int format, int layout, unsigned count, unsigned rate, int resample, unsigned us) {
    assert(pcm && format == 2 && layout == 3 && count == 2 && rate == 48000 && resample == 0);
    return (g_test.bad_pcm || us < 60000) ? -EINVAL : 0;
}

static long pcm_write(pcm_t *pcm, const void *data, unsigned long frames) {
    assert(pcm && frames > 0);
    if (g_test.starve) return -EAGAIN;
    if (g_test.xrun) return -EPIPE;
    assert(data == g_samples + g_test.written * 2);
    ++g_test.written;
    return 1;
}

static int pcm_wait(pcm_t *pcm, int ms) {
    assert(pcm && ms > 0 && ms <= 5);
    ++g_test.waits;
    return 0;
}

static int pcm_prepare(pcm_t *pcm) {
    assert(pcm);
    ++g_test.prepares;
    if (g_test.recover_xrun) g_test.xrun = false;
    return 0;
}

static int pcm_drop(pcm_t *pcm) {
    assert(pcm);
    ++g_test.pcm_drop;
    return 0;
}

static int pcm_close(pcm_t *pcm) {
    assert(pcm);
    ++g_test.pcm_close;
    return 0;
}

static void *fake_library(const char *name, int flags) {
    assert(name && (flags & RTLD_NOW));
    if (strstr(name, "libmi")) assert(flags & RTLD_GLOBAL);
    if (g_test.no_client && strstr(name, "libmi_client")) return NULL;
    return g_test.no_lib ? NULL : &g_test;
}

static void *fake_symbol(void *library, const char *symbol) {
    assert(library == &g_test);
    if (g_test.no_resume && !strcmp(symbol, "MI_MM_Resume")) return NULL;
    if (g_test.no_audio && !strncmp(symbol, "snd_", 4)) return NULL;
    static const struct {
        const char *name;
        void (*function)(void);
        bool optional;
    } entries[] = {
#define FAKE(name, fn) { #name, (void (*)(void))fn, false }
#define OPTIONAL(name, fn) { #name, (void (*)(void))fn, true }
        FAKE(MI_SYS_Init, init_system),
        FAKE(MI_MM_Init, initialize),
        FAKE(MI_MM_DeInit, deinitialize),
        FAKE(MI_MM_Open, open_decoder),
        FAKE(MI_MM_Close, close_decoder),
        FAKE(MI_MM_RegisterCallback, subscribe),
        FAKE(MI_MM_UnRegisterCallback, unsubscribe),
        FAKE(MI_MM_SetAttr, set_format),
        FAKE(MI_MM_Start, start_decoder),
        FAKE(MI_MM_Stop, stop_decoder),
        FAKE(MI_MM_Resume, resume_decoder),
        FAKE(MI_MM_PushStream, push_packet),
        FAKE(MI_DISP_GetHandle, find_display),
        FAKE(MI_DISP_Open, open_display),
        FAKE(MI_DISP_Close, close_display),
        FAKE(MI_DISP_SetUnMute, show_display),
        OPTIONAL(MI_DISP_GetCaps, display_caps),
        OPTIONAL(MI_DISP_SetAspectRatio, aspect),
        OPTIONAL(MI_DISP_GetDispRect, screen),
        OPTIONAL(MI_DISP_SetOutputRect, position),
        OPTIONAL(MI_DISP_ApplySetting, apply),
        OPTIONAL(MI_AOUT_Init, route_init),
        OPTIONAL(MI_AOUT_Open, open_route),
        OPTIONAL(MI_AOUT_Close, close_route),
        OPTIONAL(MI_MM_GetAttr, read_clock),
        OPTIONAL(snd_pcm_delay, pcm_delay),
        FAKE(snd_pcm_open, pcm_open),
        FAKE(snd_pcm_set_params, pcm_configure),
        FAKE(snd_pcm_writei, pcm_write),
        FAKE(snd_pcm_wait, pcm_wait),
        FAKE(snd_pcm_prepare, pcm_prepare),
        FAKE(snd_pcm_drop, pcm_drop),
        FAKE(snd_pcm_close, pcm_close),
#undef FAKE
#undef OPTIONAL
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        if (strcmp(symbol, entries[i].name)) continue;
        if (g_test.no_helpers && entries[i].optional) return NULL;
        void *address;
        memcpy(&address, &entries[i].function, sizeof(address));
        return address;
    }
    assert(0 && "unexpected symbol request");
    return NULL;
}

static void open_errors(void) {
    g_test.denied = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "binder 13"));
    g_test.denied = false;
    g_test.no_lib = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "libmi"));
    g_test.no_lib = false;
    g_test.no_client = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "libmi_client"));
    g_test.no_client = false;
    g_test.no_resume = true;
    assert(!media_open(1280,720,60,false) && g_test.init == 0 && !strcmp(media_error(), "MI_MM_Resume"));
    g_test.no_resume = false;
    g_test.busy = true;
    assert(!media_open(1280,720,60,false) && !g_test.closed && g_test.deinit == 1);
    assert(media_busy() && !strcmp(media_error(), "MM_Open 9"));
    assert(media_open_audio() && media_open_audio() && media_audio(g_samples, 4));
    media_close();
    assert(g_test.pcm_close == 1 && g_test.pcm_drop == 1 && !g_test.closed && !g_test.stopped);
    assert(media_busy() && !strcmp(media_error(), "MM_Open 9"));
    g_test.busy = false;
    g_test.subscription_failure = true;
    assert(!media_open(1280,720,60,false) && !g_test.unsubscribed && g_test.closed == 1);
    assert(!media_busy() && !strcmp(media_error(), "MM_Callback 3"));
    g_test.subscription_failure = false;
    g_test.display_owned = true;
    g_test.start_failure = true;
    assert(!media_open(1280,720,60,false) && !g_test.stopped && g_test.display_closed == 1);
    media_close();
    assert(g_test.unsubscribed == 1 && g_test.closed == 2 && g_test.deinit == 3);
    assert(!strcmp(media_error(), "MM_Start 3") && g_test.route_close == 1);
}

static void stage_errors(void) {
    memset(&g_test, 0, sizeof(g_test));
    g_test.sys_rc = 4;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "SYS_Init 4") && !g_test.init);
    g_test.sys_rc = 0;
    g_test.mm_rc = 5;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "MM_Init 5") && !g_test.deinit);
    g_test.mm_rc = 0;
    g_test.open_rc = UINT32_MAX;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "MM_Open 4294967295") && !media_busy());
    g_test.open_rc = 0;
    g_test.invalid_decoder = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "MM_Open null") && !g_test.closed);
    g_test.invalid_decoder = false;
    g_test.display_failure = g_test.display_owned = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "DISP_Open 9") && !media_busy() && !g_test.display_closed);
    g_test.display_failure = false;
    g_test.format_failure = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "MM_Format 7") && !g_test.started && !g_test.hints);
    assert(g_test.route_close == 1 && g_test.display_closed == 1);
    g_test.format_failure = false;
    g_test.error_at_start = true;
    assert(!media_open(1280,720,60,false) && !strcmp(media_error(), "MM_Event 2") && g_test.stopped == 1);
    assert(g_test.route_close == 2 && g_test.display_closed == 2);
}

static void optional_features(void) {
    memset(&g_test, 0, sizeof(g_test));
    g_test.hint_failure = true;
    assert(media_open(1280,720,60,false) && !media_error()[0] && g_test.hints == 2 && g_test.route_open && g_test.fits);
    media_close();
    assert(g_test.route_close == 1 && !media_error()[0]);
    g_test.route_failure = true;
    assert(media_open(1280,720,60,false) && !media_error()[0] && !media_busy());
    media_close();
    assert(g_test.route_open == 2 && g_test.route_close == 1);
    g_test.route_init_failure = true;
    assert(media_open(1280,720,60,false) && !media_error()[0]);
    media_close();
    assert(g_test.route_open == 2 && g_test.route_close == 1);
    g_test.no_helpers = true;
    assert(media_open(1280,720,60,false) && !media_error()[0]);
    media_close();
    assert(g_test.caps == 3 && g_test.route_init == 3 && g_test.aspect == 3 && g_test.fits == 3);
}

static void playback(void) {
    memset(&g_test, 0, sizeof(g_test));
    assert(!media_audio(g_samples, 4) && !media_video(g_unit, sizeof(g_unit), 0, true));
    assert(media_open(1280,720,60,false) && !media_open(1280,720,60,false) && g_test.notify);
    assert(!media_video(NULL, 4, 0, true) && !media_video(g_unit, 4, 0, true));
    assert(!strcmp(media_error(), "Annex B"));
    assert(media_video(g_unit, sizeof(g_unit), UINT32_MAX - 5, true) && g_test.pts == 0);
    assert(!media_error()[0]);
    g_test.notify(DECODER + 1, MI_FRAME_READY, NULL, NULL);
    assert(media_video(g_unit, sizeof(g_unit), 10, true) && g_test.pts == 16 && !g_test.resumed);
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(media_video(g_unit, sizeof(g_unit), 10, true) && g_test.pts == 17 && g_test.resumed == 1);
    g_test.notify(DECODER, MI_FRAME_SHOWN, NULL, NULL);
    assert(media_video(g_unit + 1, sizeof(g_unit) - 1, 26, true) && g_test.resumed == 1 && g_test.shown == 1);
    g_test.push_failure = true;
    assert(!media_video(g_unit, sizeof(g_unit), 42, true));
    assert(!strcmp(media_error(), "MM_PushStream 3"));
    g_test.push_failure = false;
    assert(media_video(g_unit, sizeof(g_unit), 58, true) && !media_error()[0]);
    g_test.notify(DECODER, MI_ERROR, NULL, NULL);
    assert(!media_video(g_unit, sizeof(g_unit), 74, true));

    assert(!media_audio(NULL, 4) && !media_audio(g_samples, 0));
    g_test.starve = true;
    assert(!media_audio(g_samples, 4) && g_test.waits == 3);
    g_test.starve = false;
    g_test.xrun = true;
    assert(!media_audio(g_samples, 4) && g_test.prepares == 1);
    assert(media_stats().pcm_underruns == 2);
    g_test.recover_xrun = true;
    assert(media_audio(g_samples, 4) && g_test.written == 4);
    assert(media_stats().pcm_underruns == 3 && g_test.prepares == 2);
    media_close();
    media_close();
    assert(g_test.pcm_drop == 1 && g_test.pcm_close == 1 && !g_test.display_closed);
    assert(g_test.closed == 1 && g_test.stopped == 1 && g_test.unsubscribed == 1 && g_test.deinit == 1);
    assert(!media_audio(g_samples, 4) && !media_video(g_unit, sizeof(g_unit), 90, true));
    assert(!strcmp(media_error(), "MM_Event 2"));
}

static void timestamp_test(void) {
    const uint8_t header[] = {0,0,1,0x67,0x64};
    memset(&g_test, 0, sizeof g_test);
    assert(media_open(1280,720,60,false));
    g_test.now = UINT32_MAX - 20;
    assert(media_video(g_unit, sizeof g_unit, 1120, true) && g_test.pts == 0);
    assert(media_video(header, sizeof header, 1010, false) && g_test.pts == 1);
    g_test.now = 29;
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(media_stats().ready == MI_FRAME_READY && media_stats().ready_ms == 50);
    assert(media_video(g_unit, sizeof g_unit, 1136, true) && g_test.pts == 16);
    assert(media_stats().resumed == 1);
    g_test.now = 72;
    g_test.notify(DECODER, MI_FRAME_SHOWN, NULL, NULL);
    assert(media_stats().ready_ms == 50 && media_stats().ready == MI_FRAME_READY && media_shown() == 1);
    assert(media_video(header, sizeof header, 0, false) && g_test.pts == 17);
    assert(media_video(header, sizeof header, 5000, false) && g_test.pts == 18);
    assert(media_video(g_unit, sizeof g_unit, 1136, true) && g_test.pts == 19);
    assert(media_video(g_unit, sizeof g_unit, 1122, true) && g_test.pts == 20);
    assert(media_video(g_unit, sizeof g_unit, 1152, true) && g_test.pts == 32);
    media_close();
    assert(media_stats().resumed && media_stats().ready_ms == 50);

    assert(media_open(1280,720,60,false));
    assert(!media_stats().resumed && !media_stats().ready);
    assert(media_video(header, sizeof header, 9999, false) && g_test.pts == 0);
    assert(media_video(g_unit, sizeof g_unit, UINT32_MAX - 9, true) && g_test.pts == 1);
    assert(media_video(header, sizeof header, UINT32_MAX - 100, false) && g_test.pts == 2);
    assert(media_video(g_unit, sizeof g_unit, 6, true) && g_test.pts == 17);
    media_close();
}

static void early_ready(void) {
    const uint8_t sps[] = {0,0,1,0x67,0x64};
    memset(&g_test, 0, sizeof g_test);
    assert(media_open(1280,720,60,false));
    assert(media_video(sps, sizeof sps, 100, false));
    g_test.notify(DECODER, MI_FRAME_CHANGED, NULL, NULL);
    assert(media_stats().ready == MI_FRAME_CHANGED && media_stats().ready_ms == 0);
    g_test.now = 180;
    assert(media_video(g_unit, sizeof g_unit, 180, true) && !g_test.resumed);
    assert(media_video(g_unit, sizeof g_unit, 196, true));
    assert(g_test.resumed == 1 && g_test.shown == 1 && media_stats().resumed);
    g_test.now = 240;
    g_test.notify(DECODER, MI_FRAME_SHOWN, NULL, NULL);
    assert(media_stats().ready == MI_FRAME_CHANGED && media_stats().ready_ms == 0);
    media_close();
}

static void playback_metrics(void) {
    memset(&g_test, 0, sizeof g_test);
    assert(media_open(1280,720,60,false));
    for (unsigned i = 0; i < 80; ++i) {
        if (i == 1) g_test.notify(DECODER, MI_FRAME_CHANGED, NULL, NULL);
        if (i == 31) g_test.video_ms = 480;
        if (i == 63) g_test.no_clock = true;
        assert(media_video(g_unit, sizeof g_unit, i * 16, true));
    }
    MediaStats v = media_stats();
    assert(g_test.clock_calls == 4 && v.clock_samples == 3 && v.clock_advances == 1);
    assert(!v.clock_valid && !v.lag_ms && v.ready == MI_FRAME_CHANGED);
    assert(media_pcm_delay() == 0);
    g_test.xrun = true;
    assert(media_pcm_delay() == 0);
    g_test.xrun = false;
    g_test.queued = 2400;
    assert(media_audio(g_samples, 1));
    assert(media_pcm_delay() == 50);
    g_test.queued = 960;
    assert(media_pcm_delay() == 20);
    assert(media_audio(g_samples + 2, 1));
    assert(media_pcm_delay() == 20);
    g_test.queued = -1;
    assert(media_audio(g_samples + 4, 1));
    assert(media_pcm_delay() == -1);
    g_test.no_delay = true;
    assert(media_audio(g_samples + 6, 1));
    assert(media_pcm_delay() == -1);
    v = media_stats();
    assert(v.pcm_samples == 2 && v.pcm_peak_ms == 50 && v.pcm_ms == 20);
    media_close();
    assert(media_pcm_delay() == -1);
    g_test.no_helpers = true;
    g_test.written = 0;
    assert(media_open(1280,720,60,false));
    assert(media_audio(g_samples, 1));
    for (unsigned i = 0; i < 16; ++i) assert(media_video(g_unit, sizeof g_unit, i * 16, true));
    assert(!media_stats().clock_samples && !media_stats().pcm_samples && !media_stats().pcm_peak_ms);
    assert(!media_stats().pcm_underruns);
    assert(media_pcm_delay() == -1);
    media_close();
}

static void faults(void) {
    memset(&g_test, 0, sizeof(g_test));
    g_test.no_audio = true;
    assert(media_open(1280,720,60,false) && !media_audio(g_samples, 4));
    assert(media_video(g_unit, sizeof(g_unit), 10, true));
    assert(!media_video(g_unit, sizeof(g_unit), 3010, true));
    media_close();
    assert(!strcmp(media_error(), "FRAME_READY timeout"));
    g_test.no_audio = false;
    g_test.bad_pcm = g_test.resume_failure = true;
    assert(media_open(1280,720,60,false) && !media_audio(g_samples, 4) && g_test.pcm_close == 1);
    assert(media_video(g_unit, sizeof(g_unit), 10, true));
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(!media_video(g_unit, sizeof(g_unit), 26, true));
    assert(!media_video(g_unit, sizeof(g_unit), 42, true) && g_test.resumed == 1);
    media_close();
    assert(g_test.pcm_close == 1 && !g_test.pcm_drop);
    assert(!strcmp(media_error(), "MM_Resume 3"));
    g_test.resume_failure = false;
    g_test.show_failure = true;
    assert(media_open(1280,720,60,false) && !media_error()[0]);
    assert(media_video(g_unit, sizeof(g_unit), 10, true));
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(!media_video(g_unit, sizeof(g_unit), 26, true));
    media_close();
    assert(!strcmp(media_error(), "DISP_UnMute 3") && g_test.resumed == 1);
    g_test.show_failure = false;
    assert(media_open(1280,720,60,false));
    g_test.notify(DECODER, MI_STOPPED, NULL, NULL);
    media_close();
    assert(!strcmp(media_error(), "MM_Event 0"));
}

int main(void) {
    open_errors();
    stage_errors();
    optional_features();
    memset(&g_test, 0, sizeof g_test);
    g_test.hevc = true;
    assert(media_open(1920,1080,60,true));
    const uint8_t sps[] = {0,0,1,0x42,1,1,2};
    assert(media_video(sps, sizeof sps, 0, false) && g_test.pushed == 1);
    media_close();
    playback();
    timestamp_test();
    early_ready();
    playback_metrics();
    faults();
    puts("VIDAA media fake MI/ALSA checks passed");
    return 0;
}
