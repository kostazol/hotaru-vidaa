/* vidaa/pad.c - Nonblocking evdev discovery, navigation and controller snapshots. */
#define _POSIX_C_SOURCE 200809L
#include "pad.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define NODE_LIMIT 64
#define RESCAN_MS  1000
#define NAV_LEVEL  16384
#define HAS(bits, code) ((bits)[(code) / 8] & (1u << ((code) % 8)))

/* Bit positions in ChiakiControllerButton. Triggers have dedicated pressure fields. */
enum {
    CROSS = 1u, CIRCLE = 2u, SQUARE = 4u, TRIANGLE = 8u,
    LEFT = 16u, RIGHT = 32u, UP = 64u, DOWN = 128u,
    L1 = 256u, R1 = 512u, L3 = 1024u, R3 = 2048u,
    OPTIONS = 4096u, SHARE = 8192u, TOUCH = 16384u, PS = 32768u,
    L2 = 65536u, R2 = 131072u
};

typedef struct {
    int fd;
    bool active, gamepad, digits_only, auxiliary, grabbed;
} Device;
typedef struct {
    struct input_id id;
    char unique[80], physical[80];
    bool valid;
} PadIdentity;

typedef struct {
    bool attached, raw_hid;
    struct input_absinfo axes[ABS_RZ + 1];
    VidaaPad state;
    PadIdentity identity;
} Controller;

static Device g_devices[NODE_LIMIT];
static uint64_t g_next_scan;
static Controller g_pad;

static PadIdentity identify_pad(int fd) {
    PadIdentity identity = {0};
    identity.valid = ioctl(fd, EVIOCGID, &identity.id) == 0 && identity.id.vendor && identity.id.product;
    if (identity.valid) {
        if (ioctl(fd, EVIOCGUNIQ(sizeof identity.unique), identity.unique) < 0) identity.unique[0] = 0;
        if (ioctl(fd, EVIOCGPHYS(sizeof identity.physical), identity.physical) < 0) identity.physical[0] = 0;
        identity.unique[sizeof identity.unique-1] = 0;
        identity.physical[sizeof identity.physical-1] = 0;
        char *suffix = strstr(identity.physical, "/input");
        if (suffix) *suffix = 0;
    }
    return identity;
}

static bool same_pad(PadIdentity candidate) {
    const PadIdentity *id = &g_pad.identity;
    if (!g_pad.attached || !id->valid || !candidate.valid ||
        id->id.bustype != candidate.id.bustype || id->id.vendor != candidate.id.vendor ||
        id->id.product != candidate.id.product) return false;
    if (id->unique[0] && candidate.unique[0]) return !strcmp(id->unique, candidate.unique);
    return id->physical[0] && candidate.physical[0] && !strcmp(id->physical, candidate.physical);
}

static void capture(Device *dev) {
    dev->grabbed = ioctl(dev->fd, EVIOCGRAB, (void *)(uintptr_t)1) == 0;
}

void pad_capture_status(unsigned *grabbed, unsigned *failed) {
    *grabbed = *failed = 0;
    for (int i = 0; i < NODE_LIMIT; ++i) {
        const Device *dev = &g_devices[i];
        if (!dev->active || (!dev->gamepad && !dev->auxiliary)) continue;
        if (dev->grabbed) ++*grabbed;
        else ++*failed;
    }
}

static void detach(Device *dev) {
    if (!dev->active) return;
    if (dev->grabbed) ioctl(dev->fd, EVIOCGRAB, (void *)0);
    close(dev->fd);
    if (dev->gamepad) g_pad = (Controller){ 0 };
    *dev = (Device){ 0 };
}

void pad_close(void) {
    for (int i = 0; i < NODE_LIMIT; i++) detach(&g_devices[i]);
    g_next_scan = 0;
}

/* Linux keypad codes are not contiguous. These codes are independent of VIDAA KeySet tokens. */
static const unsigned digit_codes[][10] = {
    { KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9 },
    { KEY_NUMERIC_0, KEY_NUMERIC_1, KEY_NUMERIC_2, KEY_NUMERIC_3, KEY_NUMERIC_4,
      KEY_NUMERIC_5, KEY_NUMERIC_6, KEY_NUMERIC_7, KEY_NUMERIC_8, KEY_NUMERIC_9 },
    { KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4, KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9 }
};

static bool remote_digits(const unsigned char *keys) {
    if (!HAS(keys, KEY_TV) && !(HAS(keys, KEY_CHANNELUP) && HAS(keys, KEY_CHANNELDOWN))) return false;
    for (size_t row = 0; row < sizeof(digit_codes) / sizeof(*digit_codes); ++row) {
        int i = 0;
        while (i < 10 && HAS(keys, digit_codes[row][i])) ++i;
        if (i == 10) return true;
    }
    return false;
}

static VidaaKey remote_key(unsigned code) {
    switch (code) {
        case KEY_UP: return VIDAA_UP;
        case KEY_DOWN: return VIDAA_DOWN;
        case KEY_LEFT: return VIDAA_LEFT;
        case KEY_RIGHT: return VIDAA_RIGHT;
        case KEY_ENTER:
        case KEY_KPENTER:
        case KEY_SELECT:
        case KEY_OK: return VIDAA_OK;
        case KEY_BACK:
        case KEY_ESC:
        case KEY_BACKSPACE: return VIDAA_BACK;
        case KEY_HOME:
        case KEY_HOMEPAGE:
        case KEY_EXIT: return VIDAA_HOME;
        default: break;
    }
    for (size_t row = 0; row < sizeof(digit_codes) / sizeof(*digit_codes); ++row)
        for (int i = 0; i < 10; ++i)
            if (code == digit_codes[row][i]) return (VidaaKey)(VIDAA_0 + i);
    return VIDAA_NONE;
}

static VidaaKey button(unsigned code, int value) {
    /* HID order on generic Sony USB/Bluetooth drivers differs from hid-playstation. */
    static const unsigned standard[] = {
        CROSS, CIRCLE, 0, TRIANGLE, SQUARE, 0, L1, R1, L2, R2, SHARE, OPTIONS, PS, L3, R3
    };
    static const unsigned raw[] = {
        SQUARE, CROSS, CIRCLE, TRIANGLE, L1, R1, L2, R2, SHARE, OPTIONS, L3, R3, PS, TOUCH, 0
    };
    static const unsigned dpad[] = { UP, DOWN, LEFT, RIGHT };
    unsigned mask;
    if (code >= BTN_SOUTH && code <= BTN_THUMBR)
        mask = (g_pad.raw_hid ? raw : standard)[code - BTN_SOUTH];
    else if (code >= BTN_DPAD_UP && code <= BTN_DPAD_RIGHT)
        mask = dpad[code - BTN_DPAD_UP];
    else
        return VIDAA_NONE;

    VidaaPad *pad = &g_pad.state;
    if (mask == L2 || mask == R2) {
        int axis = g_pad.raw_hid ? (mask == L2 ? ABS_RX : ABS_RY) : (mask == L2 ? ABS_Z : ABS_RZ);
        if (g_pad.axes[axis].maximum == g_pad.axes[axis].minimum)
            *(mask == L2 ? &pad->l2 : &pad->r2) = value ? 255 : 0;
        return VIDAA_NONE;
    }
    unsigned pressed = value ? mask & ~pad->buttons : 0;
    pad->buttons = value ? pad->buttons | mask : pad->buttons & ~mask;
    switch (pressed) {
        case CROSS: return VIDAA_OK;
        case CIRCLE: return VIDAA_BACK;
        case UP: return VIDAA_UP;
        case DOWN: return VIDAA_DOWN;
        case LEFT: return VIDAA_LEFT;
        case RIGHT: return VIDAA_RIGHT;
        default: return VIDAA_NONE;
    }
}

static VidaaKey axis(unsigned code, int value) {
    VidaaPad *pad = &g_pad.state;
    if (code == ABS_HAT0X || code == ABS_HAT0Y) {
        bool x = code == ABS_HAT0X;
        unsigned direction = value < 0 ? (x ? LEFT : UP) : (x ? RIGHT : DOWN);
        unsigned old = pad->buttons;
        pad->buttons &= ~(x ? LEFT | RIGHT : UP | DOWN);
        if (!value) return VIDAA_NONE;
        pad->buttons |= direction;
        if (old & direction) return VIDAA_NONE;
        return value < 0 ? (x ? VIDAA_LEFT : VIDAA_UP) : (x ? VIDAA_RIGHT : VIDAA_DOWN);
    }
    if (code > ABS_RZ) return VIDAA_NONE;
    const struct input_absinfo *a = &g_pad.axes[code];
    int64_t range = (int64_t)a->maximum - a->minimum;
    if (range <= 0) return VIDAA_NONE;
    if (value < a->minimum) value = a->minimum;
    if (value > a->maximum) value = a->maximum;
    int64_t offset = (int64_t)value - a->minimum;
    if (g_pad.raw_hid) {
        static const unsigned remap[] = { ABS_X, ABS_Y, ABS_RX, ABS_Z, ABS_RZ, ABS_RY };
        code = remap[code];
    }
    if (code == ABS_Z || code == ABS_RZ) {
        *(code == ABS_Z ? &pad->l2 : &pad->r2) = (uint8_t)(offset * 255 / range);
        return VIDAA_NONE;
    }
    int16_t *stick = code == ABS_X ? &pad->lx : code == ABS_Y ? &pad->ly : code == ABS_RX ? &pad->rx : &pad->ry;
    int old = *stick;
    int scaled = (int)(offset * 65535 / range) - 32768;
    *stick = scaled > -2048 && scaled < 2048 ? 0 : (int16_t)scaled;
    if (code != ABS_X && code != ABS_Y) return VIDAA_NONE;
    if (*stick < -NAV_LEVEL && old >= -NAV_LEVEL) return code == ABS_X ? VIDAA_LEFT : VIDAA_UP;
    if (*stick > NAV_LEVEL && old <= NAV_LEVEL) return code == ABS_X ? VIDAA_RIGHT : VIDAA_DOWN;
    return VIDAA_NONE;
}

static bool identify(Device *dev, int fd) {
    PadIdentity identity = identify_pad(fd);
    /* A Bluetooth controller may publish distinct gamepad, touchpad and keyboard
     * nodes. Exclude only nodes with the same physical controller identity. */
    if (same_pad(identity)) {
        *dev = (Device){.fd=fd, .active=true, .auxiliary=true};
        capture(dev);
        return true;
    }
    unsigned char keys[(KEY_CNT + 7) / 8] = { 0 }, axes[(ABS_CNT + 7) / 8] = { 0 };
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0) return false;
    /* Never read an event from a keyboard, including a composite keyboard/gamepad node. */
    if (HAS(keys, KEY_A) || HAS(keys, KEY_Q) || HAS(keys, KEY_Z)) return false;
    bool remote = HAS(keys, KEY_UP) && HAS(keys, KEY_DOWN) &&
                  (HAS(keys, KEY_ENTER) || HAS(keys, KEY_OK) || HAS(keys, KEY_SELECT) || HAS(keys, KEY_KPENTER));
    bool pad = HAS(keys, BTN_SOUTH) && HAS(keys, BTN_EAST) &&
               ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes) >= 0 && HAS(axes, ABS_X) && HAS(axes, ABS_Y);
    if (!pad && !remote && !remote_digits(keys)) return false;
    if (pad) {
        if (g_pad.attached) return false;
        g_pad.attached = true;
        g_pad.identity = identity;
        g_pad.raw_hid = HAS(keys, BTN_C) && HAS(keys, BTN_Z);
        for (int i = ABS_X; i <= ABS_RZ; i++) {
            if (HAS(axes, i) && ioctl(fd, EVIOCGABS(i), &g_pad.axes[i]) == 0) axis(i, g_pad.axes[i].value);
        }
    }
    *dev = (Device){ .fd = fd, .active = true, .gamepad = pad, .digits_only = !pad && !remote };
    if (pad) capture(dev);
    return true;
}

static void scan(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return;
    uint64_t now = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (now < g_next_scan) return;
    g_next_scan = now + RESCAN_MS;
    for (int i = 0; i < NODE_LIMIT; i++) {
        if (g_devices[i].active) continue;
        char path[40];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0 && !identify(&g_devices[i], fd)) close(fd);
    }
    /* Repeat classification once the primary node has been seen. Some aux nodes
     * have a lower event number, or were previously classified as a remote. */
    if (g_pad.attached && g_pad.identity.valid) for (int i = 0; i < NODE_LIMIT; ++i) {
        Device *dev = &g_devices[i];
        if (dev->active) {
            if (!dev->gamepad && !dev->auxiliary && same_pad(identify_pad(dev->fd))) {
                dev->auxiliary = true;
                capture(dev);
            }
        } else {
            char path[40];
            snprintf(path, sizeof path, "/dev/input/event%d", i);
            int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
            if (fd < 0) continue;
            if (same_pad(identify_pad(fd))) {
                *dev = (Device){.fd=fd, .active=true, .auxiliary=true};
                capture(dev);
            } else close(fd);
        }
    }
}

static VidaaKey drain(Device *dev, bool streaming) {
    /* Bound work even if a device floods its queue. Read one remote key at a time to preserve digits. */
    VidaaKey result = VIDAA_NONE;
    for (int batch = 0; batch < 4; batch++) {
        struct input_event events[64];
        ssize_t bytes = read(dev->fd, events, dev->gamepad || dev->auxiliary ? sizeof(events) : sizeof(events[0]));
        if (bytes < 0 && (errno == EAGAIN || errno == EINTR)) break;
        if (bytes <= 0 || bytes % sizeof(events[0])) {
            detach(dev);
            return VIDAA_NONE;
        }
        for (size_t i = 0; i < (size_t)bytes / sizeof(events[0]); i++) {
            struct input_event e = events[i];
            if (e.type == EV_SYN && e.code == SYN_DROPPED) {
                detach(dev);
                return VIDAA_NONE;
            }
            if (dev->auxiliary) continue;
            if (dev->gamepad) {
                VidaaKey key = VIDAA_NONE;
                if (e.type == EV_KEY) key = button(e.code, e.value);
                if (e.type == EV_ABS) key = axis(e.code, e.value);
                if (!streaming && result == VIDAA_NONE) result = key;
            } else if (e.type == EV_KEY) {
                VidaaKey key = remote_key(e.code);
                if (dev->digits_only && (key < VIDAA_0 || key > VIDAA_9)) continue;
                if (streaming && key != VIDAA_BACK && key != VIDAA_HOME) continue;
                if (key && (e.value == 1 || (e.value == 2 && key >= VIDAA_UP && key <= VIDAA_RIGHT))) return key;
            }
        }
    }
    return result;
}

VidaaKey pad_poll(bool streaming, VidaaPad *state) {
    scan();
    VidaaKey key = VIDAA_NONE;
    for (int i = 0; i < NODE_LIMIT; i++) {
        Device *dev = &g_devices[i];
        if (dev->active && dev->auxiliary && !g_pad.attached) { detach(dev); continue; }
        if (!dev->active || (key && !dev->gamepad && !dev->auxiliary)) continue;
        VidaaKey next = drain(dev, streaming);
        if (!key) key = next;
    }
    *state = g_pad.state;
    return key;
}
