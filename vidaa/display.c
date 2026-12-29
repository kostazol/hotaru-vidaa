/* vidaa/display.c - VIDAA DirectFB window. Do not mix the TV ABI with desktop libdirectfb headers. */
#include "display.h"
#include "software.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ARM32 method layout for the VIDAA 1.4 runtime. Use its Lock, not Lock2.
 * See also the public alvidaa dfb_abi definitions for the common calls.
 * No global layer or exclusive-mode changes. */
typedef struct {
    unsigned flags, caps;
    int width, height;
    unsigned format, x, y, surface_caps, parent, options, reserved[12];
} WindowDesc;

typedef struct {
    void *base[4];
    int (*release)(void *);
} Base;
typedef struct {
    Base base;
    void *skip[9];
    int (*layer)(void *, unsigned, void **);
} Root;
typedef struct {
    Base base;
    void *skip[28];
    int (*window)(void *, const WindowDesc *, void **);
} Layer;
typedef struct {
    Base base;
    void *skip[4];
    int (*destroy)(void *);
    int (*surface)(void *, void **);
    void *resize_surface;
    int (*create_events)(void *, void **);
    void *attach_events;
    int (*detach_events)(void *, void *);
    void *more[7];
    int (*opacity)(void *, uint8_t);
    void *stacking[11];
    int (*lower_to_bottom)(void *);
    void *skip_focus[4];
    int (*request_focus)(void *);
} Window;
/* Read only the window event prefix. GetEvent writes a full DFBEvent union. */
typedef union {
    struct {
        uint32_t event_class, type, flags, unused[9], key_id, key_symbol;
    } window;
    uint64_t storage[32];
} Event;
typedef struct {
    Base base;
    int (*reset)(void *);
    void *wait[2];
    int (*get)(void *, Event *);
} EventBuffer;
typedef struct {
    Base base;
    void *skip[2];
    int (*size)(void *, int *, int *);
    void *skip_size;
    int (*format)(void *, unsigned *);
    void *skip_format[6];
    int (*lock)(void *, unsigned, void **, int *);
    void *lock2;
    int (*unlock)(void *);
    int (*flip)(void *, void *, unsigned);
} Surface;

enum { ARGB = 0x00418c04, SIZE_POSITION_FORMAT = 0x3e, WRITE_ONLY = 2 };
enum {
    WINDOW_EVENT = 2, GOT_FOCUS = 0x10, LOST_FOCUS = 0x20, KEY_DOWN = 0x100, KEY_UP = 0x200,
    WINDOW_REPEAT = 0x10, ID_ZERO = 0xf61b, KEYPAD_ZERO = 0xf66b, ECHO_MS = 100, KEY_LIMIT = 32,
    ID_ENTER = 0xf646, KEYPAD_ENTER = 0xf661, SYMBOL_OK = 0xf00b, SYMBOL_SELECT = 0xf00c
};
typedef struct {
    uint32_t time;
    unsigned pending;
    bool window;
} DigitEcho;
static DigitEcho g_echo[10];
static DigitEcho g_ok;
static struct {
    VidaaKey keys[KEY_LIMIT];
    unsigned head, size;
    uint32_t since;
    bool waiting, group_started;
} g_input;
static unsigned g_held;
static bool g_requested, g_unfocused;
static EventBuffer *g_events;
static Root *g_root;
static Layer *g_layer;
static Window *g_window;
static Surface *g_surface;
static uint32_t *g_image;
static int g_w, g_h;

bool display_open(void) {
    void *lib = dlopen("/basic/lib/directfb/libdirectfb-1.4.so.0.2.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return false;
    const unsigned *major = dlsym(lib, "directfb_major_version"), *minor = dlsym(lib, "directfb_minor_version");
    int (*init)(int *, char ***) = dlsym(lib, "DirectFBInit");
    int (*option)(const char *,const char *) = dlsym(lib, "DirectFBSetOption");
    int (*create)(void **) = dlsym(lib, "DirectFBCreate");
    if (!major || !minor || *major != 1 || *minor != 4 || !init || !create || !option) return false;
    int argc = 1;
    char program[] = "hotaru";
    char *args[] = {program, NULL}, **argv = args;
    if (init(&argc, &argv) || option("module-dir", "/basic/lib/directfb/directfb-1.4-0")) return false;
    void *p = NULL;
    if (create(&p) || !p) return false;
    g_root = p;
    p = NULL;
    if (g_root->layer(g_root, 1, &p) || !p) return false;
    g_layer = p;
    int width = 1920, height = 1080;
    FILE *screen = fopen("/sys/class/graphics/fb0/virtual_size", "r");
    if (screen) {
        int x, y;
        if (fscanf(screen, "%d,%d", &x, &y) == 2 && x == 1280 && y >= 720) {
            width = 1280;
            height = 720;
        }
        fclose(screen);
    }
    WindowDesc desc = {.flags = SIZE_POSITION_FORMAT, .width = width, .height = height, .format = ARGB};
    p = NULL;
    if (g_layer->window(g_layer, &desc, &p) || !p) return false;
    g_window = p;
    /* Keep system volume and source overlays above the app. */
    if (g_window->lower_to_bottom) g_window->lower_to_bottom(g_window);
    p = NULL;
    if (g_window->surface(g_window, &p) || !p) return false;
    g_surface = p;
    /* Window-local events complement evdev. The on-screen keypad works without them. */
    p = NULL;
    if (g_window->create_events && !g_window->create_events(g_window, &p)) g_events = p;
    unsigned format;
    if (g_surface->size(g_surface, &g_w, &g_h) || g_w != width || g_h != height ||
        g_surface->format(g_surface, &format) || format != ARGB) return false;
    g_image = malloc((size_t)g_w*g_h*4);
    return g_image != NULL;
}

bool display_present(const Model *m) {
    bool playing = m->page == PLAYING && !m->stream_menu && !m->display_blocked;
    bool cpu = playing && m->video.software;
    bool overlay = m->low_battery ||
                   (m->settings.stats_corner > STATS_OFF && m->settings.stats_corner < STATS_COUNT);
    if (playing && !cpu && !overlay) {
        g_requested = false;
        return !g_window->opacity(g_window, 0);
    }
    if (cpu && !software_pending()) return true;
    if (!cpu) vidaa_draw(m, g_image, g_w, g_h);
    void *frame = NULL;
    int pitch = 0;
    if (g_surface->lock(g_surface, WRITE_ONLY, &frame, &pitch)) return false;
    bool valid = frame && pitch >= 4*g_w && pitch <= 65536;
    if (valid && cpu) {
        valid = software_draw(frame, pitch, g_w, g_h);
        if (valid && overlay && !(pitch % 4))
            vidaa_draw_overlay(m, frame, g_w, g_h, pitch / 4);
    }
    else if (valid) {
        for (int y = 0; y < g_h; ++y)
            memcpy((uint8_t *)frame + y*pitch, g_image + g_w*y, g_w*4);
    }
    if (g_surface->unlock(g_surface) || !valid || g_surface->flip(g_surface, NULL, 0)) return false;
    if ((!cpu || !g_requested) && g_window->opacity(g_window, 255)) return false;
    if (cpu) remote_software_presented();
    if (g_events && !g_requested && g_window->request_focus) {
        g_requested = !g_window->request_focus(g_window);
    }
    return true;
}

static void clear_digits(void) {
    g_held = 0;
    memset(g_echo, 0, sizeof g_echo);
    memset(&g_input, 0, sizeof g_input);
    g_ok = (DigitEcho){0};
}

void display_reset_input(void) {
    clear_digits();
    g_requested = false;
    g_unfocused = false;
    if (g_events && g_events->reset) g_events->reset(g_events);
}

static int window_digit(unsigned symbol, unsigned id) {
    if (symbol >= '0' && symbol <= '9') return (int)(symbol - '0');
    if (id >= ID_ZERO && id < ID_ZERO + 10) return (int)(id - ID_ZERO);
    if (id >= KEYPAD_ZERO && id < KEYPAD_ZERO + 10) return (int)(id - KEYPAD_ZERO);
    return -1;
}

/* Match each press to at most one copy on the other channel. A quick second
 * press on the same channel is a new digit, even in the same frame. */
static bool consume_echo(DigitEcho *echo, bool window) {
    if (vidaa_time() - echo->time > ECHO_MS) echo->pending = 0;
    if (echo->pending && window != echo->window) {
        --echo->pending;
        return true;
    }
    return false;
}

static void send_key(Model *m, VidaaKey key, bool window) {
    DigitEcho *echo = key == VIDAA_OK ? &g_ok : &g_echo[key - VIDAA_0];
    if (consume_echo(echo, window)) return;
    echo->window = window;
    echo->time = vidaa_time();
    ++echo->pending;
    vidaa_key(m, key);
}

static void window_keys(bool editing) {
    /* Read focus events even when a group is waiting for its evdev separator.
     * Leave excess events in DirectFB instead of dropping the next digits. */
    for (int i = 0; g_events && g_events->get && i < KEY_LIMIT && g_input.size < KEY_LIMIT; ++i) {
        Event ev = {0};
        if (g_events->get(g_events, &ev)) break;
        if (ev.window.event_class != WINDOW_EVENT) continue;
        unsigned type = ev.window.type;
        if (type == LOST_FOCUS || type == GOT_FOCUS) {
            g_unfocused = type == LOST_FOCUS;
            if (g_unfocused) clear_digits();
            continue;
        }
        if (!editing || g_unfocused || (type != KEY_DOWN && type != KEY_UP)) continue;
        unsigned symbol = ev.window.key_symbol, id = ev.window.key_id;
        bool ok = symbol == '\r' || symbol == SYMBOL_OK || symbol == SYMBOL_SELECT ||
                  id == ID_ENTER || id == KEYPAD_ENTER;
        int n = window_digit(symbol, id);
        if (n < 0 && !ok) continue;
        unsigned bit = ok ? 0 : 1u << n;
        if (type == KEY_UP) g_held &= ~bit;
        else if (!(g_held & bit) && !(ev.window.flags & WINDOW_REPEAT)) {
            g_held |= bit;
            g_input.keys[(g_input.head + g_input.size) % KEY_LIMIT] = ok ? VIDAA_OK : (VidaaKey)(VIDAA_0 + n);
            ++g_input.size;
        }
    }
}

static bool editing_field(const Model *m) {
    return vidaa_editing(m->page) || m->page == DIAGNOSTICS;
}

static void pop_key(void) {
    g_input.head = (g_input.head + 1) % KEY_LIMIT;
    --g_input.size;
    g_input.waiting = false;
}

void display_input(Model *m, VidaaKey key) {
    bool editing = editing_field(m);
    if (!editing) clear_digits();
    window_keys(editing);
    if (editing && key == VIDAA_OK && (g_unfocused || consume_echo(&g_ok, false))) key = VIDAA_NONE;
    /* DirectFB may lead evdev by several polls or deliver an entire IP in
     * one batch. Never move a digit across a pending OK. An evdev OK that
     * arrived first is paired just like a digit. In IP forms only, allow a
     * window-only separator after a bounded wait and absorb its late echo. */
    while (g_input.size && editing_field(m)) {
        VidaaKey next = g_input.keys[g_input.head];
        if (next != VIDAA_OK) {
            send_key(m, next, true);
            g_input.group_started = true;
        } else if (!consume_echo(&g_ok, true)) {
            if (key == VIDAA_OK) {
                g_input.group_started = false;
                pop_key();
                vidaa_key(m, VIDAA_OK);
                return; /* process the next group on the next poll */
            }
            if (!g_input.waiting) {
                g_input.waiting = true;
                g_input.since = vidaa_time();
            }
            /* An isolated window OK might be the press that opened the form.
             * Only use the fallback after actual window digits in this group. */
            bool separator = g_input.group_started && vidaa_ip_field(m->page);
            /* A digit from the next group proves the separator came first,
             * unless it is still an evdev copy of the preceding digits. */
            if (key >= VIDAA_0 && key <= VIDAA_9 && consume_echo(&g_echo[key - VIDAA_0], false))
                key = VIDAA_NONE;
            bool next_digit = key >= VIDAA_0 && key <= VIDAA_9;
            if (!(separator && next_digit) && vidaa_time() - g_input.since < ECHO_MS) break;
            if (separator) send_key(m, next, true);
        }
        if (next == VIDAA_OK) g_input.group_started = false;
        pop_key();
    }
    if (key >= VIDAA_0 && key <= VIDAA_9) {
        if (editing_field(m) && !g_unfocused) send_key(m, key, false);
    } else if (editing && key == VIDAA_OK) {
        g_input.group_started = false;
        send_key(m, key, false);
    } else {
        if (key) g_input.group_started = false;
        vidaa_key(m, key);
    }
    if (editing && !editing_field(m)) clear_digits();
}

void display_close(void) {
    free(g_image);
    g_image = NULL;
    if (g_events) {
        if (g_window->detach_events) g_window->detach_events(g_window, g_events);
        g_events->base.release(g_events);
        g_events = NULL;
    }
    display_reset_input();
    if (g_window) {
        g_window->opacity(g_window, 0);
        g_window->destroy(g_window);
    }
    if (g_surface) g_surface->base.release(g_surface);
    if (g_window) g_window->base.release(g_window);
    if (g_layer) g_layer->base.release(g_layer);
    if (g_root) g_root->base.release(g_root);
    g_surface = NULL;
    g_window = NULL;
    g_layer = NULL;
    g_root = NULL;
}
