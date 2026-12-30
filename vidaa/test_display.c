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
static EventBuffer events;
static int focus_calls, detached;
static bool unavailable;
static uint32_t queue[64][21], now;
static unsigned head, tail;
static VidaaKey received[64];
static int count;
static bool advance;
_Static_assert(offsetof(Window, create_events) == 12 * sizeof(void *), "CreateEventBuffer");
_Static_assert(offsetof(Window, detach_events) == 14 * sizeof(void *), "DetachEventBuffer");
_Static_assert(offsetof(Window, opacity) == 22 * sizeof(void *), "SetOpacity");
_Static_assert(offsetof(Window, request_focus) == 39 * sizeof(void *), "RequestFocus");
_Static_assert(offsetof(EventBuffer, get) == 8 * sizeof(void *), "GetEvent");
_Static_assert(sizeof(Event) >= sizeof queue[0], "DFBEvent storage");
static unsigned major = 1, minor = 4;
static bool bad_pitch;
static int w, h, opacity, releases, raised, flips, unlocked, destroyed;
static uint32_t data[1080][1936];
static bool pending;
static unsigned software_presented;
void remote_software_presented(void) { ++software_presented; }
bool software_pending(void) { return pending; }
bool software_draw(void *argb, int pitch, int width, int height) {
    assert(argb == data && pitch == sizeof data[0] && width == w && height == h);
    data[h-1][w-1] = 0xff789abc;
    pending = false;
    return true;
}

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
static int create_events(void *o, void **p) {
    assert(o == &window);
    if (unavailable) return -1;
    *p = &events;
    return 0;
}
static int request_focus(void *o) {
    assert(o == &window && opacity == 255 && flips > 0);
    ++focus_calls;
    return 0;
}
static int detach_events(void *o, void *p) {
    assert(o == &window && p == &events && !destroyed && !releases);
    ++detached;
    return 0;
}
static int reset_queue(void *o) {
    assert(o == &events);
    head = tail = 0;
    return 0;
}
static int get_event(void *o, Event *e) {
    assert(o == &events);
    if (head == tail) return -1;
    memcpy(e, queue[head++], sizeof queue[0]);
    if (head == tail) reset_queue(o);
    return 0;
}
static void push(unsigned type, unsigned flags, unsigned symbol, unsigned id) {
    assert(tail < 64);
    /* Supply ABI words independently of the production structure. */
    uint32_t record[21] = {2, type, flags, [12] = id, [13] = symbol};
    memcpy(queue[tail++], record, sizeof record);
}
uint32_t vidaa_time(void) { return now; }
void vidaa_key(Model *m, VidaaKey key) {
    assert(m && count < 64);
    if (key != VIDAA_NONE) received[count++] = key;
    if (advance && key == VIDAA_OK) m->page = ACCOUNT;
}

static void group(unsigned first, unsigned second) {
    push(KEY_DOWN, 0, '0' + first, 0);
    push(KEY_UP, 0, '0' + first, 0);
    push(KEY_DOWN, 0, SYMBOL_OK, 0);
    push(KEY_DOWN, 0, '0' + second, 0);
    push(KEY_UP, 0, '0' + second, 0);
}

static void test_groups(void) {
    Model m = {.page=ADDRESS};
    for (int order = 0; order < 4; ++order) {
        display_reset_input();
        count = 0;
        if (order == 0) group(2, 1); /* DirectFB already has both groups */
        display_input(&m, VIDAA_2);
        now += 12;
        display_input(&m, VIDAA_OK);
        now += 12;
        if (order == 1) group(2, 1); /* evdev leads by two polls */
        display_input(&m, VIDAA_1);
        now += 12;
        if (order == 2) group(2, 1); /* all window echoes arrive late */
        display_input(&m, VIDAA_NONE);
        display_input(&m, VIDAA_NONE); /* order 3 = evdev only */
        assert(count == 3 && received[0] == VIDAA_2 && received[1] == VIDAA_OK && received[2] == VIDAA_1);
    }
    /* A remote can report both digits over evdev but OK over DirectFB only. */
    for (unsigned last = 1; last <= 2; ++last) {
        display_reset_input();
        count = 0;
        group(2, last);
        display_input(&m, VIDAA_2);
        assert(count == 1 && received[0] == VIDAA_2);
        now += 12;
        display_input(&m, (VidaaKey)(VIDAA_0 + last));
        now += ECHO_MS;
        display_input(&m, VIDAA_NONE);
        assert(count == 3 && received[1] == VIDAA_OK && received[2] == (VidaaKey)(VIDAA_0 + last));
    }
    display_reset_input();
    count = 0;
    push(KEY_DOWN, 0, SYMBOL_OK, 0); /* late copy of opening the form */
    display_input(&m, VIDAA_NONE);
    now += ECHO_MS + 1;
    display_input(&m, VIDAA_NONE);
    assert(!count);
    group(2, 1);
    display_input(&m, VIDAA_2);
    push(LOST_FOCUS, 0, 0, 0);
    now += ECHO_MS + 1;
    display_input(&m, VIDAA_OK);
    assert(count == 1);
    display_reset_input();
    count = 0;
    group(2, 2);
    display_input(&m, VIDAA_NONE);
    assert(count == 1);
    now += 12;
    display_input(&m, VIDAA_2);
    now += 12;
    display_input(&m, VIDAA_OK);
    now += 12;
    display_input(&m, VIDAA_2);
    assert(count == 3 && received[0] == VIDAA_2 && received[1] == VIDAA_OK && received[2] == VIDAA_2);
    display_reset_input();
    count = 0;
    now = UINT32_MAX-40;
    group(2, 1);
    display_input(&m, VIDAA_NONE);
    now += ECHO_MS + 1;
    display_input(&m, VIDAA_NONE); /* no evdev separator */
    now += 12;
    display_input(&m, VIDAA_OK); /* late copy */
    assert(count == 3 && received[0] == VIDAA_2 && received[1] == VIDAA_OK && received[2] == VIDAA_1);
    display_reset_input();
    count = 0;
    group(2, 1);
    display_input(&m, VIDAA_2);
    display_reset_input();
    now += ECHO_MS + 1;
    display_input(&m, VIDAA_NONE);
    assert(count == 1);
    count = 0;
    advance = true;
    group(2, 1);
    display_input(&m, VIDAA_2);
    display_input(&m, VIDAA_OK);
    assert(m.page == ACCOUNT && count == 2);
    display_input(&m, VIDAA_1);
    assert(count == 3 && received[2] == VIDAA_1);
    advance = false;
}

static void test_digits(void) {
    Model m = {.page = ADDRESS};
    push(0x100, 0, '7', 0);
    push(0x100, 0, 0, 0xf622);
    push(0x100, 0x10, '7', 0);
    push(0x200, 0, 0, 0xf622);
    push(0x100, 0, '7', 0);
    push(0x200, 0, '7', 0);
    display_input(&m, VIDAA_7);
    now += 12;
    display_input(&m, VIDAA_7);
    assert(count == 2 && received[0] == VIDAA_7 && received[1] == VIDAA_7);
    for (int row = 0; row < 3; ++row) {
        count = 0;
        m.page = (Page[]){ACCOUNT, PIN, LOGIN}[row];
        for (int d = 0; d < 10; ++d) {
            push(0x100, 0, row ? 0 : '0'+d, row == 2 ? 0xf66b+d : row ? 0xf61b+d : 0);
            push(0x200, 0, '0'+d, 0);
        }
        display_input(&m, VIDAA_OK);
        assert(count == 11 && received[10] == VIDAA_OK);
        for (int d = 0; d < 10; ++d) assert(received[d] == (VidaaKey)(VIDAA_0+d));
    }

    display_reset_input();
    count = 0;
    now = UINT32_MAX-10;
    display_input(&m, VIDAA_8);
    now += 25;
    push(0x100, 0, '8', 0);
    push(0x200, 0, '8', 0);
    display_input(&m, VIDAA_NONE);
    assert(count == 1 && received[0] == VIDAA_8);
    now += 150;
    push(0x100, 0, '8', 0);
    display_input(&m, VIDAA_DOWN);
    assert(count == 3 && received[1] == VIDAA_8 && received[2] == VIDAA_DOWN);
    push(0x20, 0, 0, 0);
    push(0x100, 0, '3', 0);
    display_input(&m, VIDAA_3);
    assert(count == 3);
    push(0x10, 0, 0, 0);
    push(0x100, 0x10, '3', 0);
    push(0x100, 0, '8', 0);
    display_input(&m, VIDAA_NONE);
    assert(count == 4 && received[3] == VIDAA_8);
    push(0x100, 0, '9', 0);
    display_reset_input();
    push(0x100, 0, '5', 0);
    queue[0][0] = 1;
    push(0x100, 0, 'A', 0);
    push(0x100, 0, 13, 0);
    display_input(&m, VIDAA_NONE);
    assert(count == 4);
    m.page = PLAYING;
    push(0x100, 0, '1', 0);
    display_input(&m, VIDAA_BACK);
    m.page = HOME;
    push(0x100, 0, '2', 0);
    display_input(&m, VIDAA_2);
    m.page = ADDRESS;
    display_input(&m, VIDAA_NONE);
    assert(count == 5 && received[4] == VIDAA_BACK);
    push(0x100, 0, '2', 0);
    push(0x200, 0, '2', 0);
    push(0x100, 0, 0xf00b, 0);
    push(0x100, 0, '1', 0);
    display_input(&m, VIDAA_OK);
    assert(count == 7 && received[5] == VIDAA_2 && received[6] == VIDAA_OK);
    display_input(&m, VIDAA_NONE);
    assert(count == 8 && received[7] == VIDAA_1);
    display_reset_input();
    m.page = DIAGNOSTICS;
    push(0x100, 0, '0', 0);
    display_input(&m, VIDAA_0);
    assert(count == 9 && received[8] == VIDAA_0);
}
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
    assert((m->page == HOME || (m->page == PLAYING &&
            (m->stream_menu || m->display_blocked || m->low_battery || m->settings.stats_corner))) && x == w && y == h);
    for (int i = 0; i < x*y; ++i) pixels[i] = (uint32_t)(i+1);
}
void vidaa_draw_overlay(const Model *m, uint32_t *pixels, int x, int y, int stride) {
    assert(m->page == PLAYING && !m->display_blocked && (m->low_battery || m->settings.stats_corner) && !m->stream_menu);
    assert(pixels == &data[0][0] && x == w && y == h && stride == 1936);
    if (m->low_battery) pixels[stride + 2] = 0xffcdef00;
    if (m->settings.stats_corner) pixels[stride + 3] = 0xff00cdef;
}

int main(void) {
    root = (Root){.base.release=release, .layer=get_layer};
    layer = (Layer){.base.release=release, .window=create_window};
    window = (Window){.base.release=release, .destroy=destroy, .surface=get_surface,
                      .opacity=set_opacity, .lower_to_bottom=lower, .create_events=create_events,
                      .detach_events=detach_events, .request_focus=request_focus};
    events = (EventBuffer){.base.release=release, .get=get_event, .reset=reset_queue};
    surface = (Surface){.base.release=release, .size=get_size, .format=get_format,
                        .lock=lock, .unlock=unlock, .flip=flip};
    Model m = {0};
    minor = 7;
    assert(!display_open());
    display_close();
    minor = 4;
    assert(display_open() && raised == 1);
    assert(display_present(&m) && opacity == 255 && flips == 1);
    assert(focus_calls == 1);
    assert(display_present(&m) && focus_calls == 1);
    for (int j = 0; j < h; ++j) {
        assert(data[j][w-1] == (unsigned)(w*(j+1)));
        assert(!data[j][w]);
    }
    m.page = PLAYING;
    assert(display_present(&m) && opacity == 0 && flips == 2);
    push(0x20, 0, 0, 0);
    display_input(&m, VIDAA_NONE);
    m.page = HOME;
    assert(display_present(&m) && opacity == 255 && flips == 3 && focus_calls == 2);
    push(0x10, 0, 0, 0);
    test_digits();
    test_groups();
    display_reset_input();
    assert(display_present(&m) && focus_calls == 3);
    bad_pitch = true;
    assert(!display_present(&m) && unlocked == 5 && flips == 4);
    display_close();
    display_close();
    assert(destroyed == 1 && releases == 5 && detached == 1 && focus_calls == 3);
    bad_pitch = false;
    unavailable = true;
    assert(display_open() && display_present(&m) && focus_calls == 3);
    m.page = PLAYING;
    m.video.software = true;
    int before = flips;
    assert(display_present(&m) && flips == before);
    assert(!software_presented);
    pending = true;
    assert(display_present(&m) && flips == before+1 && opacity == 255);
    assert(software_presented == 1);
    assert(!pending && data[h-1][w-1] == 0xff789abc);
    m.stream_menu = true;
    assert(display_present(&m) && flips == before+2 && opacity == 255);
    m.video.software = false;
    m.stream_menu = false;
    assert(display_present(&m) && flips == before+2 && !opacity);
    m.stream_menu = true;
    assert(display_present(&m) && flips == before+3 && opacity == 255);
    m.stream_menu = false;
    m.low_battery = true;
    assert(display_present(&m) && flips == before+4 && opacity == 255);
    m.low_battery = false;
    assert(display_present(&m) && flips == before+4 && !opacity);
    m.video.software = true;
    pending = true;
    m.display_blocked = true;
    assert(display_present(&m) && flips == before+5 && opacity == 255 && pending);
    assert(software_presented == 1);
    m.display_blocked = false;
    m.low_battery = true;
    assert(display_present(&m) && flips == before+6 && opacity == 255 && !pending);
    assert(software_presented == 2);
    assert(data[1][2] == 0xffcdef00 && data[h-1][w-1] == 0xff789abc);
    m.low_battery = m.video.software = false;
    m.settings.stats_corner = STATS_TOP_LEFT;
    assert(display_present(&m) && opacity == 255 && flips == before+7);
    m.settings.stats_corner = STATS_OFF;
    assert(display_present(&m) && !opacity && flips == before+7);
    m.video.software = true;
    m.settings.stats_corner = STATS_BOTTOM_RIGHT;
    assert(display_present(&m) && flips == before+7 && software_presented == 2);
    m.display_blocked = pending = true;
    assert(display_present(&m) && opacity == 255 && pending && software_presented == 2);
    m.display_blocked = false;
    m.stream_menu = true;
    assert(display_present(&m) && pending && software_presented == 2);
    m.stream_menu = false;
    assert(display_present(&m) && !pending && software_presented == 3);
    assert(data[1][3] == 0xff00cdef && data[h-1][w-1] == 0xff789abc);
    pending = true;
    m.low_battery = 1u << 1; /* Second controller and statistics over the software frame. */
    assert(display_present(&m) && !pending && software_presented == 4);
    assert(data[1][2] == 0xffcdef00 && data[1][3] == 0xff00cdef);
    m.page = ADDRESS;
    count = 0;
    display_input(&m, VIDAA_0);
    assert(count == 1 && received[0] == VIDAA_0);
    display_close();
    assert(destroyed == 2 && releases == 9 && detached == 1);
    puts("PASS: synthetic DirectFB display, focus, window digits, evdev echoes and cleanup");
}
