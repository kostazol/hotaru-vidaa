/* vidaa/pad.c - Nonblocking evdev discovery, navigation and controller snapshots. */
#define _POSIX_C_SOURCE 200809L
#include "pad.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NODE_LIMIT 64
#define RESCAN_MS  1000
#define NAV_LEVEL  16384
#define NAV_RELEASE 9830
#define REPEAT_DELAY_MS 350
#define REPEAT_MS 180
#define CHORD_MS   100
#define NODE_BIT(i) (UINT64_C(1) << (i))
#define HAS(bits, code) ((bits)[(code) / 8] & (1u << ((code) % 8)))

#include "pad_buttons.h"

typedef struct {
    int fd;
    bool active, gamepad, digits_only, auxiliary, grabbed, extra;
    unsigned extra_slot;
    bool touch, motion, dropped;
    unsigned char axes[(ABS_CNT + 7) / 8];
    int slot;
    struct input_absinfo x, y;
} Device;
typedef struct {
    struct input_id id;
    char unique[80], physical[80];
    bool valid;
} PadIdentity;

typedef enum { STANDARD, RAW_HID, SIXAXIS, SWITCH_PRO } Layout;
typedef struct { int raw[6], resolution[6]; uint32_t timestamp; bool dirty, timed; } MotionSensor;

typedef struct {
    bool attached;
    Layout layout;
    int node, ff_fd, effect;
    PadBattery battery;
    uint64_t battery_at, buzz_at;
    uint8_t left, right;
    struct input_absinfo axes[ABS_RZ + 1];
    VidaaPad state;
    PadIdentity identity;
    unsigned hidden, presses;
    VidaaKey navigation;
    uint64_t repeat_at;
    bool hide_touch, hide_left, hide_right, hide_l2, hide_r2;
    struct { bool pending; uint64_t at; } chord[2];
    bool menu;
    MotionSensor sensor;
} Controller;

typedef struct {
    bool attached, is_dualsense;
    Layout layout;
    int node, ff_fd, effect;
    PadBattery battery;
    uint64_t battery_at, buzz_at;
    uint8_t left, right;
    struct input_absinfo axes[ABS_RZ + 1];
    VidaaPad state;
    PadIdentity identity;
    MotionSensor sensor;
} ExtraPad;

static Device g_devices[NODE_LIMIT];
static uint64_t g_next_scan, g_full_scan, g_retry, g_nodes, g_now;
static uint64_t g_inodes[NODE_LIMIT], g_unmatched;
static bool g_streaming;
static bool g_overlay;
static Controller g_pad;
static ExtraPad g_extra[VIDAA_MAX_PADS - 1];
static uint32_t g_motion_seq;
static uint32_t g_pad_serial;
static uint32_t g_scan_us, g_gap_ms;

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

static bool same_identity(const PadIdentity *id, PadIdentity candidate) {
    if (!id->valid || !candidate.valid ||
        id->id.bustype != candidate.id.bustype || id->id.vendor != candidate.id.vendor ||
        id->id.product != candidate.id.product) return false;
    if (id->unique[0] && candidate.unique[0]) return !strcmp(id->unique, candidate.unique);
    return id->physical[0] && candidate.physical[0] && !strcmp(id->physical, candidate.physical);
}

static bool same_pad(PadIdentity candidate) {
    return g_pad.attached && same_identity(&g_pad.identity, candidate);
}

static int extra_slot_for(PadIdentity candidate) {
    for (int s = 0; s < VIDAA_MAX_PADS - 1; ++s)
        if (g_extra[s].attached && same_identity(&g_extra[s].identity, candidate)) return s;
    return -1;
}

static bool claimed_by_extra(PadIdentity candidate) {
    return extra_slot_for(candidate) >= 0;
}

static int priority(struct input_id id) {
    if (id.vendor != 0x054c) return 1;
    return id.product == 0x0ce6 || id.product == 0x0df2 ? 3 : 2;
}

/* Normalize the stick/trigger axes once for discovery, idle checks and updates.
 * The old hid-sony Sixaxis descriptor uses pressure axes 0x30/31, overlapping
 * Linux multitouch codes (Hotaru docs/ds3-map-observed.txt). */
static unsigned physical_axis(Layout layout, unsigned axis) {
    static const unsigned raw[] = {ABS_X, ABS_Y, ABS_RX, ABS_Z, ABS_RZ, ABS_RY};
    static const unsigned ds3[] = {ABS_X, ABS_Y, 0x30, ABS_Z, ABS_RZ, 0x31};
    if (axis > ABS_RZ) return axis;
    return layout == RAW_HID ? raw[axis] : layout == SIXAXIS ? ds3[axis] : axis;
}

/* The system may already have seen a press. Let it see the release too.
 * Check axes by layout, never infer a trigger from a stick being fully left.
 * Adapted from Hotaru e8652ff, src/input/gamepad.c. */
static bool idle(int fd, const unsigned char *axes, Layout layout) {
    unsigned char down[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGKEY(sizeof down), down) < 0) return false;
    for (size_t i = 0; i < sizeof down; ++i) if (down[i]) return false;
    if (!axes) return true;
    static const unsigned check[] = {ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y};
    for (size_t i = 0; i < sizeof check / sizeof check[0]; ++i) {
        unsigned code = physical_axis(layout, check[i]);
        if (!HAS(axes, code)) continue;
        struct input_absinfo a;
        if (ioctl(fd, EVIOCGABS(code), &a) < 0) return false;
        if (code == ABS_HAT0X || code == ABS_HAT0Y) {
            if (a.value) return false;
            continue;
        }
        bool trigger = check[i] == ABS_Z || check[i] == ABS_RZ;
        int64_t span = (int64_t)a.maximum - a.minimum;
        int64_t offset = (int64_t)a.value - a.minimum;
        if (span <= 0) continue;
        if (trigger ? offset * 10 > span : offset * 10 < span * 3 || offset * 10 > span * 7) return false;
    }
    return true;
}

void pad_capture_status(unsigned *grabbed, unsigned *failed) {
    *grabbed = 0;
    *failed = 0;
    for (int i = 0; i < NODE_LIMIT; ++i) {
        if (g_retry & NODE_BIT(i)) ++*failed;
        const Device *dev = &g_devices[i];
        if (!dev->active || (!dev->gamepad && !dev->auxiliary && !dev->extra)) continue;
        if (dev->grabbed) ++*grabbed;
        else ++*failed;
    }
}

/* Hotaru #41 (a93e8c6), gamepad_battery and gamepad_battery_charging.
 * Read both attributes from the same supply. A DualSense may keep reporting
 * the last low reading on its charger. Never infer zero from missing data. */
static void read_battery(int node, PadBattery *battery) {
    char dir[96], path[400];
    battery->percent = -1;
    battery->charging = false;
    snprintf(dir, sizeof dir, "/sys/class/input/event%d/device/../../power_supply", node);
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s/capacity", dir, e->d_name);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        int n;
        char tail;
        bool valid = fscanf(file, "%4d %c", &n, &tail) == 1 && n >= 0 && n <= 100;
        fclose(file);
        if (!valid) continue;
        battery->percent = n;
        snprintf(path, sizeof path, "%s/%s/status", dir, e->d_name);
        file = fopen(path, "r");
        if (file) {
            char word[24];
            if (fscanf(file, "%23s", word) == 1)
                battery->charging = !strcmp(word, "Charging") || !strcmp(word, "Full");
            fclose(file);
        }
        break;
    }
    closedir(d);
}

void pad_batteries(PadBattery out[VIDAA_MAX_PADS]) {
    const PadBattery empty = {.percent=-1};
    out[0] = g_pad.attached ? g_pad.battery : empty;
    for (unsigned s = 1; s < VIDAA_MAX_PADS; ++s) {
        const ExtraPad *p = &g_extra[s-1];
        out[s] = p->attached ? p->battery : empty;
    }
}

PadStatus pad_status(void) {
    PadStatus result = {.connected=g_pad.attached, .scan_us=g_scan_us, .gap_ms=g_gap_ms};
    result.ds = dualsense_status_slot(0);
    if (!g_pad.attached) return result;
    result.rumble = g_pad.ff_fd >= 0;
    for (int i = 0; i < NODE_LIMIT; ++i) {
        if (g_devices[i].extra || g_devices[i].dropped) continue;
        result.touch |= g_devices[i].touch;
        result.motion |= g_devices[i].motion;
    }
    return result;
}

/* An output descriptor is opened only for an identified, grabbed gamepad
 * advertising FF_RUMBLE. Check the node again in case of a hotplug race. */
static int open_ff(int fd, const char *path) {
    unsigned char ff[(FF_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff), ff) < 0 || !HAS(ff, FF_RUMBLE)) return -1;
    int out = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (out < 0) return -1;
    struct stat a, b;
    if (!fstat(fd, &a) && !fstat(out, &b) && S_ISCHR(b.st_mode) &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_rdev == b.st_rdev) return out;
    close(out);
    return -1;
}

static void close_ff(void) {
    if (!g_pad.attached || g_pad.ff_fd < 0) return;
    if (g_pad.effect >= 0) ioctl(g_pad.ff_fd, EVIOCRMFF, (void *)(intptr_t)g_pad.effect);
    close(g_pad.ff_fd);
    g_pad.ff_fd = -1;
    g_pad.effect = -1;
}

void pad_rumble(uint8_t left, uint8_t right) {
    if (!g_pad.attached || g_pad.ff_fd < 0) return;
    bool on = left || right;
    if (on && (!g_streaming || (left == g_pad.left && right == g_pad.right && g_now - g_pad.buzz_at < 90))) return;
    if (!on && !g_pad.left && !g_pad.right) return;
    if (on) {
        /* Bound each pulse even when the network or UI stalls. */
        struct ff_effect e = {.type=FF_RUMBLE, .id=g_pad.effect, .replay.length=300};
        e.u.rumble.strong_magnitude = (uint16_t)left * 257;
        e.u.rumble.weak_magnitude = (uint16_t)right * 257;
        if (ioctl(g_pad.ff_fd, EVIOCSFF, &e) < 0 || e.id < 0) { close_ff(); return; }
        g_pad.effect = e.id;
    }
    struct input_event ev = {.type=EV_FF, .code=g_pad.effect, .value=on};
    if (write(g_pad.ff_fd, &ev, sizeof ev) != (ssize_t)sizeof ev) { close_ff(); return; }
    g_pad.left = left;
    g_pad.right = right;
    g_pad.buzz_at = g_now;
}

static void close_ff_extra(ExtraPad *p) {
    if (!p->attached || p->ff_fd < 0) return;
    if (p->effect >= 0) ioctl(p->ff_fd, EVIOCRMFF, (void *)(intptr_t)p->effect);
    close(p->ff_fd);
    p->ff_fd = -1;
    p->effect = -1;
}

void pad_slot_rumble(unsigned slot, uint8_t left, uint8_t right) {
    if (slot == 0) { pad_rumble(left, right); return; }
    if (slot >= VIDAA_MAX_PADS) return;
    ExtraPad *p = &g_extra[slot - 1];
    if (!p->attached || p->ff_fd < 0) return;
    bool on = left || right;
    if (on && (!g_streaming || (left == p->left && right == p->right && g_now - p->buzz_at < 90))) return;
    if (!on && !p->left && !p->right) return;
    if (on) {
        struct ff_effect e = {.type=FF_RUMBLE, .id=p->effect, .replay.length=300};
        e.u.rumble.strong_magnitude = (uint16_t)left * 257;
        e.u.rumble.weak_magnitude = (uint16_t)right * 257;
        if (ioctl(p->ff_fd, EVIOCSFF, &e) < 0 || e.id < 0) { close_ff_extra(p); return; }
        p->effect = e.id;
    }
    struct input_event ev = {.type=EV_FF, .code=p->effect, .value=on};
    if (write(p->ff_fd, &ev, sizeof ev) != (ssize_t)sizeof ev) { close_ff_extra(p); return; }
    p->left = left;
    p->right = right;
    p->buzz_at = g_now;
}

unsigned pad_slot_mask(void) {
    unsigned mask = g_pad.attached ? 1u : 0;
    for (unsigned s = 0; s < VIDAA_MAX_PADS - 1; ++s)
        if (g_extra[s].attached) mask |= 1u << (s + 1);
    return mask;
}

unsigned pad_slot_count(void) {
    unsigned n = 0;
    for (unsigned mask = pad_slot_mask(); mask; mask &= mask - 1) ++n;
    return n;
}

bool pad_slot_poll(unsigned slot, VidaaPad *state) {
    if (!state) return false;
    if (slot == 0) { *state = g_pad.state; return g_pad.attached; }
    if (slot >= VIDAA_MAX_PADS) { *state = (VidaaPad){0}; return false; }
    ExtraPad *p = &g_extra[slot - 1];
    if (!p->attached) { *state = (VidaaPad){0}; return false; }
    *state = p->state;
    return true;
}

bool pad_slot_is_dualsense(unsigned slot) {
    if (slot == 0) return g_pad.attached && priority(g_pad.identity.id) == 3;
    if (slot >= VIDAA_MAX_PADS) return false;
    return g_extra[slot - 1].attached && g_extra[slot - 1].is_dualsense;
}

PadStatus pad_slot_status(unsigned slot) {
    if (slot == 0) return pad_status();
    if (slot >= VIDAA_MAX_PADS) return (PadStatus){0};
    ExtraPad *p = &g_extra[slot - 1];
    if (!p->attached) return (PadStatus){0};
    PadStatus result = {
        .connected = true,
        .rumble = p->ff_fd >= 0,
        .ds = dualsense_status_slot(slot),
    };
    for (int i = 0; i < NODE_LIMIT; ++i) {
        Device *dev = &g_devices[i];
        if (!dev->extra || dev->extra_slot != slot - 1 || dev->dropped) continue;
        result.touch |= dev->touch;
        result.motion |= dev->motion;
    }
    return result;
}

static void detach(Device *dev) {
    if (!dev->active) return;
    if (dev->extra) {
        unsigned s = dev->extra_slot;
        if (dev->auxiliary && s < VIDAA_MAX_PADS - 1) {
            if (dev->motion) g_extra[s].state.motion = false;
            if (dev->touch) {
                g_extra[s].state.touch_down = false;
                g_extra[s].state.buttons &= ~TOUCH;
            }
        }
        if (!dev->auxiliary && s < VIDAA_MAX_PADS - 1) {
            dualsense_detach_slot(s + 1);
            pad_slot_rumble(s + 1, 0, 0);
            close_ff_extra(&g_extra[s]);
            for (int i = 0; i < NODE_LIMIT; ++i)
                if (g_devices[i].active && g_devices[i].extra && g_devices[i].auxiliary &&
                    g_devices[i].extra_slot == s)
                    detach(&g_devices[i]);
            g_extra[s] = (ExtraPad){0};
        }
        if (dev->grabbed) ioctl(dev->fd, EVIOCGRAB, (void *)0);
        close(dev->fd);
        *dev = (Device){0};
        g_full_scan = 0;
        return;
    }
    if (dev->gamepad) {
        dualsense_detach_slot(0);
        pad_rumble(0, 0);
        close_ff();
        for (int i = 0; i < NODE_LIMIT; ++i)
            if (g_devices[i].auxiliary && !g_devices[i].extra) detach(&g_devices[i]);
    }
    if (dev->touch) {
        g_pad.state.touch_down = false;
        g_pad.state.buttons &= ~TOUCH;
        g_pad.hidden &= ~TOUCH;
        g_pad.presses &= ~TOUCH;
        g_pad.hide_touch = false;
    }
    if (dev->motion) g_pad.state.motion = false;
    if (dev->grabbed) ioctl(dev->fd, EVIOCGRAB, (void *)0);
    close(dev->fd);
    if (dev->gamepad) g_pad = (Controller){ 0 };
    *dev = (Device){ 0 };
    g_full_scan = 0;
}

void pad_close(void) {
    for (int i = 0; i < NODE_LIMIT; i++) detach(&g_devices[i]);
    g_next_scan = g_full_scan = g_nodes = g_retry = 0;
    g_unmatched = 0;
    memset(g_inodes, 0, sizeof g_inodes);
    g_scan_us = g_gap_ms = 0;
    g_streaming = false;
    g_overlay = false;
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

static unsigned layout_button_mask(Layout layout, unsigned code) {
    static const unsigned standard[] = {
        CROSS, CIRCLE, 0, TRIANGLE, SQUARE, 0, L1, R1, L2, R2, SHARE, OPTIONS, PS, L3, R3
    };
    static const unsigned raw[] = {
        SQUARE, CROSS, CIRCLE, TRIANGLE, L1, R1, L2, R2, SHARE, OPTIONS, L3, R3, PS, TOUCH, 0
    };
    static const unsigned ds3[] = {
        SHARE, L3, R3, OPTIONS, UP, RIGHT, DOWN, LEFT, L2, R2, L1, R1, TRIANGLE, CIRCLE, CROSS, SQUARE
    };
    static const unsigned nintendo[] = {
        CIRCLE, CROSS, 0, TRIANGLE, SQUARE, SHARE, L1, R1, L2, R2, TOUCH, OPTIONS, PS, L3, R3
    };
    static const unsigned dpad[] = { UP, DOWN, LEFT, RIGHT };
    if (layout == SIXAXIS) {
        if (code == 0x2c0) return PS;
        return code >= 0x120 && code <= 0x12f ? ds3[code - 0x120] : 0;
    }
    if (code >= BTN_SOUTH && code <= BTN_THUMBR) {
        const unsigned *map = layout == RAW_HID ? raw : layout == SWITCH_PRO ? nintendo : standard;
        return map[code - BTN_SOUTH];
    }
    return code >= BTN_DPAD_UP && code <= BTN_DPAD_RIGHT ? dpad[code - BTN_DPAD_UP] : 0;
}

static unsigned button_mask(unsigned code) {
    return layout_button_mask(g_pad.layout, code);
}

static void latch(unsigned pressed) {
    /* Remember a press until this poll's outgoing snapshot, even if the
     * release is already buffered. Share/Options have their own chord delay. */
    if (!g_streaming || !pressed || (pressed & (SHARE | OPTIONS))) return;
    if (pressed & (LEFT | RIGHT)) g_pad.presses &= ~(LEFT | RIGHT);
    if (pressed & (UP | DOWN)) g_pad.presses &= ~(UP | DOWN);
    g_pad.presses |= pressed;
}

static VidaaKey button(unsigned mask, int value) {
    VidaaPad *pad = &g_pad.state;
    if (mask == L2 || mask == R2) {
        int axis = mask == L2 ? ABS_Z : ABS_RZ;
        if (g_pad.axes[axis].maximum == g_pad.axes[axis].minimum) {
            uint8_t *level = mask == L2 ? &pad->l2 : &pad->r2;
            if (value && !*level) latch(mask);
            *level = value ? 255 : 0;
        }
        return VIDAA_NONE;
    }
    unsigned pressed = value ? mask & ~pad->buttons : 0;
    pad->buttons = value ? pad->buttons | mask : pad->buttons & ~mask;
    if (!value) g_pad.hidden &= ~mask;
    latch(pressed);
    if ((g_streaming || g_overlay) && pressed && (mask == SHARE || mask == OPTIONS)) {
        int i = mask == SHARE ? 0 : 1;
        if ((pad->buttons & ~g_pad.hidden & (SHARE | OPTIONS)) == (SHARE | OPTIONS) &&
            g_pad.chord[1-i].pending && g_now - g_pad.chord[1-i].at <= CHORD_MS) {
            g_pad.menu = true;
            g_pad.hidden |= SHARE | OPTIONS;
            memset(g_pad.chord, 0, sizeof g_pad.chord);
        } else {
            g_pad.chord[i].pending = true;
            g_pad.chord[i].at = g_now;
        }
    }
    switch (pressed) {
        case CROSS: return VIDAA_OK;
        case CIRCLE: return VIDAA_BACK;
        case L1: return VIDAA_L1;
        case R1: return VIDAA_R1;
        case UP: return VIDAA_UP;
        case DOWN: return VIDAA_DOWN;
        case LEFT: return VIDAA_LEFT;
        case RIGHT: return VIDAA_RIGHT;
        default: return VIDAA_NONE;
    }
}

static VidaaKey axis(unsigned physical, int value) {
    VidaaPad *pad = &g_pad.state;
    if (physical == ABS_HAT0X || physical == ABS_HAT0Y) {
        bool x = physical == ABS_HAT0X;
        unsigned direction = value < 0 ? (x ? LEFT : UP) : (x ? RIGHT : DOWN);
        unsigned old = pad->buttons;
        pad->buttons &= ~(x ? LEFT | RIGHT : UP | DOWN);
        if (!(old & direction) || !value) g_pad.hidden &= ~(x ? LEFT | RIGHT : UP | DOWN);
        if (!value) return VIDAA_NONE;
        pad->buttons |= direction;
        if (old & direction) return VIDAA_NONE;
        latch(direction);
        return value < 0 ? (x ? VIDAA_LEFT : VIDAA_UP) : (x ? VIDAA_RIGHT : VIDAA_DOWN);
    }
    unsigned code = ABS_X;
    while (code <= ABS_RZ && physical_axis(g_pad.layout, code) != physical) ++code;
    if (code > ABS_RZ) return VIDAA_NONE;
    const struct input_absinfo *a = &g_pad.axes[code];
    int64_t range = (int64_t)a->maximum - a->minimum;
    if (range <= 0) return VIDAA_NONE;
    if (value < a->minimum) value = a->minimum;
    if (value > a->maximum) value = a->maximum;
    int64_t offset = (int64_t)value - a->minimum;
    if (code == ABS_Z || code == ABS_RZ) {
        *(code == ABS_Z ? &pad->l2 : &pad->r2) = (uint8_t)(offset * 255 / range);
        return VIDAA_NONE;
    }
    int16_t *stick = code == ABS_X ? &pad->lx : code == ABS_Y ? &pad->ly : code == ABS_RX ? &pad->rx : &pad->ry;
    int scaled = (int)(offset * 65535 / range) - 32768;
    *stick = scaled > -2048 && scaled < 2048 ? 0 : (int16_t)scaled;
    return VIDAA_NONE;
}

/* Hotaru's menu repeat and hysteresis, evaluated only after both stick axes
 * have been read. A recovered level starts the delay without an initial step. */
static VidaaKey navigate(bool recovered) {
    const VidaaPad *p = &g_pad.state;
    VidaaKey key = VIDAA_NONE;
    int ax = p->lx < 0 ? -p->lx : p->lx, ay = p->ly < 0 ? -p->ly : p->ly;
    if (p->buttons & UP) key = VIDAA_UP;
    else if (p->buttons & DOWN) key = VIDAA_DOWN;
    else if (p->buttons & LEFT) key = VIDAA_LEFT;
    else if (p->buttons & RIGHT) key = VIDAA_RIGHT;
    else if (ax >= NAV_LEVEL || ay >= NAV_LEVEL)
        key = ax >= ay ? (p->lx < 0 ? VIDAA_LEFT : VIDAA_RIGHT) : (p->ly < 0 ? VIDAA_UP : VIDAA_DOWN);
    else if ((g_pad.navigation == VIDAA_LEFT && p->lx <= -NAV_RELEASE) ||
             (g_pad.navigation == VIDAA_RIGHT && p->lx >= NAV_RELEASE) ||
             (g_pad.navigation == VIDAA_UP && p->ly <= -NAV_RELEASE) ||
             (g_pad.navigation == VIDAA_DOWN && p->ly >= NAV_RELEASE)) key = g_pad.navigation;
    if (recovered || key != g_pad.navigation) {
        g_pad.navigation = key;
        g_pad.repeat_at = g_now + REPEAT_DELAY_MS;
        return recovered ? VIDAA_NONE : key;
    }
    if (!key || g_now < g_pad.repeat_at) return VIDAA_NONE;
    g_pad.repeat_at = g_now + REPEAT_MS;
    return key;
}

static bool touch_ranges(Device *dev, const unsigned char *axes) {
    return HAS(axes, ABS_MT_POSITION_X) && HAS(axes, ABS_MT_POSITION_Y) &&
           !ioctl(dev->fd, EVIOCGABS(ABS_MT_POSITION_X), &dev->x) && dev->x.maximum > dev->x.minimum &&
           !ioctl(dev->fd, EVIOCGABS(ABS_MT_POSITION_Y), &dev->y) && dev->y.maximum > dev->y.minimum;
}

static bool motion_ranges(Device *dev, const unsigned char *axes, MotionSensor *sensor) {
    /* Use the driver's units, do not guess a scale for an unknown sensor. */
    for (unsigned i = 0; i <= ABS_RZ; ++i) {
        struct input_absinfo a;
        if (!HAS(axes, i) || ioctl(dev->fd, EVIOCGABS(i), &a) || a.resolution <= 0) return false;
        sensor->raw[i] = a.value;
        sensor->resolution[i] = a.resolution;
    }
    sensor->timed = sensor->dirty = false;
    return true;
}

static void auxiliary(Device *dev, int fd, int node) {
    unsigned char keys[(KEY_CNT + 7) / 8] = {0}, axes[(ABS_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0 ||
        (HAS(keys, BTN_SOUTH) && HAS(keys, BTN_EAST))) return;
    if (!idle(fd, NULL, STANDARD) || ioctl(fd, EVIOCGRAB, (void *)(uintptr_t)1)) {
        g_retry |= NODE_BIT(node);
        return;
    }
    *dev = (Device){.fd=fd, .active=true, .auxiliary=true, .grabbed=true};
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) < 0) return;
    memcpy(dev->axes, axes, sizeof dev->axes);
    if (HAS(keys, BTN_LEFT)) {
        dev->touch = true;
        if (!touch_ranges(dev, axes)) dev->x = dev->y = (struct input_absinfo){0};
    } else if (g_pad.identity.id.vendor == 0x054c && !pad_status().motion) {
        dev->motion = motion_ranges(dev, axes, &g_pad.sensor);
    }
}

static void node_path(char path[40], int n) {
    snprintf(path, 40, "/dev/input/event%d", n);
}

static bool read_layout(int fd, struct input_id id, unsigned char axes[(ABS_CNT + 7) / 8], Layout *out) {
    unsigned char keys[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) return false;
    if (HAS(keys, KEY_A) || HAS(keys, KEY_Q) || HAS(keys, KEY_Z)) return false;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, (ABS_CNT + 7) / 8), axes) < 0 || !HAS(axes, ABS_X) || !HAS(axes, ABS_Y))
        return false;
    Layout layout = HAS(keys, BTN_C) && HAS(keys, BTN_Z) ? RAW_HID : STANDARD;
    if (id.vendor == 0x054c && id.product == 0x0268 && HAS(keys, 0x12e) && HAS(keys, 0x12d) &&
        HAS(keys, 0x120) && HAS(keys, 0x2c0) && HAS(axes, ABS_Z) && HAS(axes, ABS_RZ) &&
        HAS(axes, 0x30) && HAS(axes, 0x31)) layout = SIXAXIS;
    else if (!HAS(keys, BTN_SOUTH) || !HAS(keys, BTN_EAST)) return false;
    else if (id.vendor == 0x057e && id.product == 0x2009 && id.version == 0x8001 && id.bustype == BUS_BLUETOOTH &&
             HAS(keys, BTN_Z) && !HAS(keys, BTN_C) && HAS(keys, BTN_SELECT) &&
             HAS(axes, ABS_HAT0X) && HAS(axes, ABS_HAT0Y) &&
             HAS(axes, ABS_RX) && HAS(axes, ABS_RY) && !HAS(axes, ABS_Z) && !HAS(axes, ABS_RZ))
        layout = SWITCH_PRO;
    *out = layout;
    return true;
}

static bool primary(Device *dev, int fd, int node) {
    PadIdentity identity = identify_pad(fd);
    struct input_id id = identity.id;
    unsigned char axes[(ABS_CNT + 7) / 8] = {0};
    Layout layout;
    if (!read_layout(fd, id, axes, &layout)) return false;
    if (!idle(fd, axes, layout) ||
        (g_pad.attached && (g_pad.state.touch_down || (g_pad.state.buttons & TOUCH) ||
                            !idle(g_devices[g_pad.node].fd, g_devices[g_pad.node].axes, g_pad.layout)))) {
        g_retry |= NODE_BIT(node);
        return false;
    }
    bool grabbed = ioctl(fd, EVIOCGRAB, (void *)(uintptr_t)1) == 0;
    if (!grabbed && (g_pad.attached || (errno != ENOTTY && errno != EACCES && errno != EPERM))) {
        g_retry |= NODE_BIT(node);
        return false;
    }
    /* A firmware without grab support can still expose basic read-only controls. */
    if (g_pad.attached) detach(&g_devices[g_pad.node]);
    g_pad = (Controller){.attached=true, .layout=layout, .identity=identity,
                         .ff_fd=-1, .effect=-1, .battery={.serial=++g_pad_serial, .percent=-1}, .node=node};
    *dev = (Device){.fd=fd, .active=true, .gamepad=true, .grabbed=grabbed};
    memcpy(dev->axes, axes, sizeof dev->axes);
    dev->touch = layout != SIXAXIS && touch_ranges(dev, axes);
    for (unsigned i = ABS_X; i <= ABS_RZ; i++) {
        unsigned code = physical_axis(layout, i);
        if (HAS(axes, code) && ioctl(fd, EVIOCGABS(code), &g_pad.axes[i]) == 0) axis(code, g_pad.axes[i].value);
    }
    if (grabbed) {
        char path[40];
        node_path(path, node);
        g_pad.ff_fd = open_ff(fd, path);
        DualSenseIdentity output = {.bus=id.bustype, .vendor=id.vendor, .product=id.product};
        memcpy(output.unique, identity.unique, sizeof output.unique);
        memcpy(output.physical, identity.physical, sizeof output.physical);
        dualsense_attach_slot(0, &output);
    }
    return true;
}

static bool remote(Device *dev, int fd) {
    unsigned char keys[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0 ||
        HAS(keys, KEY_A) || HAS(keys, KEY_Q) || HAS(keys, KEY_Z) ||
        (HAS(keys, BTN_SOUTH) && HAS(keys, BTN_EAST))) return false;
    bool nav = HAS(keys, KEY_UP) && HAS(keys, KEY_DOWN) &&
               (HAS(keys, KEY_ENTER) || HAS(keys, KEY_OK) || HAS(keys, KEY_SELECT) || HAS(keys, KEY_KPENTER));
    if (!nav && !remote_digits(keys)) return false;
    *dev = (Device){.fd=fd, .active=true, .digits_only=!nav};
    return true;
}

static uint64_t event_nodes(const char *path, uint64_t *inodes) {
    DIR *d = opendir(path);
    if (!d) return 0;
    uint64_t mask = 0;
    for (struct dirent *entry; (entry = readdir(d));) {
        unsigned n;
        char tail;
        if (sscanf(entry->d_name, "event%2u%c", &n, &tail) == 1 && n < NODE_LIMIT) {
            mask |= NODE_BIT(n);
            if (inodes) inodes[n] = entry->d_ino;
        }
    }
    closedir(d);
    return mask;
}

static bool attach_extra(Device *dev, int fd, int node) {
    if (!g_pad.attached) return false;
    int slot = -1;
    for (int s = 0; s < VIDAA_MAX_PADS - 1; ++s)
        if (!g_extra[s].attached) { slot = s; break; }
    if (slot < 0) return false;
    PadIdentity identity = identify_pad(fd);
    if (!identity.valid || same_pad(identity) || claimed_by_extra(identity)) return false;
    struct input_id id = identity.id;
    unsigned char axes[(ABS_CNT + 7) / 8] = {0};
    Layout layout;
    if (!read_layout(fd, id, axes, &layout)) return false;
    if (!idle(fd, axes, layout)) { g_retry |= NODE_BIT(node); return false; }
    bool grabbed = ioctl(fd, EVIOCGRAB, (void *)(uintptr_t)1) == 0;
    if (!grabbed) { g_retry |= NODE_BIT(node); return false; }
    ExtraPad *p = &g_extra[slot];
    *p = (ExtraPad){.attached=true, .is_dualsense=(priority(id) == 3), .layout=layout,
                    .identity=identity, .ff_fd=-1, .effect=-1, .battery={.serial=++g_pad_serial, .percent=-1}, .node=node};
    *dev = (Device){.fd=fd, .active=true, .extra=true, .extra_slot=(unsigned)slot, .grabbed=true};
    memcpy(dev->axes, axes, sizeof dev->axes);
    for (unsigned i = ABS_X; i <= ABS_RZ; i++) {
        unsigned code = physical_axis(layout, i);
        if (HAS(axes, code)) ioctl(fd, EVIOCGABS(code), &p->axes[i]);
    }
    char path[40];
    node_path(path, node);
    p->ff_fd = open_ff(fd, path);
    if (p->is_dualsense) {
        DualSenseIdentity output = {.bus=id.bustype, .vendor=id.vendor, .product=id.product};
        memcpy(output.unique, identity.unique, sizeof output.unique);
        memcpy(output.physical, identity.physical, sizeof output.physical);
        dualsense_attach_slot((unsigned)slot + 1, &output);
    }
    g_full_scan = 0;
    return true;
}

static void extra_axis(ExtraPad *p, unsigned physical, int value) {
    VidaaPad *pad = &p->state;
    if (physical == ABS_HAT0X || physical == ABS_HAT0Y) {
        bool x = physical == ABS_HAT0X;
        pad->buttons &= ~(x ? LEFT | RIGHT : UP | DOWN);
        if (value < 0) pad->buttons |= x ? LEFT : UP;
        else if (value > 0) pad->buttons |= x ? RIGHT : DOWN;
        return;
    }
    unsigned a = ABS_CNT;
    for (unsigned i = ABS_X; i <= ABS_RZ; ++i)
        if (physical_axis(p->layout, i) == physical) { a = i; break; }
    if (a > ABS_RZ) return;
    struct input_absinfo *info = &p->axes[a];
    if (info->maximum <= info->minimum) return;
    int64_t span = (int64_t)info->maximum - info->minimum;
    if (a == ABS_Z || a == ABS_RZ) {
        int64_t v = ((int64_t)value - info->minimum) * 255 / span;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        if (a == ABS_Z) pad->l2 = (uint8_t)v; else pad->r2 = (uint8_t)v;
        return;
    }
    int64_t v = ((int64_t)value - info->minimum) * 65535 / span - 32768;
    if (v < -32768) v = -32768;
    if (v > 32767) v = 32767;
    if (v > -2048 && v < 2048) v = 0;
    if (a == ABS_X) pad->lx = (int16_t)v;
    else if (a == ABS_Y) pad->ly = (int16_t)v;
    else if (a == ABS_RX) pad->rx = (int16_t)v;
    else if (a == ABS_RY) pad->ry = (int16_t)v;
}

static void attach_extra_aux(Device *dev, int fd, unsigned slot, int node) {
    /* Exclusively grab sibling touchpad/motion evdev nodes of players 2-4 so
     * touchpad clicks never leak to the TV's system pointer/UI. */
    unsigned char keys[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0 ||
        (HAS(keys, BTN_SOUTH) && HAS(keys, BTN_EAST))) return;
    if (!idle(fd, NULL, STANDARD) || ioctl(fd, EVIOCGRAB, (void *)(uintptr_t)1)) {
        g_retry |= NODE_BIT(node);
        return;
    }
    unsigned char axes[(ABS_CNT + 7) / 8] = {0};
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes);
    *dev = (Device){.fd=fd, .active=true, .extra=true, .auxiliary=true, .extra_slot=slot, .grabbed=true};
    memcpy(dev->axes, axes, sizeof dev->axes);
    if (HAS(keys, BTN_LEFT)) {
        dev->touch = true;
        if (!touch_ranges(dev, axes)) dev->x = dev->y = (struct input_absinfo){0};
    } else if (g_extra[slot].identity.id.vendor == 0x054c && !pad_slot_status(slot + 1).motion) {
        dev->motion = motion_ranges(dev, axes, &g_extra[slot].sensor);
    }
}

static void motion_event(const struct input_event *e, MotionSensor *sensor, VidaaPad *state);
static void touch_event(Device *dev, const struct input_event *e, VidaaPad *state);
static void restore_touch(Device *dev, const unsigned char *down, VidaaPad *state);

static bool restore_extra(Device *dev, ExtraPad *p) {
    if (dev->motion) return motion_ranges(dev, dev->axes, &p->sensor);
    unsigned char down[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(dev->fd, EVIOCGKEY(sizeof down), down) < 0) return false;
    if (dev->auxiliary) {
        if (dev->touch) restore_touch(dev, down, &p->state);
        return true;
    }
    p->state.l2 = p->state.r2 = 0;
    for (unsigned i = 0; i < KEY_CNT; ++i) {
        if (!HAS(down, i)) continue;
        unsigned mask = layout_button_mask(p->layout, i);
        if (mask == L2) p->state.l2 = 255;
        else if (mask == R2) p->state.r2 = 255;
        else p->state.buttons |= mask;
    }
    for (unsigned i = 0; i < ABS_CNT; ++i) {
        if (!HAS(dev->axes, i)) continue;
        if (i > ABS_RZ && i != ABS_HAT0X && i != ABS_HAT0Y &&
            !(p->layout == SIXAXIS && (i == 0x30 || i == 0x31))) continue;
        struct input_absinfo a;
        if (ioctl(dev->fd, EVIOCGABS(i), &a) < 0) return false;
        extra_axis(p, i, a.value);
    }
    return true;
}

static void drain_extra(Device *dev, ExtraPad *p) {
    for (int batch = 0; batch < 4; batch++) {
        struct input_event events[64];
        ssize_t bytes = read(dev->fd, events, sizeof(events));
        if (bytes < 0 && (errno == EAGAIN || errno == EINTR)) break;
        if (bytes <= 0 || bytes % sizeof(events[0])) { detach(dev); return; }
        for (size_t i = 0; i < (size_t)bytes / sizeof(events[0]); i++) {
            struct input_event e = events[i];
            if (e.type == EV_SYN && e.code == SYN_DROPPED) {
                dev->dropped = true;
                if (dev->auxiliary) {
                    if (dev->motion) p->state.motion = false;
                    if (dev->touch) {
                        p->state.buttons &= ~TOUCH;
                        p->state.touch_down = false;
                    }
                    continue;
                }
                p->state.buttons &= pad_slot_status(dev->extra_slot + 1).touch ? TOUCH : 0;
                p->state.lx = p->state.ly = p->state.rx = p->state.ry = 0;
                p->state.l2 = p->state.r2 = 0;
                continue;
            }
            if (dev->dropped) {
                if (e.type == EV_SYN && e.code == SYN_REPORT) {
                    if (!restore_extra(dev, p)) { detach(dev); return; }
                    dev->dropped = false;
                }
                continue;
            }
            if (dev->auxiliary) {
                if (dev->motion) motion_event(&e, &p->sensor, &p->state);
                if (dev->touch) touch_event(dev, &e, &p->state);
                continue;
            }
            if (e.type == EV_KEY && e.value != 2) {
                unsigned mask = layout_button_mask(p->layout, e.code);
                if (mask == L2 || mask == R2) {
                    int ax = mask == L2 ? ABS_Z : ABS_RZ;
                    if (p->axes[ax].maximum == p->axes[ax].minimum) {
                        uint8_t *lvl = mask == L2 ? &p->state.l2 : &p->state.r2;
                        *lvl = e.value ? 255 : 0;
                    }
                } else if (mask) {
                    p->state.buttons = e.value ? p->state.buttons | mask : p->state.buttons & ~mask;
                }
            } else if (e.type == EV_ABS) {
                extra_axis(p, e.code, e.value);
            }
        }
    }
}

static void scan(void) {
    if (g_now < g_next_scan) return;
    g_next_scan = g_now + RESCAN_MS;
    /* Drivers can pre-create event files. Use the actual set in sysfs when present.
     * Keep an occasional fallback scan if devices/permissions change in place. */
    uint64_t inodes[NODE_LIMIT] = {0};
    uint64_t nodes = event_nodes("/sys/class/input", inodes);
    if (!nodes) nodes = event_nodes("/dev/input", NULL);
    uint64_t probe = nodes ? nodes : UINT64_MAX;
    bool unchanged = nodes == g_nodes && !memcmp(inodes, g_inodes, sizeof inodes);
    if (!unchanged || !g_full_scan) g_unmatched = 0;
    if (unchanged && g_now < g_full_scan) {
        if (!g_retry) return;
        /* When the first grab was delayed, reconsider its siblings as well. */
        if (g_pad.attached && priority(g_pad.identity.id) == 3) probe &= g_retry;
    } else {
        /* Periodic reopening of unrelated devices stalls the input loop.
         * Cache only inspected nodes with a real sysfs identity. A failed
         * open, busy grab, replacement, new sibling or menu still gets polled. */
        if (g_streaming && g_pad.attached && !g_retry) probe &= ~g_unmatched;
        g_full_scan = g_now + 10000;
    }
    g_nodes = nodes;
    memcpy(g_inodes, inodes, sizeof inodes);
    g_unmatched &= ~probe;
    g_retry = 0;
    int opened[NODE_LIMIT];
    int rank[NODE_LIMIT] = {0};
    int previous = g_pad.attached ? priority(g_pad.identity.id) : 0;
    bool changed = false;
    /* Keep candidate fds for a single pass, so a touchpad with a lower event
     * number can be matched after the main controller has been identified. */
    for (int i = 0; i < NODE_LIMIT; ++i) {
        opened[i] = -1;
        if (!(probe & NODE_BIT(i)) || g_devices[i].active) continue;
        char path[40];
        node_path(path, i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) continue;
        opened[i] = fd;
        struct input_id id = {0};
        if (previous < 3) ioctl(fd, EVIOCGID, &id);
        rank[i] = priority(id);
    }
    /* DualSense / Edge first, then other Sony pads, then generic devices.
     * Keep an equally ranked pad and never release it for a busy candidate. */
    for (int level = 3; level > previous && !changed; --level) {
        for (int i = 0; i < NODE_LIMIT; ++i) {
            if (rank[i] != level || !primary(&g_devices[i], opened[i], i)) continue;
            opened[i] = -1;
            changed = true;
            break;
        }
    }
    for (int i = 0; i < NODE_LIMIT; ++i) {
        Device *dev = &g_devices[i];
        int fd = opened[i];
        if (changed && dev->active && !dev->gamepad && !dev->auxiliary &&
            same_pad(identify_pad(dev->fd))) {
            fd = dev->fd;
            *dev = (Device){0};
        }
        if (fd < 0) continue;
        PadIdentity cand = identify_pad(fd);
        int extra_idx = extra_slot_for(cand);
        if (g_pad.attached && same_pad(cand)) auxiliary(dev, fd, i);
        else if (extra_idx >= 0) attach_extra_aux(dev, fd, (unsigned)extra_idx, i);
        else if (g_pad.attached && !(g_retry & NODE_BIT(i)) && attach_extra(dev, fd, i)) fd = -1;
        else if (!(g_retry & NODE_BIT(i))) remote(dev, fd);
        if (fd >= 0 && !dev->active) {
            if (inodes[i] && !(g_retry & NODE_BIT(i))) g_unmatched |= NODE_BIT(i);
            close(fd);
        }
    }
}

static uint16_t touch_scale(const struct input_absinfo *a, int value, unsigned max) {
    if (value <= a->minimum) return 0;
    if (value >= a->maximum) return (uint16_t)max;
    return (uint16_t)(((int64_t)value - a->minimum) * max / ((int64_t)a->maximum - a->minimum));
}

static void touch_event(Device *dev, const struct input_event *e, VidaaPad *state) {
    if (e->type == EV_KEY && e->code == BTN_LEFT && e->value != 2) {
        if (dev->extra) state->buttons = e->value ? state->buttons | TOUCH : state->buttons & ~TOUCH;
        else button(TOUCH, e->value);
    }
    if (e->type != EV_ABS || dev->x.maximum <= dev->x.minimum) return;
    if (e->code == ABS_MT_SLOT) dev->slot = e->value;
    if (dev->slot != 0) return;
    if (e->code == ABS_MT_TRACKING_ID) {
        state->touch_down = e->value >= 0;
        if (!dev->extra && !state->touch_down) g_pad.hide_touch = false;
    } else if (e->code == ABS_MT_POSITION_X) state->touch_x = touch_scale(&dev->x, e->value, 1919);
    else if (e->code == ABS_MT_POSITION_Y) state->touch_y = touch_scale(&dev->y, e->value, 1079);
}

/* hid-playstation: assemble one sample at SYN_REPORT, preserving the sensor
 * clock across UI stalls (Hotaru 4f13286). */
static void motion_event(const struct input_event *e, MotionSensor *sensor, VidaaPad *s) {
    if (e->type == EV_ABS && e->code <= ABS_RZ) {
        sensor->raw[e->code] = e->value;
        sensor->dirty = true;
    } else if (e->type == EV_MSC && e->code == MSC_TIMESTAMP) {
        sensor->timestamp = (uint32_t)e->value;
        sensor->dirty = sensor->timed = true;
    } else if (e->type == EV_SYN && e->code == SYN_REPORT && sensor->dirty) {
        int *raw = sensor->raw, *resolution = sensor->resolution;
        const float radians = 0.01745329252f;
        s->accel_x = (float)raw[0] / resolution[0];
        s->accel_y = (float)raw[1] / resolution[1];
        s->accel_z = (float)raw[2] / resolution[2];
        s->gyro_x = radians * raw[3] / resolution[3];
        s->gyro_y = radians * raw[4] / resolution[4];
        s->gyro_z = radians * raw[5] / resolution[5];
        s->motion = true;
        s->motion_seq = ++g_motion_seq;
        s->motion_ts = sensor->timed ? sensor->timestamp :
            (uint32_t)((uint64_t)e->time.tv_sec * 1000000 + e->time.tv_usec);
        sensor->dirty = sensor->timed = false;
    }
}

static void drop_events(Device *dev) {
    dev->dropped = true;
    VidaaPad *s = &g_pad.state;
    if (dev->motion) {
        s->motion = false;
        g_pad.sensor.dirty = g_pad.sensor.timed = false;
    }
    if (dev->touch) {
        s->touch_down = false;
        s->buttons &= ~TOUCH;
        g_pad.presses &= ~TOUCH;
    }
    if (!dev->gamepad) return;
    /* A dropped report on the main node must not cancel an independent
     * touchpad click or sensor sample from another file descriptor. */
    bool separate_touch = false;
    for (int i = 0; i < NODE_LIMIT; ++i)
        if (!g_devices[i].extra && g_devices[i].auxiliary && g_devices[i].touch) separate_touch = true;
    s->buttons &= separate_touch ? TOUCH : 0;
    g_pad.presses &= separate_touch ? TOUCH : 0;
    s->lx = s->ly = s->rx = s->ry = 0;
    s->l2 = s->r2 = 0;
    g_pad.menu = false;
    g_pad.navigation = VIDAA_NONE;
    memset(g_pad.chord, 0, sizeof g_pad.chord);
}

/* Query only the first contact, exactly as in the live event path. Missing
 * MTSLOTS support leaves touch neutral until the next tracking ID. */
static void restore_touch(Device *dev, const unsigned char *down, VidaaPad *state) {
    if (HAS(down, BTN_LEFT)) state->buttons |= TOUCH;
    else if (!dev->extra) g_pad.hidden &= ~TOUCH;
    dev->slot = 0;
    struct input_absinfo slot;
    if (HAS(dev->axes, ABS_MT_SLOT) && !ioctl(dev->fd, EVIOCGABS(ABS_MT_SLOT), &slot))
        dev->slot = slot.value;
    if (HAS(dev->axes, ABS_MT_TRACKING_ID) && dev->x.maximum > dev->x.minimum) {
        int32_t id[] = {ABS_MT_TRACKING_ID, -1}, x[] = {ABS_MT_POSITION_X, 0}, y[] = {ABS_MT_POSITION_Y, 0};
        if (!ioctl(dev->fd, EVIOCGMTSLOTS(sizeof id), id) && id[1] >= 0 &&
            !ioctl(dev->fd, EVIOCGMTSLOTS(sizeof x), x) && !ioctl(dev->fd, EVIOCGMTSLOTS(sizeof y), y)) {
            state->touch_down = true;
            state->touch_x = touch_scale(&dev->x, x[1], 1919);
            state->touch_y = touch_scale(&dev->y, y[1], 1079);
        }
    }
    if (!dev->extra && !state->touch_down) g_pad.hide_touch = false;
}

/* After SYN_DROPPED ignore the incomplete report and rebuild levels without
 * replaying button edges, menu actions or the Share + Options chord (#45). */
static bool restore_device(Device *dev) {
    if (dev->motion) return motion_ranges(dev, dev->axes, &g_pad.sensor);
    if (!dev->gamepad && !dev->touch) return true;
    unsigned char down[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(dev->fd, EVIOCGKEY(sizeof down), down) < 0) return false;
    if (dev->touch) restore_touch(dev, down, &g_pad.state);
    if (!dev->gamepad) return true;
    unsigned hidden = g_pad.hidden;
    for (unsigned i = 0; i < KEY_CNT; ++i) {
        if (!HAS(down, i)) continue;
        unsigned mask = button_mask(i);
        if (mask == L2) g_pad.state.l2 = 255;
        else if (mask == R2) g_pad.state.r2 = 255;
        else g_pad.state.buttons |= mask;
    }
    for (unsigned i = 0; i < ABS_CNT; ++i) {
        if (!HAS(dev->axes, i)) continue;
        if (i > ABS_RZ && i != ABS_HAT0X && i != ABS_HAT0Y &&
            !(g_pad.layout == SIXAXIS && (i == 0x30 || i == 0x31))) continue;
        struct input_absinfo a;
        if (ioctl(dev->fd, EVIOCGABS(i), &a) < 0) return false;
        axis(i, a.value);
    }
    g_pad.hidden = hidden & g_pad.state.buttons;
    g_pad.presses &= TOUCH;
    navigate(true);
    return true;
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
                drop_events(dev);
                result = VIDAA_NONE;
                continue;
            }
            if (dev->dropped) {
                if (e.type == EV_SYN && e.code == SYN_REPORT) {
                    if (!restore_device(dev)) {
                        detach(dev);
                        return VIDAA_NONE;
                    }
                    dev->dropped = false;
                }
                continue;
            }
            if (dev->motion) motion_event(&e, &g_pad.sensor, &g_pad.state);
            if (dev->touch) touch_event(dev, &e, &g_pad.state);
            if (dev->auxiliary) continue;
            if (dev->gamepad) {
                VidaaKey key = VIDAA_NONE;
                if (e.type == EV_KEY && e.value != 2) key = button(button_mask(e.code), e.value);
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

static bool tilted(int16_t x, int16_t y) {
    return x < -8192 || x > 8192 || y < -8192 || y > 8192;
}

VidaaKey pad_poll(PadMode mode, VidaaPad *state) {
    bool streaming = mode == PAD_PLAY, overlay = mode == PAD_OVERLAY;
    struct timespec ts;
    uint64_t previous = g_now;
    bool timed = !clock_gettime(CLOCK_MONOTONIC, &ts);
    if (timed)
        g_now = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (streaming && !g_streaming && !g_overlay) g_gap_ms = 0;
    if (streaming && g_streaming && g_now >= previous && g_now - previous > g_gap_ms)
        g_gap_ms = (uint32_t)(g_now - previous);
    if (streaming != g_streaming || overlay != g_overlay) {
        /* A Cross that selected Play or Resume belongs to the UI until key up. */
        g_pad.hidden = streaming ? g_pad.state.buttons : 0;
        g_pad.hide_touch = streaming && g_pad.state.touch_down;
        g_pad.hide_left = streaming && tilted(g_pad.state.lx, g_pad.state.ly);
        g_pad.hide_right = streaming && tilted(g_pad.state.rx, g_pad.state.ry);
        g_pad.hide_l2 = streaming && g_pad.state.l2 > 25;
        g_pad.hide_r2 = streaming && g_pad.state.r2 > 25;
        memset(g_pad.chord, 0, sizeof g_pad.chord);
        navigate(true);
        if (!streaming) for (unsigned s = 0; s < VIDAA_MAX_PADS; ++s) pad_slot_rumble(s, 0, 0);
        g_streaming = streaming;
        g_overlay = overlay;
    }
    if (g_now >= g_next_scan) {
        scan();
        struct timespec end;
        if (timed && !clock_gettime(CLOCK_MONOTONIC, &end)) {
            int64_t ns = (int64_t)(end.tv_sec - ts.tv_sec) * 1000000000 + end.tv_nsec - ts.tv_nsec;
            g_scan_us = ns > 0 ? (uint32_t)(ns / 1000) : 0;
        }
    }
    VidaaKey key = VIDAA_NONE;
    g_pad.presses = 0;
    for (int i = 0; i < NODE_LIMIT; i++) {
        Device *dev = &g_devices[i];
        if (!dev->active) continue;
        if (dev->extra) {
            if (dev->extra_slot < VIDAA_MAX_PADS - 1) drain_extra(dev, &g_extra[dev->extra_slot]);
            continue;
        }
        if (key && !dev->gamepad && !dev->auxiliary) continue;
        VidaaKey next = drain(dev, streaming);
        if (!key) key = next;
    }
    for (unsigned s = 0; s < VIDAA_MAX_PADS - 1; ++s) {
        if (g_extra[s].attached && g_now >= g_extra[s].battery_at) {
            read_battery(g_extra[s].node, &g_extra[s].battery);
            g_extra[s].battery_at = g_now + 30000;
        }
    }
    if (g_pad.attached && g_now >= g_pad.battery_at) {
        read_battery(g_pad.node, &g_pad.battery);
        g_pad.battery_at = g_now + 30000;
    }
    *state = g_pad.state;
    if (!streaming && g_pad.attached && !g_devices[g_pad.node].dropped) {
        VidaaKey nav = navigate(false);
        if (!key) key = nav;
    }
    if (streaming) {
        state->buttons |= g_pad.presses & ~(L2 | R2);
        if (g_pad.presses & L2) state->l2 = 255;
        if (g_pad.presses & R2) state->r2 = 255;
        state->buttons &= ~g_pad.hidden;
        if (g_pad.hide_touch) state->touch_down = false;
        bool lost = g_pad.attached && g_devices[g_pad.node].dropped;
        if (!lost && g_pad.hide_left) {
            g_pad.hide_left = tilted(state->lx, state->ly);
            state->lx = state->ly = 0;
        }
        if (!lost && g_pad.hide_right) {
            g_pad.hide_right = tilted(state->rx, state->ry);
            state->rx = state->ry = 0;
        }
        if (!lost && g_pad.hide_l2) { g_pad.hide_l2 = g_pad.state.l2 > 25; state->l2 = 0; }
        if (!lost && g_pad.hide_r2) { g_pad.hide_r2 = g_pad.state.r2 > 25; state->r2 = 0; }
        for (int i = 0; i < 2; ++i) {
            if (!g_pad.chord[i].pending) continue;
            unsigned mask = i ? OPTIONS : SHARE;
            if ((state->buttons & mask) && g_now - g_pad.chord[i].at < CHORD_MS)
                state->buttons &= ~mask;
            else {
                /* A short single tap must survive even a press/release in one poll. */
                state->buttons |= mask;
                g_pad.chord[i].pending = false;
            }
        }
    }
    if (g_pad.menu) {
        g_pad.menu = false;
        *state = (VidaaPad){0};
        if (key != VIDAA_HOME) key = VIDAA_BACK;
    }
    return key;
}
