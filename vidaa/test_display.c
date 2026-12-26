/* vidaa/test_display.c - check the DirectFB boundary without a TV or a compositor. */
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
static void *fake_lib(const char *path, int flags);
static void *fake_sym(void *lib, const char *name);
#define dlopen fake_lib
#define dlsym fake_sym
#include "display.c"
#undef dlopen
#undef dlsym

static Root root;
static Layer layer;
static Window window;
static Surface surface;
static unsigned major = 1, minor = 4;
static bool bad_pitch;
static int w, h, opacity, releases, raised, flips, unlocked, destroyed;
static uint32_t data[1080][1936];

static int release(void *object) {
    assert(object);
    ++releases;
    return 0;
}
static int init(int *n, char ***args) { assert(*n == 1 && (*args)[0]); return 0; }
static int option(const char *key, const char *val) { assert(!strcmp(key, "module-dir") && val); return 0; }
static int create(void **p) { *p = &root; return 0; }
static int get_layer(void *o, unsigned id, void **p) {
    assert(o == &root && id == 1);
    *p = &layer;
    return 0;
}
static int create_window(void *o, const WindowDesc *d, void **p) {
    assert(o == &layer && d->format == ARGB);
    w = d->width;
    h = d->height;
    *p = &window;
    return 0;
}
static int get_surface(void *o, void **p) { assert(o == &window); *p = &surface; return 0; }
static int get_size(void *o, int *x, int *y) { assert(o == &surface); *x = w; *y = h; return 0; }
static int get_format(void *o, unsigned *format) { assert(o == &surface); *format = ARGB; return 0; }
static int set_opacity(void *o, uint8_t a) { assert(o == &window); opacity = a; return 0; }
static int destroy(void *o) { assert(o == &window && !opacity); ++destroyed; return 0; }
static int lower(void *o) { assert(o == &window); ++raised; return 0; }
static int lock(void *o, unsigned flags, void **pixels, int *pitch) {
    assert(o == &surface && flags == WRITE_ONLY);
    *pixels = data;
    *pitch = bad_pitch ? 4*w-4 : (int)sizeof data[0];
    return 0;
}
static int unlock(void *o) { assert(o == &surface); ++unlocked; return 0; }
static int flip(void *o, void *area, unsigned flags) {
    assert(o == &surface && !area && !flags);
    ++flips;
    return 0;
}

static void *fake_lib(const char *path, int flags) {
    assert(strstr(path, "libdirectfb") && (flags & RTLD_NOW));
    return &root;
}
static void *fake_sym(void *lib, const char *name) {
    assert(lib == &root);
    if (!strcmp(name, "directfb_major_version")) return &major;
    if (!strcmp(name, "directfb_minor_version")) return &minor;
    if (!strcmp(name, "DirectFBInit")) return init;
    if (!strcmp(name, "DirectFBSetOption")) return option;
    if (!strcmp(name, "DirectFBCreate")) return create;
    return NULL;
}
void vidaa_draw(const Model *m, uint32_t *pixels, int x, int y) {
    assert(m->page == HOME && x == w && y == h);
    for (int i = 0; i < x*y; ++i) pixels[i] = (uint32_t)(i+1);
}

int main(void) {
    root = (Root){.base.release=release, .layer=get_layer};
    layer = (Layer){.base.release=release, .window=create_window};
    window = (Window){.base.release=release, .destroy=destroy, .surface=get_surface,
                      .opacity=set_opacity, .lower_to_bottom=lower};
    surface = (Surface){.base.release=release, .size=get_size, .format=get_format,
                        .lock=lock, .unlock=unlock, .flip=flip};
    Model m = {0};
    minor = 7;
    assert(!display_open());
    display_close();
    minor = 4;
    assert(display_open() && raised == 1);
    assert(display_present(&m) && opacity == 255 && flips == 1);
    for (int j = 0; j < h; ++j) {
        assert(data[j][w-1] == (unsigned)(w*(j+1)));
        assert(!data[j][w]);
    }
    m.page = PLAYING;
    assert(display_present(&m) && opacity == 0 && flips == 1);
    m.page = HOME;
    assert(display_present(&m) && opacity == 255 && flips == 2);
    bad_pitch = true;
    assert(!display_present(&m) && unlocked == 3 && flips == 2);
    display_close();
    display_close();
    assert(destroyed == 1 && releases == 4);
    puts("PASS: synthetic DirectFB version, pitch, visibility and cleanup");
}
