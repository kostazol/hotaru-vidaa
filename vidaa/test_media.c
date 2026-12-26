/* vidaa/test_media.c - deterministic MI and ALSA integration tests, no TV or audio device required.
 * cc -std=c11 -Wall -Wextra -Werror vidaa/test_media.c -ldl -o test_media */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>

static void *fake_library(const char *, int);
static void *fake_symbol(void *, const char *);
#define HOTARU_MEDIA_TEST
#define dlopen fake_library
#define dlsym  fake_symbol
#include "media.c"
#undef dlopen
#undef dlsym

enum { DECODER = 48, DISPLAY = 89 };
static const uint8_t g_unit[] = { 0, 0, 0, 1, 0x65, 0x88 };
static const int16_t g_samples[] = { 1, -1, 2, -2, 3, -3, 4, -4 };
static struct {
    bool no_lib, no_resume, busy, subscription_failure, display_owned, start_failure, resume_failure, push_failure;
    bool no_audio, bad_pcm, starve, xrun;
    unsigned init, deinit, closed, unsubscribed, stopped, display_closed, started, resumed, shown, pushed;
    unsigned pcm_close, pcm_drop, waits, prepares, written;
    int64_t pts;
    event_fn notify;
} g_test;

static status_t initialize(void *args) {
    assert(!args);
    ++g_test.init;
    return 0;
}

static status_t deinitialize(void) {
    ++g_test.deinit;
    return 0;
}

static status_t open_decoder(const void *request, handle_t *decoder) {
    const char *name = NULL;
    memcpy(&name, request, sizeof(name));
    assert(strcmp(name, "Hotaru") == 0);
    *decoder = DECODER;
    return g_test.busy ? 9 : 0;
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
    return 0;
}

static status_t close_display(handle_t display) {
    assert(display == DISPLAY && g_test.display_owned);
    ++g_test.display_closed;
    return 0;
}

static status_t set_format(handle_t decoder, uint32_t property, const void *data) {
    assert(decoder == DECODER);
    if (property == 0x1014) {
        const video_format_t *f = data;
        assert(f->codec == 2 && f->width == 1280 && f->height == 720 && f->rate_millihz == 60000);
        assert(((const uint8_t *)data)[19] == 1);
    } else {
        assert(property == 0x1013 || property == 0x1022);
    }
    return 0;
}

static status_t start_decoder(handle_t decoder, const void *request) {
    const output_config_t *out = request;
    assert(decoder == DECODER && out->video && out->display == DISPLAY && !out->audio);
    ++g_test.started;
    return g_test.start_failure ? 3 : 0;
}

static status_t resume_decoder(handle_t decoder) {
    assert(decoder == DECODER && g_test.pushed);
    ++g_test.resumed;
    return g_test.resume_failure ? 3 : 0;
}

static status_t show_display(handle_t display, uint32_t show) {
    assert(display == DISPLAY && show == 1);
    ++g_test.shown;
    return 0;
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
    return g_test.no_lib ? NULL : &g_test;
}

static void *fake_symbol(void *library, const char *symbol) {
    assert(library == &g_test);
    if (g_test.no_resume && !strcmp(symbol, "MI_MM_Resume")) return NULL;
    if (g_test.no_audio && !strncmp(symbol, "snd_", 4)) return NULL;
    static const struct {
        const char *name;
        void (*function)(void);
    } entries[] = {
#define FAKE(name, fn) { #name, (void (*)(void))fn }
        FAKE(MI_SYS_Init, initialize),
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
        FAKE(snd_pcm_open, pcm_open),
        FAKE(snd_pcm_set_params, pcm_configure),
        FAKE(snd_pcm_writei, pcm_write),
        FAKE(snd_pcm_wait, pcm_wait),
        FAKE(snd_pcm_prepare, pcm_prepare),
        FAKE(snd_pcm_drop, pcm_drop),
        FAKE(snd_pcm_close, pcm_close),
#undef FAKE
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        if (strcmp(symbol, entries[i].name)) continue;
        void *address;
        memcpy(&address, &entries[i].function, sizeof(address));
        return address;
    }
    assert(0 && "unexpected symbol request");
    return NULL;
}

static void open_errors(void) {
    g_test.no_lib = true;
    assert(!media_open());
    g_test.no_lib = false;
    g_test.no_resume = true;
    assert(!media_open() && g_test.init == 0);
    g_test.no_resume = false;
    g_test.busy = true;
    assert(!media_open() && !g_test.closed && g_test.deinit == 1);
    g_test.busy = false;
    g_test.subscription_failure = true;
    assert(!media_open() && !g_test.unsubscribed && g_test.closed == 1);
    g_test.subscription_failure = false;
    g_test.display_owned = true;
    g_test.start_failure = true;
    assert(!media_open() && !g_test.stopped && g_test.display_closed == 1);
    media_close();
    assert(g_test.unsubscribed == 1 && g_test.closed == 2 && g_test.deinit == 3);
}

static void playback(void) {
    memset(&g_test, 0, sizeof(g_test));
    assert(!media_audio(g_samples, 4) && !media_video(g_unit, sizeof(g_unit), 0));
    assert(media_open() && !media_open() && g_test.notify);
    assert(!media_video(NULL, 4, 0) && !media_video(g_unit, 4, 0));
    assert(media_video(g_unit, sizeof(g_unit), UINT32_MAX - 5) && g_test.pts == 0);
    g_test.notify(DECODER + 1, MI_FRAME_READY, NULL, NULL);
    assert(media_video(g_unit, sizeof(g_unit), 10) && g_test.pts == 16 && !g_test.resumed);
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(media_video(g_unit, sizeof(g_unit), 10) && g_test.pts == 17 && g_test.resumed == 1);
    g_test.notify(DECODER, MI_FRAME_SHOWN, NULL, NULL);
    assert(media_video(g_unit + 1, sizeof(g_unit) - 1, 26) && g_test.resumed == 1 && g_test.shown == 1);
    g_test.push_failure = true;
    assert(!media_video(g_unit, sizeof(g_unit), 42));
    g_test.push_failure = false;
    assert(media_video(g_unit, sizeof(g_unit), 58));
    g_test.notify(DECODER, MI_ERROR, NULL, NULL);
    assert(!media_video(g_unit, sizeof(g_unit), 74));

    assert(!media_audio(NULL, 4) && !media_audio(g_samples, 0));
    g_test.starve = true;
    assert(!media_audio(g_samples, 4) && g_test.waits == 3);
    g_test.starve = false;
    g_test.xrun = true;
    assert(!media_audio(g_samples, 4) && g_test.prepares == 1);
    g_test.xrun = false;
    assert(media_audio(g_samples, 4) && g_test.written == 4);
    media_close();
    media_close();
    assert(g_test.pcm_drop == 1 && g_test.pcm_close == 1 && !g_test.display_closed);
    assert(g_test.closed == 1 && g_test.stopped == 1 && g_test.unsubscribed == 1 && g_test.deinit == 1);
    assert(!media_audio(g_samples, 4) && !media_video(g_unit, sizeof(g_unit), 90));
}

static void faults(void) {
    memset(&g_test, 0, sizeof(g_test));
    g_test.no_audio = true;
    assert(media_open() && !media_audio(g_samples, 4));
    assert(media_video(g_unit, sizeof(g_unit), 10));
    assert(!media_video(g_unit, sizeof(g_unit), 3010));
    media_close();
    g_test.no_audio = false;
    g_test.bad_pcm = g_test.resume_failure = true;
    assert(media_open() && !media_audio(g_samples, 4) && g_test.pcm_close == 1);
    assert(media_video(g_unit, sizeof(g_unit), 10));
    g_test.notify(DECODER, MI_FRAME_READY, NULL, NULL);
    assert(!media_video(g_unit, sizeof(g_unit), 26));
    assert(!media_video(g_unit, sizeof(g_unit), 42) && g_test.resumed == 1);
    media_close();
    assert(g_test.pcm_close == 1 && !g_test.pcm_drop);
}

int main(void) {
    open_errors();
    playback();
    faults();
    puts("VIDAA media fake MI/ALSA checks passed");
    return 0;
}
