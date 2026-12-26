/* vidaa/display.c - VIDAA DirectFB window. Do not mix the TV ABI with desktop libdirectfb headers. */
#include "display.h"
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
    void *more[11];
    int (*opacity)(void *, uint8_t);
    void *stacking[11];
    int (*lower_to_bottom)(void *);
} Window;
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
    unsigned format;
    if (g_surface->size(g_surface, &g_w, &g_h) || g_w != width || g_h != height ||
        g_surface->format(g_surface, &format) || format != ARGB) return false;
    g_image = malloc((size_t)g_w*g_h*4);
    return g_image != NULL;
}

bool display_present(const Model *m) {
    if (m->page == PLAYING) return !g_window->opacity(g_window, 0);
    vidaa_draw(m, g_image, g_w, g_h);
    void *frame = NULL;
    int pitch = 0;
    if (g_surface->lock(g_surface, WRITE_ONLY, &frame, &pitch)) return false;
    bool valid = frame && pitch >= 4*g_w && pitch <= 65536;
    if (valid) {
        for (int y = 0; y < g_h; ++y)
            memcpy((uint8_t *)frame + y*pitch, g_image + g_w*y, g_w*4);
    }
    return !g_surface->unlock(g_surface) && valid && !g_surface->flip(g_surface, NULL, 0) &&
           !g_window->opacity(g_window, 255);
}

void display_close(void) {
    free(g_image);
    g_image = NULL;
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
