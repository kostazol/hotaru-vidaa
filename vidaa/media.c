/* vidaa/media.c - MediaTek live AVC/HEVC video plane and nonblocking ALSA audio. */
#include "media.h"
#include "runtime.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Local declarations for the ARM hard-float C ABI. No platform libraries ship with the app. */
typedef int32_t handle_t;
typedef uint32_t status_t;
typedef status_t (*event_fn)(handle_t, uint32_t, void *, void *);

typedef struct {
    uint32_t codec, width, height, rate_millihz;
    uint8_t flags[8];
    uint32_t buffering;
    uint32_t reserved[13];
} video_format_t;

typedef struct {
    uint32_t video, reserved0[4], mode, reserved1[2];
    handle_t display, audio;
    uint32_t reserved2[6];
} output_config_t;

typedef struct {
    uint16_t x, y, width, height;
} screen_rect_t;

typedef struct {
    uint32_t reserved0[2];
    event_fn notify;
    uint32_t mask, reserved1[2];
} subscription_t;

typedef struct {
    int64_t pts_ms;
    const uint8_t *payload;
    uint32_t bytes, track, reserved[3];
} packet_t;

_Static_assert(sizeof(video_format_t) == 80 && sizeof(output_config_t) == 64, "unexpected MI format layout");
_Static_assert(offsetof(video_format_t, buffering) == 24 && offsetof(output_config_t, display) == 32 &&
               offsetof(output_config_t, audio) == 36 && sizeof(screen_rect_t) == 8, "unexpected MI output layout");
#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(packet_t) == 32 && sizeof(subscription_t) == 24, "unexpected MI packet layout");
#endif

enum {
    MI_H264 = 2,
    MI_H265 = 12,
    MI_FORMAT = 0x1014,
    MI_VIDEO_ONLY = 0x1013,
    MI_LIVE = 0x1022,
    MI_TIME_INFO = 0x2003,
    MI_STOPPED = 0x00,
    MI_ERROR = 0x02,
    MI_FRAME_READY = 0x13,
    MI_FRAME_SHOWN = 0x15,
    MI_FRAME_CHANGED = 0x16,
    MI_OPEN_BUSY = 9,
    START_TIMEOUT_MS = 2500,
    PCM_PLAYBACK = 0,
    PCM_NONBLOCK = 1,
    PCM_S16_LE = 2,
    PCM_INTERLEAVED = 3,
    PCM_CHANNELS = 2,
    PCM_RATE = 48000
};

static struct {
    status_t (*system_init)(void *);
    status_t (*display_caps)(void *);
    status_t (*aout_init)(void *);
    status_t (*aout_open)(const void *, handle_t *);
    status_t (*aout_close)(handle_t);
    status_t (*find_display)(const void *, handle_t *);
    status_t (*open_display)(const void *, handle_t *);
    status_t (*close_display)(handle_t);
    status_t (*aspect)(handle_t, uint32_t, uint32_t);
    status_t (*screen)(handle_t, void *);
    status_t (*position)(handle_t, const void *);
    status_t (*apply)(handle_t);
    status_t (*show)(handle_t, uint32_t);
    status_t (*init)(void *);
    status_t (*deinit)(void);
    status_t (*open)(const void *, handle_t *);
    status_t (*close)(handle_t);
    status_t (*subscribe)(handle_t, const void *, void *);
    status_t (*unsubscribe)(handle_t, const void *);
    status_t (*set)(handle_t, uint32_t, const void *);
    status_t (*get)(handle_t, uint32_t, const void *, void *);
    status_t (*start)(handle_t, const void *);
    status_t (*stop)(handle_t);
    status_t (*resume)(handle_t);
    status_t (*push)(handle_t, void *);
} g_mi;

typedef struct _snd_pcm pcm_t;
static struct {
    int (*open)(pcm_t **, const char *, int, int);
    int (*configure)(pcm_t *, int, int, unsigned, unsigned, int, unsigned);
    long (*write)(pcm_t *, const void *, unsigned long);
    int (*delay)(pcm_t *, long *);
    int (*prepare)(pcm_t *);
    int (*wait)(pcm_t *, int);
    int (*drop)(pcm_t *);
    int (*close)(pcm_t *);
} g_alsa;

static struct {
    bool initialized, subscribed, owns_display, started, resumed, failed;
    handle_t decoder, display, aout;
    uint32_t token[8], last_picture, pictures;
    int64_t pts, picture_pts, previous_clock;
    bool no_clock;
    unsigned clock_still;
    pcm_t *pcm;
} g_session;

/* Kept outside the session so cleanup cannot erase a diagnostic. Only the
 * opening thread or, while feeding, the video worker writes these fields. */
static char g_error[27];
static bool g_busy;

const char *media_error(void) { return g_error; }
bool media_busy(void) { return g_busy; }

static bool problem(const char *step) {
    snprintf(g_error, sizeof g_error, "%.26s", step);
    return false;
}

static bool problem_code(const char *step, status_t code) {
    snprintf(g_error, sizeof g_error, "%.15s %u", step, (unsigned)code);
    return false;
}

/* The driver can call from its own thread. Never issue nested driver calls here. */
static _Atomic handle_t g_active;
static atomic_uint g_terminal = UINT32_MAX;
static atomic_uint g_shown;
unsigned media_shown(void) { return atomic_load(&g_shown); }

static struct {
    atomic_bool measuring;
    atomic_uint first_push, first_ready, resumed;
    atomic_uint clock_samples, clock_advances, lag_ms, clock_valid;
    atomic_uint pcm_ms, pcm_samples, pcm_peak_ms, pcm_underruns;
} metrics;

static void reset_metrics(void) {
    atomic_store(&g_shown, 0);
    atomic_store(&metrics.measuring, false);
    atomic_store(&metrics.first_push, 0);
    atomic_store(&metrics.first_ready, 0);
    atomic_store(&metrics.resumed, 0);
    atomic_store(&metrics.clock_samples, 0);
    atomic_store(&metrics.clock_advances, 0);
    atomic_store(&metrics.lag_ms, 0);
    atomic_store(&metrics.clock_valid, 0);
    atomic_store(&metrics.pcm_ms, 0);
    atomic_store(&metrics.pcm_samples, 0);
    atomic_store(&metrics.pcm_peak_ms, 0);
    atomic_store(&metrics.pcm_underruns, 0);
}

int media_pcm_delay(void) {
    long queued;
    if (!g_session.pcm || !g_alsa.delay) return -1;
    int result = g_alsa.delay(g_session.pcm, &queued);
    /* An underrun is a known empty device. Keep the stream clock enabled
     * so the next block can be scheduled before write/prepare recovers it. */
    if (result == -EPIPE) return 0;
    if (result != 0 || queued < 0 || queued > PCM_RATE * 60) return -1;
    return (int)(queued / (PCM_RATE / 1000));
}

MediaStats media_stats(void) {
    unsigned first = atomic_load(&metrics.first_ready);
    return (MediaStats){
        .ready = first & 255, .ready_ms = first >> 8, .resumed = atomic_load(&metrics.resumed),
        .clock_samples = atomic_load(&metrics.clock_samples), .clock_advances = atomic_load(&metrics.clock_advances),
        .lag_ms = atomic_load(&metrics.lag_ms), .clock_valid = atomic_load(&metrics.clock_valid),
        .pcm_ms = atomic_load(&metrics.pcm_ms),
        .pcm_samples = atomic_load(&metrics.pcm_samples), .pcm_peak_ms = atomic_load(&metrics.pcm_peak_ms),
        .pcm_underruns = atomic_load(&metrics.pcm_underruns)
    };
}

static bool healthy(void) {
    if (g_session.failed) return false;
    unsigned event = atomic_load(&g_terminal);
    if (event == UINT32_MAX) return true;
    g_session.failed = true;
    return problem_code("MM_Event", event);
}

static status_t on_event(handle_t decoder, uint32_t event, void *details, void *user) {
    (void)details;
    (void)user;
    if (!decoder || decoder != atomic_load(&g_active)) return 0;
    switch (event) {
        case MI_FRAME_SHOWN:
        case MI_FRAME_READY:
        case MI_FRAME_CHANGED:
            if (event == MI_FRAME_SHOWN) atomic_fetch_add(&g_shown, 1);
            if (!atomic_load(&metrics.first_ready)) {
                /* MI may signal readiness on the SPS before the first picture.
                 * Latch it with zero elapsed time so Resume needs no second
                 * event. Publish the event and elapsed time as one ARM32 word. */
                uint32_t ms = atomic_load(&metrics.measuring)
                    ? vidaa_time() - atomic_load(&metrics.first_push) : 0;
                if (ms > 0xffffffu) ms = 0xffffffu;
                unsigned none = 0;
                atomic_compare_exchange_strong(&metrics.first_ready, &none, (ms << 8) | event);
            }
            break;
        case MI_STOPPED:
        case MI_ERROR: {
            unsigned none = UINT32_MAX;
            atomic_compare_exchange_strong(&g_terminal, &none, event);
            break;
        }
    }
    return 0;
}

/* Keep the driver resident across sessions. Its RPC threads can outlive a decoder. */
static void *g_system, *g_client, *g_sound;

static bool bind_symbol(void *library, const char *name, void *slot) {
    void *symbol = dlsym(library, name);
    memcpy(slot, &symbol, sizeof(symbol));
    return symbol != NULL;
}

static bool require_mi(void *library, const char *name, void *slot) {
    return bind_symbol(library, name, slot) || problem(name);
}

static bool load_video(void) {
#ifndef HOTARU_MEDIA_TEST
    if (sizeof(void *) != 4) return problem("MI ABI");
#endif
    if (access("/dev/binder", R_OK | W_OK) != 0) return problem_code("binder", errno);
    if (!g_system) g_system = dlopen("/vendor/lib/utopia/libmi.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_system) return problem("libmi");
    if (!g_client) g_client = dlopen("/vendor/lib/utopia/mi_ipc_client/libmi_client.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_client) return problem("libmi_client");

    /* Firmware variants can omit these display and audio helpers. */
    bind_symbol(g_system, "MI_DISP_GetCaps", &g_mi.display_caps);
    bind_symbol(g_system, "MI_DISP_SetAspectRatio", &g_mi.aspect);
    bind_symbol(g_system, "MI_DISP_GetDispRect", &g_mi.screen);
    bind_symbol(g_system, "MI_DISP_SetOutputRect", &g_mi.position);
    bind_symbol(g_system, "MI_DISP_ApplySetting", &g_mi.apply);
    bind_symbol(g_system, "MI_AOUT_Init", &g_mi.aout_init);
    bind_symbol(g_system, "MI_AOUT_Open", &g_mi.aout_open);
    bind_symbol(g_system, "MI_AOUT_Close", &g_mi.aout_close);
    bind_symbol(g_client, "MI_MM_GetAttr", &g_mi.get);
    return require_mi(g_system, "MI_SYS_Init", &g_mi.system_init) &&
           require_mi(g_system, "MI_DISP_GetHandle", &g_mi.find_display) &&
           require_mi(g_system, "MI_DISP_Open", &g_mi.open_display) &&
           require_mi(g_system, "MI_DISP_Close", &g_mi.close_display) &&
           require_mi(g_system, "MI_DISP_SetUnMute", &g_mi.show) &&
           require_mi(g_client, "MI_MM_Init", &g_mi.init) &&
           require_mi(g_client, "MI_MM_DeInit", &g_mi.deinit) &&
           require_mi(g_client, "MI_MM_Open", &g_mi.open) &&
           require_mi(g_client, "MI_MM_Close", &g_mi.close) &&
           require_mi(g_client, "MI_MM_RegisterCallback", &g_mi.subscribe) &&
           require_mi(g_client, "MI_MM_UnRegisterCallback", &g_mi.unsubscribe) &&
           require_mi(g_client, "MI_MM_SetAttr", &g_mi.set) &&
           require_mi(g_client, "MI_MM_Start", &g_mi.start) &&
           require_mi(g_client, "MI_MM_Stop", &g_mi.stop) &&
           require_mi(g_client, "MI_MM_Resume", &g_mi.resume) &&
           require_mi(g_client, "MI_MM_PushStream", &g_mi.push);
}

static bool load_audio(void) {
    if (!g_sound) g_sound = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (g_sound) bind_symbol(g_sound, "snd_pcm_delay", &g_alsa.delay);
    return g_sound && bind_symbol(g_sound, "snd_pcm_open", &g_alsa.open) &&
           bind_symbol(g_sound, "snd_pcm_set_params", &g_alsa.configure) &&
           bind_symbol(g_sound, "snd_pcm_writei", &g_alsa.write) &&
           bind_symbol(g_sound, "snd_pcm_prepare", &g_alsa.prepare) &&
           bind_symbol(g_sound, "snd_pcm_wait", &g_alsa.wait) && bind_symbol(g_sound, "snd_pcm_drop", &g_alsa.drop) &&
           bind_symbol(g_sound, "snd_pcm_close", &g_alsa.close);
}

static pcm_t *start_audio(void) {
    pcm_t *pcm = NULL;
    if (!load_audio() || g_alsa.open(&pcm, "tvavs", PCM_PLAYBACK, PCM_NONBLOCK) < 0 || !pcm) return NULL;
    const unsigned latency_us[] = { 40000, 60000, 100000 };
    for (size_t i = 0; i < sizeof(latency_us) / sizeof(latency_us[0]); ++i) {
        if (g_alsa.configure(pcm, PCM_S16_LE, PCM_INTERLEAVED, PCM_CHANNELS, PCM_RATE, 0, latency_us[i]) == 0)
            return pcm;
    }
    g_alsa.close(pcm);
    return NULL;
}

static bool accepted(status_t status) { return status <= 2; }

bool media_open_audio(void) {
    if (!g_session.initialized && !g_session.pcm) reset_metrics();
    if (!g_session.pcm) g_session.pcm = start_audio();
    return g_session.pcm != NULL;
}

static bool acquire_display(void) {
    const char *name = "MI_DISP_HD0";
    handle_t display = 0;
    if (g_mi.find_display(&name, &display) != 0 || !display) {
        const struct {
            uint32_t id;
            const char *name;
        } request = { 0, name };
        display = 0;
        status_t rc = g_mi.open_display(&request, &display);
        if (!accepted(rc)) return problem_code("DISP_Open", rc);
        if (!display) return problem("DISP_Open null");
        g_session.owns_display = true;
    }
    g_session.display = display;
    if (g_mi.aspect) g_mi.aspect(display, 2, 0);
    return true;
}

static void fit_display(void) {
    if (!g_mi.screen || !g_mi.position || !g_mi.apply) return;
    screen_rect_t screen = {0};
    handle_t display = g_session.display;
    if (!accepted(g_mi.screen(display, &screen)) || !screen.width || !screen.height) return;
    screen.x = screen.y = 0;
    if (accepted(g_mi.position(display, &screen))) g_mi.apply(display);
}

static bool start_video(bool use_aout, unsigned width, unsigned height, unsigned fps, bool hevc) {
    const struct {
        const char *name;
        uint32_t type;
    } request = { "Hotaru", 2 };
    handle_t decoder = 0;
    status_t rc = g_mi.open(&request, &decoder);
    if (!accepted(rc)) {
        /* An error may still return a handle belonging to another player. */
        g_busy = rc == MI_OPEN_BUSY;
        return problem_code("MM_Open", rc);
    }
    if (!decoder) return problem("MM_Open null");
    g_session.decoder = decoder;
    atomic_store(&g_terminal, UINT32_MAX);
    atomic_store(&g_active, decoder);
    const subscription_t events = { .notify = on_event, .mask = 0xf0000000U };
    rc = g_mi.subscribe(decoder, &events, g_session.token);
    if (!accepted(rc)) return problem_code("MM_Callback", rc);
    g_session.subscribed = true;
    if (!acquire_display()) return false;
    if (use_aout) {
        /* Some video planes expect an output route even for video-only input.
         * Game PCM is supplied separately through ALSA. */
        _Alignas(8) const uint32_t defaults[4] = {0};
        handle_t audio = 0;
        if (accepted(g_mi.aout_open(defaults, &audio))) g_session.aout = audio;
    }

    _Alignas(8) const video_format_t format = {
        .codec = hevc ? MI_H265 : MI_H264,
        .width = width,
        .height = height,
        .rate_millihz = fps * 1000,
        .flags = { [2] = 1, [3] = 1, [4] = 1 },
        .buffering = 4,
    };
    rc = g_mi.set(decoder, MI_FORMAT, &format);
    if (!accepted(rc)) return problem_code("MM_Format", rc);
    /* These hints are optional. The required format already declares live video. */
    const uint32_t video_only[2] = { 1, 0 };
    g_mi.set(decoder, MI_VIDEO_ONLY, video_only);
    g_mi.set(decoder, MI_LIVE, (const void *)(uintptr_t)1);
    _Alignas(8) const output_config_t output = {
        .video = 1, .mode = 7, .display = g_session.display, .audio = g_session.aout
    };
    rc = g_mi.start(decoder, &output);
    if (!accepted(rc)) return problem_code("MM_Start", rc);
    g_session.started = true;
    g_session.pts = -1;
    if (!healthy()) return false;
    fit_display();
    return healthy();
}

bool media_open(unsigned width, unsigned height, unsigned fps, bool hevc) {
    if (g_session.initialized || g_session.pcm) return false;
    reset_metrics();
    g_busy = false;
    g_error[0] = 0;
    if (!load_video()) return false;
    status_t rc = g_mi.system_init(NULL);
    if (!accepted(rc)) return problem_code("SYS_Init", rc);
    _Alignas(8) uint8_t caps[256] = {0}, audio_config[256] = {0};
    if (g_mi.display_caps) g_mi.display_caps(caps);
    bool use_aout = g_mi.aout_init && g_mi.aout_open && g_mi.aout_close &&
                    accepted(g_mi.aout_init(audio_config));
    rc = g_mi.init(NULL);
    if (!accepted(rc)) return problem_code("MM_Init", rc);
    g_session.initialized = true;
    if (!start_video(use_aout, width, height, fps, hevc)) {
        media_close();
        return false;
    }
    media_open_audio();
    return true;
}

/* Sample the optional presentation clock on the video worker. Unsupported
 * queries have no bearing on whether a firmware can actually play video. */
static void sample_clock(void) {
    if (!g_mi.get || g_session.no_clock || (g_session.pictures % 16)) return;
    _Alignas(8) int64_t time_info[8] = {-1};
    if (!accepted(g_mi.get(g_session.decoder, MI_TIME_INFO, NULL, time_info))) {
        g_session.no_clock = true;
        atomic_store(&metrics.clock_valid, 0);
        atomic_store(&metrics.lag_ms, 0);
        return;
    }
    int64_t clock = time_info[0];
    if (clock < 0 || clock > g_session.pts || g_session.pts - clock > UINT32_MAX) return;
    if (atomic_load(&metrics.clock_samples) && clock > g_session.previous_clock) {
        atomic_fetch_add(&metrics.clock_advances, 1);
        g_session.clock_still = 0;
        atomic_store(&metrics.clock_valid, 1);
    } else if (++g_session.clock_still >= 4) {
        atomic_store(&metrics.clock_valid, 0);
    }
    g_session.previous_clock = clock;
    atomic_store(&metrics.lag_ms, atomic_load(&metrics.clock_valid) ? (unsigned)(g_session.pts - clock) : 0);
    atomic_fetch_add(&metrics.clock_samples, 1);
}

bool media_video(const uint8_t *data, size_t size, uint32_t scheduled_ms, bool picture) {
    if (!g_session.started || !healthy()) return false;
    if (!data || size < 4 || size > UINT32_MAX || data[0] || data[1] ||
        (data[2] != 1 && (data[2] || data[3] != 1 || size < 5))) return problem("Annex B");

    /* A late header may have a raw arrival timestamp older than the last
     * scheduled picture. Keep packet monotonicity separate from picture time. */
    int64_t pts = g_session.pts + 1;
    int64_t picture_pts = g_session.picture_pts;
    uint32_t elapsed = scheduled_ms - g_session.last_picture;
    if (picture && g_session.pictures && elapsed <= INT32_MAX) {
        picture_pts += elapsed;
        if (picture_pts > pts) pts = picture_pts;
    }
    if (picture && g_session.pictures && !g_session.resumed) {
        if (atomic_load(&metrics.first_ready)) {
            status_t rc = g_mi.show(g_session.display, 1);
            if (!accepted(rc)) {
                g_session.failed = true;
                return problem_code("DISP_UnMute", rc);
            }
            rc = g_mi.resume(g_session.decoder);
            if (!accepted(rc)) {
                g_session.failed = true;
                return problem_code("MM_Resume", rc);
            }
            g_session.resumed = true;
            atomic_store(&metrics.resumed, 1);
        } else if (picture_pts > START_TIMEOUT_MS) {
            g_session.failed = true;
            return problem("FRAME_READY timeout");
        }
    }
    packet_t packet = { .pts_ms = pts, .payload = data, .bytes = (uint32_t)size, .track = 1 };
    if (picture && !g_session.pictures) {
        picture_pts = pts;
        atomic_store(&metrics.first_push, vidaa_time());
        atomic_store(&metrics.measuring, true);
    }
    status_t rc = g_mi.push(g_session.decoder, &packet);
    if (!accepted(rc)) {
        if (!g_session.pictures) atomic_store(&metrics.measuring, false);
        return problem_code("MM_PushStream", rc);
    }
    g_error[0] = 0;
    g_session.pts = pts;
    if (picture) {
        if (!g_session.pictures || elapsed <= INT32_MAX) g_session.last_picture = scheduled_ms;
        ++g_session.pictures;
        g_session.picture_pts = picture_pts;
        sample_clock();
    }
    return healthy();
}

bool media_audio(const int16_t *samples, size_t frames) {
    pcm_t *pcm = g_session.pcm;
    if (!pcm || !samples || !frames || frames > PCM_RATE) return false;
    /* Bound waits and recovery so an unplugged device cannot stall teardown. */
    unsigned waits = 0;
    bool prepared = false;
    while (frames) {
        long n = g_alsa.write(pcm, samples, frames);
        if (n > 0 && (size_t)n <= frames) {
            frames -= (size_t)n;
            samples += (size_t)n * PCM_CHANNELS;
        } else if (n == -EPIPE) {
            atomic_fetch_add(&metrics.pcm_underruns, 1);
            if (prepared || g_alsa.prepare(pcm) < 0) return false;
            prepared = true;
        } else if (n == -EAGAIN || n == -EINTR || n == 0) {
            if (++waits > 3 || g_alsa.wait(pcm, 5) < 0) return false;
        } else {
            return false;
        }
    }
    int observed = media_pcm_delay();
    if (observed >= 0) {
        unsigned delay = (unsigned)observed;
        atomic_store(&metrics.pcm_ms, delay);
        if (delay > atomic_load(&metrics.pcm_peak_ms)) atomic_store(&metrics.pcm_peak_ms, delay);
        atomic_fetch_add(&metrics.pcm_samples, 1);
    }
    return true;
}

void media_close(void) {
    atomic_store(&g_active, 0);
    if (g_session.started && !g_error[0]) healthy();
    if (g_session.pcm) {
        g_alsa.drop(g_session.pcm);
        g_alsa.close(g_session.pcm);
    }
    if (g_session.started) g_mi.stop(g_session.decoder);
    if (g_session.subscribed) {
        const uint32_t cancel[6] = { g_session.token[0], g_session.token[1] };
        g_mi.unsubscribe(g_session.decoder, cancel);
    }
    if (g_session.decoder) g_mi.close(g_session.decoder);
    if (g_session.aout) g_mi.aout_close(g_session.aout);
    if (g_session.owns_display) g_mi.close_display(g_session.display);
    if (g_session.initialized) g_mi.deinit();
    memset(&g_session, 0, sizeof(g_session));
}
