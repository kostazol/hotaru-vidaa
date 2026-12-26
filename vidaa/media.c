/* vidaa/media.c - MediaTek live H.264 video plane and nonblocking ALSA audio. */
#include "media.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdatomic.h>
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
#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(packet_t) == 32 && sizeof(subscription_t) == 24, "unexpected MI packet layout");
#endif

enum {
    MI_H264 = 2,
    MI_FORMAT = 0x1014,
    MI_VIDEO_ONLY = 0x1013,
    MI_LIVE = 0x1022,
    MI_STOPPED = 0x00,
    MI_ERROR = 0x02,
    MI_FRAME_READY = 0x13,
    MI_FRAME_SHOWN = 0x15,
    MI_FRAME_CHANGED = 0x16,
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
    status_t (*find_display)(const void *, handle_t *);
    status_t (*open_display)(const void *, handle_t *);
    status_t (*close_display)(handle_t);
    status_t (*show)(handle_t, uint32_t);
    status_t (*init)(void *);
    status_t (*deinit)(void);
    status_t (*open)(const void *, handle_t *);
    status_t (*close)(handle_t);
    status_t (*subscribe)(handle_t, const void *, void *);
    status_t (*unsubscribe)(handle_t, const void *);
    status_t (*set)(handle_t, uint32_t, const void *);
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
    int (*prepare)(pcm_t *);
    int (*wait)(pcm_t *, int);
    int (*drop)(pcm_t *);
    int (*close)(pcm_t *);
} g_alsa;

static struct {
    bool initialized, subscribed, owns_display, started, resumed;
    handle_t decoder, display;
    uint32_t token[8], last_arrival;
    int64_t pts;
    pcm_t *pcm;
} g_session;

/* The driver can call from its own thread. Never issue nested driver calls here. */
static _Atomic handle_t g_active;
static atomic_bool g_ready, g_failed;

static status_t on_event(handle_t decoder, uint32_t event, void *details, void *user) {
    (void)details;
    (void)user;
    if (!decoder || decoder != atomic_load(&g_active)) return 0;
    switch (event) {
        case MI_FRAME_READY:
        case MI_FRAME_SHOWN:
        case MI_FRAME_CHANGED: atomic_store(&g_ready, true); break;
        case MI_STOPPED:
        case MI_ERROR: atomic_store(&g_failed, true); break;
    }
    return 0;
}

/* Keep the driver resident across sessions. Its RPC threads can outlive a decoder. */
static void *g_system, *g_client, *g_sound;

static bool bind_symbol(void *library, const char *name, void *slot) {
    void *symbol = dlsym(library, name);
    if (!symbol) return false;
    memcpy(slot, &symbol, sizeof(symbol));
    return true;
}

static bool load_video(void) {
#ifndef LANPAD_MEDIA_TEST
    if (sizeof(void *) != 4 || access("/dev/binder", R_OK | W_OK) != 0) return false;
#endif
    if (!g_system) g_system = dlopen("/vendor/lib/utopia/libmi.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_system) return false;
    if (!g_client) g_client = dlopen("/vendor/lib/utopia/mi_ipc_client/libmi_client.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_client) return false;
    return bind_symbol(g_system, "MI_SYS_Init", &g_mi.system_init) &&
           bind_symbol(g_system, "MI_DISP_GetHandle", &g_mi.find_display) &&
           bind_symbol(g_system, "MI_DISP_Open", &g_mi.open_display) &&
           bind_symbol(g_system, "MI_DISP_Close", &g_mi.close_display) &&
           bind_symbol(g_system, "MI_DISP_SetUnMute", &g_mi.show) && bind_symbol(g_client, "MI_MM_Init", &g_mi.init) &&
           bind_symbol(g_client, "MI_MM_DeInit", &g_mi.deinit) && bind_symbol(g_client, "MI_MM_Open", &g_mi.open) &&
           bind_symbol(g_client, "MI_MM_Close", &g_mi.close) &&
           bind_symbol(g_client, "MI_MM_RegisterCallback", &g_mi.subscribe) &&
           bind_symbol(g_client, "MI_MM_UnRegisterCallback", &g_mi.unsubscribe) &&
           bind_symbol(g_client, "MI_MM_SetAttr", &g_mi.set) && bind_symbol(g_client, "MI_MM_Start", &g_mi.start) &&
           bind_symbol(g_client, "MI_MM_Stop", &g_mi.stop) && bind_symbol(g_client, "MI_MM_Resume", &g_mi.resume) &&
           bind_symbol(g_client, "MI_MM_PushStream", &g_mi.push);
}

static bool load_audio(void) {
    if (!g_sound) g_sound = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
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

static bool acquire_display(void) {
    const char *name = "MI_DISP_HD0";
    handle_t display = 0;
    if (g_mi.find_display(&name, &display) != 0 || !display) {
        const struct {
            uint32_t id;
            const char *name;
        } request = { 0, name };
        display = 0;
        if (!accepted(g_mi.open_display(&request, &display)) || !display) return false;
        g_session.owns_display = true;
    }
    g_session.display = display;
    return true;
}

static bool start_video(void) {
    const struct {
        const char *name;
        uint32_t type;
    } request = { "LanPad", 2 };
    handle_t decoder = 0;
    if (!accepted(g_mi.open(&request, &decoder)) || !decoder) return false;
    g_session.decoder = decoder;
    atomic_store(&g_ready, false);
    atomic_store(&g_failed, false);
    atomic_store(&g_active, decoder);
    const subscription_t events = { .notify = on_event, .mask = 0xf0000000U };
    if (!accepted(g_mi.subscribe(decoder, &events, g_session.token))) return false;
    g_session.subscribed = true;
    if (!acquire_display()) return false;

    _Alignas(8) const video_format_t format = {
        .codec = MI_H264,
        .width = 1280,
        .height = 720,
        .rate_millihz = 60000,
        .flags = { [2] = 1, [3] = 1, [4] = 1 },
        .buffering = 4,
    };
    const uint32_t video_only[2] = { 1, 0 };
    if (!accepted(g_mi.set(decoder, MI_FORMAT, &format)) || !accepted(g_mi.set(decoder, MI_VIDEO_ONLY, video_only)) ||
        !accepted(g_mi.set(decoder, MI_LIVE, (const void *)(uintptr_t)1)))
        return false;
    _Alignas(8) const output_config_t output = { .video = 1, .mode = 7, .display = g_session.display };
    if (!accepted(g_mi.start(decoder, &output))) return false;
    g_session.started = true;
    g_session.pts = -1;
    return !atomic_load(&g_failed);
}

bool media_open(void) {
    if (g_session.initialized || !load_video() || !accepted(g_mi.system_init(NULL)) || !accepted(g_mi.init(NULL)))
        return false;
    g_session.initialized = true;
    if (!start_video()) {
        media_close();
        return false;
    }
    g_session.pcm = start_audio();
    return true;
}

bool media_video(const uint8_t *data, size_t size, uint32_t arrival_ms) {
    if (!g_session.started || !data || size < 4 || size > UINT32_MAX || atomic_load(&g_failed)) return false;
    if (data[0] || data[1] || (data[2] != 1 && (data[2] || data[3] != 1 || size < 5))) return false;

    /* A delayed or repeated millisecond tick must never make the video clock run backwards. */
    int64_t pts = 0;
    if (g_session.pts >= 0) {
        uint32_t delta = arrival_ms - g_session.last_arrival;
        pts = g_session.pts + ((delta && delta <= INT32_MAX) ? delta : 1);
    }
    if (!g_session.resumed) {
        if (atomic_load(&g_ready)) {
            if (!accepted(g_mi.resume(g_session.decoder)) || !accepted(g_mi.show(g_session.display, 1))) {
                atomic_store(&g_failed, true);
                return false;
            }
            g_session.resumed = true;
        } else if (pts > START_TIMEOUT_MS) {
            atomic_store(&g_failed, true);
            return false;
        }
    }
    packet_t packet = { .pts_ms = pts, .payload = data, .bytes = (uint32_t)size, .track = 1 };
    if (!accepted(g_mi.push(g_session.decoder, &packet))) return false;
    g_session.pts = pts;
    g_session.last_arrival = arrival_ms;
    return !atomic_load(&g_failed);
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
        } else if (n == -EPIPE && !prepared) {
            if (g_alsa.prepare(pcm) < 0) return false;
            prepared = true;
        } else if (n == -EAGAIN || n == -EINTR || n == 0) {
            if (++waits > 3 || g_alsa.wait(pcm, 5) < 0) return false;
        } else {
            return false;
        }
    }
    return true;
}

void media_close(void) {
    atomic_store(&g_active, 0);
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
    if (g_session.owns_display) g_mi.close_display(g_session.display);
    if (g_session.initialized) g_mi.deinit();
    memset(&g_session, 0, sizeof(g_session));
}
