/* vidaa/test_pad.c - Synthetic evdev nodes. Compile this file alone, without pad.c on the command line. */
#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fake_clock(clockid_t, struct timespec *);
static int fake_open(const char *, int);
static int fake_close(int);
static int fake_ioctl(int, unsigned long, void *);
static ssize_t fake_read(int, void *, size_t);
#define clock_gettime fake_clock
#define open          fake_open
#define close         fake_close
#define ioctl         fake_ioctl
#define read          fake_read
#include "pad.c"
#undef read
#undef ioctl
#undef close
#undef open
#undef clock_gettime

#include <chiaki/controller.h>
#define SAME(bit, name) _Static_assert((unsigned)(bit) == CHIAKI_CONTROLLER_BUTTON_##name, "wrong " #name)
SAME(CROSS, CROSS);
SAME(CIRCLE, MOON);
SAME(SQUARE, BOX);
SAME(TRIANGLE, PYRAMID);
SAME(LEFT, DPAD_LEFT);
SAME(RIGHT, DPAD_RIGHT);
SAME(UP, DPAD_UP);
SAME(DOWN, DPAD_DOWN);
SAME(L1, L1);
SAME(R1, R1);
SAME(L3, L3);
SAME(R3, R3);
SAME(OPTIONS, OPTIONS);
SAME(SHARE, SHARE);
SAME(TOUCH, TOUCHPAD);
SAME(PS, PS);

#define SET(bits, code) ((bits)[(code) / 8] |= 1u << ((code) % 8))
enum { REMOTE = 1, KEYBOARD, SENSORS, GAME, DIGITS, NUMPAD, RECONNECTED = 14 };
static struct {
    bool present, opened, grabbed;
    struct input_id id;
    char unique[80];
    unsigned char keys[(KEY_CNT + 7) / 8], axes[(ABS_CNT + 7) / 8];
    struct input_event events[128];
    unsigned count;
} nodes[NODE_LIMIT];
static time_t seconds;
static VidaaPad state;

static int fake_clock(clockid_t id, struct timespec *ts) {
    assert(id == CLOCK_MONOTONIC);
    *ts = (struct timespec){ .tv_sec = seconds };
    return 0;
}

static int fake_open(const char *path, int flags) {
    int n = -1;
    assert(sscanf(path, "/dev/input/event%d", &n) == 1 && n >= 0 && n < NODE_LIMIT);
    assert((flags & O_ACCMODE) == O_RDONLY && (flags & O_NONBLOCK) && (flags & O_CLOEXEC));
    if (!nodes[n].present) return -1;
    assert(!nodes[n].opened);
    nodes[n].opened = true;
    return n;
}

static int fake_close(int n) {
    assert(nodes[n].opened);
    assert(!nodes[n].grabbed);
    nodes[n].opened = false;
    return 0;
}

static int fake_ioctl(int n, unsigned long req, void *arg) {
    assert(nodes[n].opened);
    if (req == EVIOCGID) {
        *(struct input_id *)arg = nodes[n].id;
    } else if (req == EVIOCGUNIQ(80)) {
        memcpy(arg, nodes[n].unique, sizeof nodes[n].unique);
    } else if (req == EVIOCGPHYS(80)) {
        memset(arg, 0, 80);
    } else if (req == EVIOCGRAB) {
        nodes[n].grabbed = arg != NULL;
    } else if (req == EVIOCGBIT(EV_KEY, sizeof(nodes[n].keys))) {
        memcpy(arg, nodes[n].keys, sizeof(nodes[n].keys));
    } else if (req == EVIOCGBIT(EV_ABS, sizeof(nodes[n].axes))) {
        memcpy(arg, nodes[n].axes, sizeof(nodes[n].axes));
    } else {
        assert(req >= EVIOCGABS(ABS_X) && req <= EVIOCGABS(ABS_RZ));
        int axis_code = (int)(req - EVIOCGABS(ABS_X));
        bool trigger = n == GAME ? axis_code == ABS_Z || axis_code == ABS_RZ
                                 : axis_code == ABS_RX || axis_code == ABS_RY;
        *(struct input_absinfo *)arg = (struct input_absinfo){ .maximum = 255, .value = trigger ? 0 : 128 };
    }
    return 0;
}

static ssize_t fake_read(int n, void *dst, size_t size) {
    assert(nodes[n].opened && n != KEYBOARD && (n != SENSORS || nodes[n].grabbed));
    if (!nodes[n].present) {
        errno = ENODEV;
        return -1;
    }
    if (!nodes[n].count) {
        errno = EAGAIN;
        return -1;
    }
    size_t items = size / sizeof(struct input_event);
    if (items > nodes[n].count) items = nodes[n].count;
    size_t bytes = items * sizeof(struct input_event);
    memcpy(dst, nodes[n].events, bytes);
    nodes[n].count -= items;
    memmove(nodes[n].events, nodes[n].events + items, nodes[n].count * sizeof(struct input_event));
    return (ssize_t)bytes;
}

static void emit(int n, unsigned type, unsigned code, int value) {
    assert(nodes[n].count < 128);
    nodes[n].events[nodes[n].count++] = (struct input_event){ .type = type, .code = code, .value = value };
}

static void neutral(void) {
    assert(!state.buttons && !state.lx && !state.ly && !state.rx && !state.ry && !state.l2 && !state.r2);
}

static void attach(int n, bool raw) {
    nodes[n].present = true;
    SET(nodes[n].keys, BTN_EAST);
    SET(nodes[n].keys, BTN_SOUTH);
    SET(nodes[n].keys, BTN_THUMBR);
    if (raw) {
        SET(nodes[n].keys, BTN_C);
        SET(nodes[n].keys, BTN_Z);
    }
    for (int i = ABS_X; i <= ABS_RZ; i++) SET(nodes[n].axes, i);
    seconds++;
    assert(pad_poll(false, &state) == VIDAA_NONE && nodes[n].opened);
    neutral();
}

static void remote_test(void) {
    nodes[REMOTE].present = true;
    SET(nodes[REMOTE].keys, KEY_UP);
    SET(nodes[REMOTE].keys, KEY_DOWN);
    SET(nodes[REMOTE].keys, KEY_LEFT);
    SET(nodes[REMOTE].keys, KEY_RIGHT);
    SET(nodes[REMOTE].keys, KEY_ENTER);
    nodes[KEYBOARD] = nodes[REMOTE];
    SET(nodes[KEYBOARD].keys, KEY_A);
    nodes[SENSORS].present = true;
    SET(nodes[SENSORS].axes, ABS_X);
    SET(nodes[SENSORS].axes, ABS_Y);
    assert(pad_poll(false, &state) == VIDAA_NONE);
    assert(nodes[REMOTE].opened && !nodes[KEYBOARD].opened && !nodes[SENSORS].opened);
    emit(REMOTE, EV_KEY, KEY_UP, 1);
    emit(REMOTE, EV_KEY, KEY_DOWN, 2);
    emit(REMOTE, EV_KEY, KEY_LEFT, 1);
    emit(REMOTE, EV_KEY, KEY_RIGHT, 1);
    emit(REMOTE, EV_KEY, KEY_OK, 1);
    emit(REMOTE, EV_KEY, KEY_OK, 2);
    emit(REMOTE, EV_KEY, KEY_1, 1);
    emit(REMOTE, EV_KEY, KEY_0, 1);
    emit(REMOTE, EV_KEY, KEY_NUMERIC_9, 1);
    emit(REMOTE, EV_KEY, KEY_BACKSPACE, 1);
    VidaaKey expected[] = { VIDAA_UP, VIDAA_DOWN, VIDAA_LEFT, VIDAA_RIGHT, VIDAA_OK, VIDAA_1, VIDAA_0, VIDAA_9, VIDAA_BACK };
    for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); i++) assert(pad_poll(false, &state) == expected[i]);
    emit(REMOTE, EV_KEY, KEY_ENTER, 1);
    emit(REMOTE, EV_KEY, KEY_BACK, 1);
    emit(REMOTE, EV_KEY, KEY_HOMEPAGE, 1);
    assert(pad_poll(true, &state) == VIDAA_BACK);
    assert(pad_poll(true, &state) == VIDAA_HOME);
    neutral();
}

static void digits_test(void) {
    const unsigned keypad[] = { KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4,
                                KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9 };
    for (unsigned i = 0; i < 10; ++i) {
        unsigned codes[] = { i ? KEY_1 + i - 1 : KEY_0, KEY_NUMERIC_0 + i, keypad[i] };
        for (int j = 0; j < 3; ++j) {
            emit(REMOTE, EV_KEY, codes[j], 1);
            emit(REMOTE, EV_KEY, codes[j], 2);
            emit(REMOTE, EV_KEY, codes[j], 0);
            assert(pad_poll(false, &state) == VIDAA_0 + i);
            assert(pad_poll(false, &state) == VIDAA_NONE);
        }
    }
    emit(REMOTE, EV_KEY, KEY_KPMINUS, 1);
    emit(REMOTE, EV_KEY, KEY_KPPLUS, 1);
    emit(REMOTE, EV_KEY, KEY_KPENTER, 1);
    emit(REMOTE, EV_KEY, KEY_SELECT, 1);
    assert(pad_poll(false, &state) == VIDAA_OK);
    assert(pad_poll(false, &state) == VIDAA_OK);

    /* A remote can expose its number keys separately from the navigation cluster. */
    nodes[NUMPAD].present = true;
    for (unsigned i = 0; i < 10; ++i) SET(nodes[NUMPAD].keys, keypad[i]);
    nodes[DIGITS] = nodes[NUMPAD];
    SET(nodes[DIGITS].keys, KEY_CHANNELUP);
    SET(nodes[DIGITS].keys, KEY_CHANNELDOWN);
    nodes[KEYBOARD] = nodes[DIGITS];
    SET(nodes[KEYBOARD].keys, KEY_Q);
    seconds++;
    emit(DIGITS, EV_KEY, KEY_BACK, 1);
    emit(DIGITS, EV_KEY, KEY_KP0, 1);
    emit(DIGITS, EV_KEY, KEY_KP0, 0);
    emit(DIGITS, EV_KEY, KEY_KP0, 1);
    assert(pad_poll(false, &state) == VIDAA_0);
    assert(nodes[DIGITS].opened && !nodes[NUMPAD].opened && !nodes[KEYBOARD].opened);
    assert(pad_poll(false, &state) == VIDAA_0);
    emit(DIGITS, EV_KEY, KEY_KP7, 1);
    emit(REMOTE, EV_KEY, KEY_KP3, 1);
    assert(pad_poll(true, &state) == VIDAA_NONE);
    assert(pad_poll(false, &state) == VIDAA_NONE);
    neutral();
}

static void standard_test(void) {
    nodes[GAME].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6};
    strcpy(nodes[GAME].unique, "test-controller");
    nodes[SENSORS].id=nodes[GAME].id;
    strcpy(nodes[SENSORS].unique,"test-controller");
    attach(GAME, false);
    assert(nodes[GAME].grabbed && nodes[SENSORS].grabbed && !nodes[REMOTE].grabbed);
    emit(SENSORS, EV_KEY, KEY_EXIT, 1);
    emit(GAME, EV_KEY, BTN_WEST, 1);
    emit(GAME, EV_KEY, BTN_NORTH, 1);
    assert(pad_poll(true, &state)==VIDAA_NONE && state.buttons==(SQUARE | TRIANGLE));
    emit(GAME, EV_KEY, BTN_WEST, 0);
    emit(GAME, EV_KEY, BTN_NORTH, 0);
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    assert(pad_poll(false, &state) == VIDAA_OK && state.buttons == CROSS);
    emit(GAME, EV_KEY, BTN_SOUTH, 0);
    emit(GAME, EV_KEY, BTN_EAST, 1);
    assert(pad_poll(false, &state) == VIDAA_BACK);
    emit(GAME, EV_KEY, BTN_EAST, 0);
    emit(GAME, EV_ABS, ABS_HAT0Y, -1);
    assert(pad_poll(false, &state) == VIDAA_UP && state.buttons == UP);
    emit(GAME, EV_ABS, ABS_HAT0Y, 0);
    emit(GAME, EV_ABS, ABS_X, 255);
    assert(pad_poll(false, &state) == VIDAA_RIGHT && state.lx == INT16_MAX);
    emit(GAME, EV_ABS, ABS_Y, 0);
    emit(GAME, EV_ABS, ABS_RX, 0);
    emit(GAME, EV_ABS, ABS_RY, 255);
    emit(GAME, EV_ABS, ABS_Z, 127);
    emit(GAME, EV_ABS, ABS_RZ, 512);
    emit(GAME, EV_KEY, BTN_TL2, 1);
    emit(GAME, EV_KEY, BTN_START, 1);
    emit(GAME, EV_KEY, BTN_EAST, 1);
    emit(GAME, EV_KEY, BTN_MODE, 1);
    emit(GAME, EV_KEY, BTN_DPAD_LEFT, 1);
    assert(pad_poll(true, &state) == VIDAA_NONE);
    assert(state.buttons == (CIRCLE | OPTIONS | PS | LEFT));
    assert(state.l2 == 127 && state.r2 == 255);
    assert(state.ly == INT16_MIN && state.rx == INT16_MIN && state.ry == INT16_MAX);
    assert(pad_poll(true, &state) == VIDAA_NONE && state.buttons == (CIRCLE | OPTIONS | PS | LEFT));
    nodes[GAME].present = false;
    nodes[SENSORS].present = false;
    assert(pad_poll(true, &state) == VIDAA_NONE && !nodes[GAME].opened);
    neutral();
}

static void raw_test(void) {
    attach(RECONNECTED, true);
    emit(RECONNECTED, EV_KEY, 0x131, 1);
    emit(RECONNECTED, EV_KEY, 0x13d, 1);
    emit(RECONNECTED, EV_KEY, 0x139, 1);
    emit(RECONNECTED, EV_ABS, ABS_RX, 245);
    emit(RECONNECTED, EV_ABS, ABS_RY, 55);
    emit(RECONNECTED, EV_ABS, ABS_Z, 255);
    emit(RECONNECTED, EV_ABS, ABS_RZ, 0);
    assert(pad_poll(true, &state) == VIDAA_NONE);
    assert(state.buttons == (CROSS | TOUCH | OPTIONS));
    assert(state.rx == INT16_MAX && state.ry == INT16_MIN && state.l2 == 245 && state.r2 == 55);
    emit(RECONNECTED, EV_SYN, SYN_DROPPED, 0);
    assert(pad_poll(true, &state) == VIDAA_NONE && !nodes[RECONNECTED].opened);
    neutral();
    seconds++;
    assert(pad_poll(false, &state) == VIDAA_NONE && nodes[RECONNECTED].opened);
    neutral();
}

int main(void) {
    remote_test();
    digits_test();
    standard_test();
    raw_test();
    pad_close();
    pad_close();
    for (int i = 0; i < NODE_LIMIT; i++) assert(!nodes[i].opened);
    puts("PASS: evdev remote, three digit layouts, split remote, keyboard exclusion, gamepads and hotplug");
    return 0;
}
