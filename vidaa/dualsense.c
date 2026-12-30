/* Report layout from Linux hid-playstation / SDL HIDAPI PS5 and the public
 * Bluetooth 0x32 haptics format (DualPlay, SAxense). No feature writes. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "dualsense.h"
#include "../src/input/dstrigger.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/hidraw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef HIDIOCGRAWUNIQ
#define HIDIOCGRAWUNIQ(len) _IOC(_IOC_READ, 'H', 0x08, len)
#endif

static bool supported(const DualSenseIdentity *id) {
    return id->vendor == 0x054c && (id->product == 0x0ce6 || id->product == 0x0df2) &&
           (id->bus == BUS_USB || id->bus == BUS_BLUETOOTH);
}
bool dualsense_same_identity(const DualSenseIdentity *a, const DualSenseIdentity *b) {
    if (!supported(a) || a->bus != b->bus || a->vendor != b->vendor || a->product != b->product) return false;
    if (*a->unique && *b->unique) return !strcasecmp(a->unique, b->unique);
    return *a->physical && *b->physical && !strcmp(a->physical, b->physical);
}
static void append_crc(uint8_t *report, size_t n) {
    const uint8_t seed = 0xa2;
    uint32_t crc = ds_crc32(ds_crc32(0, &seed, 1), report, n - 4);
    for (unsigned i = 0; i < 4; ++i) report[n - 4 + i] = (uint8_t)(crc >> (8 * i));
}
static const TriggerEffects clear_effects = {.left = {DS_TRIGGER_OFF}, .right = {DS_TRIGGER_OFF}};
static uint8_t trigger_power(DualSenseTriggerLevel level) {
    switch (level) {
        case DS_LEVEL_WEAK: return DS_POWER_WEAK;
        case DS_LEVEL_MEDIUM: return DS_POWER_MEDIUM;
        default: return DS_POWER_STRONG;
    }
}
static uint8_t player_led_mask(uint8_t player) {
    /* Linux hid-playstation DualSense 5-LED indicator masks. */
    switch (player) {
        case 1: return 0x04;
        case 2: return 0x0a;
        case 3: return 0x15;
        case 4: return 0x1b;
        default: return 0x00;
    }
}
size_t dualsense_output_report(uint8_t out[78], bool bluetooth, unsigned seq,
                               const TriggerEffects *effects, DualSenseTriggerLevel level, const DualSenseLed *led) {
    _Static_assert(DS_REPORT_MAX == 78 && sizeof(ds_trigger_t) == sizeof effects->left, "Hotaru trigger layout");
    if (level == DS_LEVEL_OFF) effects = &clear_effects;
    ds_trigger_t left, right;
    memcpy(&left, effects->left, sizeof left);
    memcpy(&right, effects->right, sizeof right);
    /* Hotaru clears all DS_REPORT_MAX bytes. VIDAA accepts the padded 63-byte
     * USB descriptor only, even though its trigger fields fit in 48 bytes. */
    size_t n = ds_trigger_report(out, bluetooth, seq, &left, &right, trigger_power(level));
    uint8_t *common = out + (bluetooth ? 3 : 1);
    if (led) {
        if (led->set_rgb) {
            common[1] |= 0x04;
            common[38] |= 0x02;
            common[41] = 0x02;
            common[44] = led->red;
            common[45] = led->green;
            common[46] = led->blue;
        }
        if (led->set_player) {
            common[1] |= 0x10;
            common[43] = player_led_mask(led->player);
        }
    }
    if (bluetooth && led) append_crc(out, n);
    return bluetooth ? n : 63;
}
void dualsense_haptic_report(uint8_t out[142], unsigned seq, unsigned packet, const int16_t pcm[64]) {
    memset(out, 0, 142);
    out[0] = 0x32; out[1] = (seq & 15) << 4;
    out[2] = 0x91; out[3] = 7; out[4] = 0xfe;
    memset(out + 5, 48, 5);
    out[10] = (uint8_t)packet; out[11] = 0x92; out[12] = 64;
    for (unsigned i = 0; i < 64; ++i) out[13 + i] = (uint16_t)pcm[i] >> 8;
    append_crc(out, 142);
}
unsigned dualsense_output_bytes(const uint8_t *desc, size_t size, unsigned wanted) {
    unsigned report_id = 0, bits = 0, count = 0, total = 0;
    for (size_t pos = 0; pos < size;) {
        unsigned tag = desc[pos++];
        if (tag == 0xfe) return 0;
        unsigned n = tag & 3; if (n == 3) n = 4;
        if (n > size - pos) return 0;
        uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) v |= (uint32_t)desc[pos++] << (8 * i);
        switch (tag & 0xfc) {
            case 0x74: bits = v; break;
            case 0x84: report_id = v; break;
            case 0x94: count = v; break;
            case 0xa4: case 0xb4: return 0; /* unknown global stack */
            case 0x90:
                if (report_id == wanted) {
                    if ((uint64_t)bits * count > 8192 || (uint64_t)bits * count + total > 8192) return 0;
                    total += bits * count;
                }
                break;
            default: break;
        }
    }
    return total && !(total % 8) ? total / 8 + !!wanted : 0;
}

/* 3000 Hz stereo, 32 frames per 10.667 ms report. TV logs show Wi-Fi
 * delivery bursts of 99-111 ms (~300 frames). Keep up to 128 ms queued so a
 * whole burst plays out instead of being trimmed, and bound the ring at
 * ~170 ms so haptics never drift far behind the 100-150 ms video buffer. */
enum { RING = 512, HIGH_WATER = 384, PERIOD_US = 10667 };
typedef struct {
    pthread_mutex_t lock;
    bool worker, attached, active, waveform;
    unsigned generation, revision;
    DualSenseIdentity identity;
    TriggerEffects effect;
    DualSenseLed led;
    int16_t ring[RING * 2];
    unsigned head, count;
    DualSenseStatus status;
} DualSenseSlot;
#define DS_INIT {.lock = PTHREAD_MUTEX_INITIALIZER, .effect = {.left = {DS_TRIGGER_OFF}, .right = {DS_TRIGGER_OFF}}}
static DualSenseSlot g_ds[DUALSENSE_SLOTS] = {DS_INIT, DS_INIT, DS_INIT, DS_INIT};
static void clear_ring(DualSenseSlot *s) { s->head = s->count = 0; }
static uint64_t usec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
typedef struct _snd_pcm pcm_t;
typedef struct {
    int fd;
    bool bt, wave;
    unsigned seq, packet, node;
    void *sound;
    pcm_t *pcm;
    int (*open_pcm)(pcm_t **, const char *, int, int);
    int (*params)(pcm_t *, int, int, unsigned, unsigned, int, unsigned);
    long (*write_pcm)(pcm_t *, const void *, unsigned long);
    int (*prepare)(pcm_t *);
    int (*drop)(pcm_t *);
    int (*close_pcm)(pcm_t *);
} Output;
static bool send_effect(Output *out, const TriggerEffects *effect, DualSenseTriggerLevel level, const DualSenseLed *led) {
    uint8_t report[78];
    size_t n = dualsense_output_report(report, out->bt, out->seq++, effect, level, led);
    return write(out->fd, report, n) == (ssize_t)n;
}
static bool prepare_wave(Output *out, DualSenseTriggerLevel level) {
    if (!out->bt) return true;
    uint8_t report[78] = {0x31, (out->seq++ & 15) << 4, 0x10};
    /* The HD path request also sets the power flag (0x40). A zero here
     * would silently undo Weak or Medium whenever a waveform starts. */
    report[4] = 0x60;
    report[3 + 36] = trigger_power(level);
    append_crc(report, sizeof report);
    return write(out->fd, report, sizeof report) == (ssize_t)sizeof report;
}
static bool send_wave(Output *out, const int16_t pcm[64]) {
    if (out->bt) {
        uint8_t report[142];
        dualsense_haptic_report(report, out->seq++, out->packet++, pcm);
        return write(out->fd, report, sizeof report) == (ssize_t)sizeof report;
    }
    /* USB PCM routes channels 3 and 4 to actuators. Front stereo stays silent. */
    int16_t frames[512 * 4] = {0};
    for (unsigned i = 0; i < 512; ++i) {
        unsigned sample = i / 16, fraction = i % 16;
        for (unsigned ch = 0; ch < 2; ++ch) {
            int a = pcm[2 * sample + ch];
            int b = pcm[2 * (sample < 31 ? sample + 1 : sample) + ch];
            frames[i * 4 + 2 + ch] = (int16_t)(a + (b - a) * (int)fraction / 16);
        }
    }
    long written = out->write_pcm(out->pcm, frames, 512);
    if (written == -EPIPE && out->prepare(out->pcm) == 0)
        written = out->write_pcm(out->pcm, frames, 512);
    return written == 512;
}
static bool usb_parent(const char *source, char result[4096]) {
    if (!realpath(source, result)) return false;
    for (;;) {
        char path[4096];
        if (snprintf(path, sizeof path, "%s/idVendor", result) >= (int)sizeof path) return false;
        if (!access(path, R_OK)) return true;
        char *end = strrchr(result, '/');
        if (!end || end == result) return false;
        *end = 0;
    }
}
static void usb_audio(Output *out) {
    char path[96], parent[4096];
    snprintf(path, sizeof path, "/sys/class/hidraw/hidraw%u/device", out->node);
    if (!usb_parent(path, parent)) return;
    for (unsigned card = 0; card < 32; ++card) {
        char candidate[4096];
        snprintf(path, sizeof path, "/sys/class/sound/card%u/device", card);
        if (!usb_parent(path, candidate) || strcmp(parent, candidate)) continue;
        out->sound = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!out->sound) return;
#define LOAD(member, symbol) do { *(void **)(&out->member) = dlsym(out->sound, symbol); if (!out->member) return; } while (0)
        LOAD(open_pcm, "snd_pcm_open"); LOAD(params, "snd_pcm_set_params");
        LOAD(write_pcm, "snd_pcm_writei"); LOAD(prepare, "snd_pcm_prepare");
        LOAD(drop, "snd_pcm_drop"); LOAD(close_pcm, "snd_pcm_close");
#undef LOAD
        snprintf(path, sizeof path, "hw:%u,0", card);
        pcm_t *pcm = NULL;
        if (out->open_pcm(&pcm, path, 0, 1) == 0) {
            if (out->params(pcm, 2, 3, 4, 48000, 0, 40000) == 0) {
                out->pcm = pcm; out->wave = true;
            } else out->close_pcm(pcm);
        }
        return;
    }
}
static void close_output(Output *out) {
    if (out->fd >= 0) {
        (void)send_effect(out, &clear_effects, DS_LEVEL_OFF, NULL);
        if (out->wave && out->bt) {
            const int16_t silence[64] = {0};
            (void)send_wave(out, silence);
            (void)send_wave(out, silence);
        }
        close(out->fd);
    }
    if (out->pcm) { out->drop(out->pcm); out->close_pcm(out->pcm); }
    if (out->sound) dlclose(out->sound);
    *out = (Output){.fd = -1};
}
static Output open_output(const DualSenseIdentity *wanted) {
    Output out = {.fd = -1};
    for (unsigned i = 0; i < 64; ++i) {
        char path[40];
        snprintf(path, sizeof path, "/dev/hidraw%u", i);
        int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) continue;
        struct hidraw_devinfo info = {0};
        struct stat st;
        DualSenseIdentity id = {0};
        if (!fstat(fd, &st) && S_ISCHR(st.st_mode) && !ioctl(fd, HIDIOCGRAWINFO, &info)) {
            id.bus = info.bustype; id.vendor = info.vendor; id.product = info.product;
            if (ioctl(fd, HIDIOCGRAWUNIQ(sizeof id.unique), id.unique) < 0) id.unique[0] = 0;
            if (ioctl(fd, HIDIOCGRAWPHYS(sizeof id.physical), id.physical) < 0) id.physical[0] = 0;
            id.unique[sizeof id.unique - 1] = id.physical[sizeof id.physical - 1] = 0;
            char *suffix = strstr(id.physical, "/input"); if (suffix) *suffix = 0;
            if (dualsense_same_identity(wanted, &id)) {
                int size = 0;
                struct hidraw_report_descriptor desc = {0};
                if (!ioctl(fd, HIDIOCGRDESCSIZE, &size) && size > 0 && (size_t)size <= sizeof desc.value) {
                    desc.size = (uint32_t)size;
                    if (!ioctl(fd, HIDIOCGRDESC, &desc)) {
                        bool bt = id.bus == BUS_BLUETOOTH;
                        if (dualsense_output_bytes(desc.value, desc.size, bt ? 0x31 : 0x02) == (bt ? 78 : 63)) {
                            out = (Output){.fd=fd,.bt=bt,.node=i};
                            if (bt) out.wave = dualsense_output_bytes(desc.value, desc.size, 0x32) == 142;
                            else usb_audio(&out);
                            return out;
                        }
                    }
                }
            }
        }
        close(fd);
    }
    return out;
}

static void *output_worker(void *arg) {
    DualSenseSlot *s = arg;
    Output out = {.fd = -1};
    unsigned generation = 0, revision = 0, tail = 0;
    bool was_active = false, was_wave = false;
    uint64_t retry_at = 0, next = 0;
    for (;;) {
        uint64_t now = usec();
        pthread_mutex_lock(&s->lock);
        bool attached = s->attached, active = s->active && attached, waveform = active && s->waveform;
        unsigned selected = s->generation, effect_revision = s->revision;
        DualSenseIdentity id = s->identity;
        TriggerEffects effects = s->effect;
        DualSenseTriggerLevel level = s->status.trigger_level;
        DualSenseLed led = s->led;
        pthread_mutex_unlock(&s->lock);
        if (selected != generation) {
            close_output(&out);
            generation = selected;
            retry_at = next = 0;
            was_active = was_wave = false;
            tail = 0;
        }
        if (attached && active && out.fd < 0 && now >= retry_at) {
            out = open_output(&id);
            retry_at = now + 5000000;
            pthread_mutex_lock(&s->lock);
            bool still_selected = s->generation == generation && s->attached && s->active;
            pthread_mutex_unlock(&s->lock);
            if (!still_selected) close_output(&out);
            if (out.fd >= 0) { was_active = false; revision = effect_revision - 1; }
        }
        bool failed = false;
        unsigned sent_effect = 0, sent_wave = 0, dropped = 0;
        if (out.fd >= 0) {
            if (!active && was_active) {
                DualSenseLed clear_led = {.set_rgb = led.set_rgb, .set_player = led.set_player};
                failed = !send_effect(&out, &clear_effects, DS_LEVEL_OFF,
                                      clear_led.set_rgb || clear_led.set_player ? &clear_led : NULL);
            } else if (active && (!was_active || revision != effect_revision)) {
                failed = !send_effect(&out, &effects, level, led.set_rgb || led.set_player ? &led : NULL);
                sent_effect = !failed;
                revision = effect_revision;
            }
            if (was_wave && !waveform && out.wave) {
                int16_t silence[64] = {0};
                failed |= !send_wave(&out, silence);
                if (out.pcm) { out.drop(out.pcm); out.prepare(out.pcm); }
                next = 0; tail = 0;
            }
            if (waveform && out.wave && !failed) {
                int16_t samples[64] = {0};
                bool start_wave = false;
                pthread_mutex_lock(&s->lock);
                if (s->generation == generation && s->active && s->waveform &&
                    (s->count || tail) && now >= next) {
                    if (s->count > HIGH_WATER) {
                        dropped = s->count - HIGH_WATER;
                        s->head = (s->head + dropped) % RING;
                        s->count -= dropped;
                    }
                    unsigned taken = s->count < 32 ? s->count : 32;
                    for (unsigned i = 0; i < taken; ++i) {
                        unsigned at = (s->head + i) % RING;
                        samples[i * 2] = s->ring[at * 2];
                        samples[i * 2 + 1] = s->ring[at * 2 + 1];
                    }
                    s->head = (s->head + taken) % RING;
                    s->count -= taken;
                    start_wave = taken && !tail;
                    if (taken) tail = 2; else --tail;
                    if (!next || now - next > 2 * PERIOD_US) next = now;
                    next += PERIOD_US;
                    sent_wave = 1;
                }
                pthread_mutex_unlock(&s->lock);
                if (sent_wave) {
                    /* Restore the HD path when a new waveform begins. */
                    failed = (start_wave && !prepare_wave(&out, level)) || !send_wave(&out, samples);
                    sent_wave = !failed;
                }
            }
            if (failed) { close_output(&out); retry_at = now + 5000000; }
        }
        was_active = active && out.fd >= 0;
        was_wave = waveform && out.wave;
        bool draining = false;
        pthread_mutex_lock(&s->lock);
        if (s->generation == generation) {
            s->status.triggers = out.fd >= 0;
            s->status.hd = out.fd >= 0 && out.wave;
            s->status.effects += sent_effect;
            s->status.haptic_reports += sent_wave;
            s->status.errors += failed;
            s->status.dropped += dropped;
            if (!s->status.hd || !s->waveform) clear_ring(s);
            draining = s->count || tail;
        }
        pthread_mutex_unlock(&s->lock);
        /* Sleep until the next report deadline while a waveform is draining so
         * Bluetooth 0x32 reports keep a steady 10.667 ms cadence, but stay at
         * a gentle 2 ms idle poll during silent stretches of gameplay. */
        long wait_us = was_wave ? 2000 : 8000;
        if (was_wave && draining) {
            uint64_t after = usec();
            wait_us = next > after ? (long)(next - after) : 250;
            if (wait_us > 4000) wait_us = 4000;
            if (wait_us < 250) wait_us = 250;
        }
        struct timespec nap = {.tv_nsec = wait_us * 1000};
        nanosleep(&nap, NULL);
    }
    return NULL;
}
void dualsense_attach_slot(unsigned slot, const DualSenseIdentity *identity) {
    if (slot >= DUALSENSE_SLOTS || !identity || !supported(identity) ||
        (!*identity->unique && !*identity->physical)) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    if (!s->worker) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, output_worker, s) != 0) { pthread_mutex_unlock(&s->lock); return; }
        pthread_detach(thread);
        s->worker = true;
    }
    s->identity = *identity;
    s->attached = true;
    ++s->generation;
    s->status.triggers = s->status.hd = false;
    clear_ring(s);
    pthread_mutex_unlock(&s->lock);
}
void dualsense_detach_slot(unsigned slot) {
    if (slot >= DUALSENSE_SLOTS) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    s->attached = s->active = s->waveform = false;
    ++s->generation;
    s->status.triggers = s->status.hd = false;
    clear_ring(s);
    pthread_mutex_unlock(&s->lock);
}
void dualsense_play_slot(unsigned slot, bool active, bool haptics) {
    if (slot >= DUALSENSE_SLOTS) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    s->active = active;
    s->waveform = active && haptics;
    if (!s->waveform) clear_ring(s);
    pthread_mutex_unlock(&s->lock);
}
void dualsense_reset_slot(unsigned slot) {
    if (slot >= DUALSENSE_SLOTS) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    s->effect = clear_effects;
    s->led = (DualSenseLed){0};
    ++s->revision;
    s->active = s->waveform = false;
    /* A player joining mid-stream inherits the current console setting. */
    s->status = (DualSenseStatus){.trigger_level = s->status.trigger_level};
    clear_ring(s);
    pthread_mutex_unlock(&s->lock);
}
void dualsense_trigger_intensity(DualSenseTriggerLevel level) {
    for (unsigned slot = 0; slot < DUALSENSE_SLOTS; ++slot) {
        DualSenseSlot *s = &g_ds[slot];
        pthread_mutex_lock(&s->lock);
        if (s->status.trigger_level != level) {
            s->status.trigger_level = level;
            ++s->revision;
        }
        pthread_mutex_unlock(&s->lock);
    }
}
void dualsense_trigger_slot(unsigned slot, const TriggerEffects *effects) {
    if (slot >= DUALSENSE_SLOTS || !effects) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    ++s->status.effects_received;
    /* Remember the game's latest request even while disabled or unplugged.
     * Enabling triggers again replays each seat's own effect. */
    if (memcmp(&s->effect, effects, sizeof *effects)) {
        s->effect = *effects;
        if (s->status.trigger_level != DS_LEVEL_OFF) ++s->revision;
    }
    pthread_mutex_unlock(&s->lock);
}
void dualsense_lightbar_slot(unsigned slot, uint8_t red, uint8_t green, uint8_t blue) {
    if (slot >= DUALSENSE_SLOTS) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    if (!s->led.set_rgb || s->led.red != red || s->led.green != green || s->led.blue != blue) {
        s->led.set_rgb = true;
        s->led.red = red;
        s->led.green = green;
        s->led.blue = blue;
        ++s->revision;
    }
    pthread_mutex_unlock(&s->lock);
}
void dualsense_player_leds_slot(unsigned slot, uint8_t player) {
    if (slot >= DUALSENSE_SLOTS) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    if (!s->led.set_player || s->led.player != player) {
        s->led.set_player = true;
        s->led.player = player;
        ++s->revision;
    }
    pthread_mutex_unlock(&s->lock);
}
void dualsense_samples_slot(unsigned slot, const uint8_t *pcm, size_t bytes) {
    if (slot >= DUALSENSE_SLOTS || !pcm || bytes % 4) return;
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    ++s->status.haptics_received;
    if (s->status.hd && s->waveform && s->active) for (size_t i = 0; i < bytes; i += 4) {
        if (s->count == RING) { s->head = (s->head + 1) % RING; --s->count; ++s->status.dropped; }
        unsigned at = (s->head + s->count) % RING;
        s->ring[at * 2] = (int16_t)((uint16_t)pcm[i] | (uint16_t)pcm[i+1] << 8);
        s->ring[at * 2 + 1] = (int16_t)((uint16_t)pcm[i+2] | (uint16_t)pcm[i+3] << 8);
        ++s->count;
    }
    pthread_mutex_unlock(&s->lock);
}
DualSenseStatus dualsense_status_slot(unsigned slot) {
    if (slot >= DUALSENSE_SLOTS) return (DualSenseStatus){0};
    DualSenseSlot *s = &g_ds[slot];
    pthread_mutex_lock(&s->lock);
    DualSenseStatus result = s->status;
    pthread_mutex_unlock(&s->lock);
    return result;
}
