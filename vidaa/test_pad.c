/* vidaa/test_pad.c - Synthetic evdev nodes. Compile this file alone, without pad.c on the command line. */
#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int fake_clock(clockid_t, struct timespec *);
static int fake_open(const char *, int);
static int fake_close(int);
static int fake_ioctl(int, unsigned long, void *);
static ssize_t fake_read(int, void *, size_t);
static int fake_fstat(int, struct stat *);
static ssize_t fake_write(int, const void *, size_t);
static DIR *fake_opendir(const char *);
static struct dirent *fake_readdir(DIR *);
static int fake_closedir(DIR *);
static FILE *fake_fopen(const char *, const char *);
#define fstat         fake_fstat
#define write         fake_write
#define opendir       fake_opendir
#define readdir       fake_readdir
#define closedir      fake_closedir
#define fopen         fake_fopen
#define clock_gettime fake_clock
#define open          fake_open
#define close         fake_close
#define ioctl         fake_ioctl
#define read          fake_read
#include "pad.c"
#undef fstat
#undef write
#undef opendir
#undef readdir
#undef closedir
#undef fopen
#undef read
#undef ioctl
#undef close
#undef open
#undef clock_gettime

void dualsense_attach_slot(unsigned slot, const DualSenseIdentity *identity) { (void)slot; (void)identity; }
void dualsense_detach_slot(unsigned slot) { (void)slot; }
DualSenseStatus dualsense_status_slot(unsigned slot) { (void)slot; return (DualSenseStatus){0}; }

#define SET(bits, code) ((bits)[(code) / 8] |= 1u << ((code) % 8))
enum { REMOTE = 1, KEYBOARD, SENSORS, GAME, DIGITS, NUMPAD, TOUCHPAD, OTHER, RECONNECTED = 14 };
static struct {
    bool present, opened, grabbed, busy, down, ff, deny_ff, sensor, fail_keys;
    int attempts, opens, dx, dy, hat, tracking;
    struct input_id id;
    char unique[80];
    unsigned char keys[(KEY_CNT + 7) / 8], axes[(ABS_CNT + 7) / 8];
    struct input_event events[128];
    unsigned count;
} nodes[NODE_LIMIT];
static time_t seconds;
static long ms;
static long scan_time_ms;
static unsigned replaced_node;
static bool ff_open, fail_upload, ff_wrong, no_sysfs;
static unsigned ff_uploads, ff_stops, ff_plays, ff_removed;
static char battery[16], battery_status[24], extra_battery[16], extra_status[24];
static PadBattery charge[VIDAA_MAX_PADS];
static VidaaPad state;

static int fake_clock(clockid_t id, struct timespec *ts) {
    assert(id == CLOCK_MONOTONIC);
    *ts = (struct timespec){ .tv_sec = seconds, .tv_nsec = ms * 1000000 };
    return 0;
}

static int cursor;
static bool supply;
static DIR *fake_opendir(const char *path) {
    supply = strstr(path, "power_supply") != NULL;
    if (!supply) ms += scan_time_ms;
    cursor = 0;
    if (!supply) assert(!strcmp(path,"/sys/class/input") || !strcmp(path, "/dev/input"));
    if (no_sysfs || (supply && !battery[0] && !extra_battery[0])) return NULL;
    return (DIR *)&cursor;
}
static struct dirent *fake_readdir(DIR *d) {
    static struct dirent entry;
    assert(d == (DIR *)&cursor);
    if (supply) {
        if (cursor++) return NULL;
        strcpy(entry.d_name, "test");
    } else {
        while (cursor < NODE_LIMIT && !nodes[cursor].present) ++cursor;
        if (cursor >= NODE_LIMIT) return NULL;
        entry.d_ino = 10u + cursor + (replaced_node == (unsigned)cursor ? NODE_LIMIT : 0u);
        snprintf(entry.d_name, sizeof entry.d_name, "event%d", cursor++);
    }
    return &entry;
}
static int fake_closedir(DIR *d) { assert(d == (DIR *)&cursor); return 0; }
static FILE *fake_fopen(const char *path, const char *mode) {
    int node;
    char field[16];
    assert(sscanf(path, "/sys/class/input/event%d/device/../../power_supply/test/%15s", &node, field) == 2);
    assert(node == GAME || node == OTHER);
    assert(!strcmp(field, "capacity") || !strcmp(field, "status"));
    bool status = !strcmp(field, "status");
    char *value = node == GAME ? (status ? battery_status : battery) : (status ? extra_status : extra_battery);
    return *value ? fmemopen(value, strlen(value), mode) : NULL;
}
static int fake_fstat(int fd, struct stat *out) {
    assert(fd == GAME || fd == NODE_LIMIT);
    *out = (struct stat){.st_mode=S_IFCHR, .st_ino=123 + (ff_wrong && fd != GAME)};
    return 0;
}
static ssize_t fake_write(int fd, const void *buf, size_t n) {
    const struct input_event *event = buf;
    assert(fd == NODE_LIMIT && ff_open && n == sizeof *event && event->type == EV_FF && event->code == 7);
    if (event->value) ++ff_plays;
    else ++ff_stops;
    return (ssize_t)n;
}

static int fake_open(const char *path, int flags) {
    int n = -1;
    assert(sscanf(path, "/dev/input/event%d", &n) == 1 && n >= 0 && n < NODE_LIMIT);
    assert((flags & O_NONBLOCK) && (flags & O_CLOEXEC) && (flags & O_NOFOLLOW));
    if ((flags & O_ACCMODE) == O_RDWR) {
        assert(n == GAME && !ff_open && nodes[n].grabbed && nodes[n].ff);
        if (nodes[n].deny_ff) return -1;
        ff_open = true;
        return NODE_LIMIT;
    }
    assert((flags & O_ACCMODE) == O_RDONLY);
    ++nodes[n].opens;
    if (!nodes[n].present) return -1;
    assert(!nodes[n].opened);
    nodes[n].opened = true;
    return n;
}

static int fake_close(int n) {
    if (n == NODE_LIMIT) { assert(ff_open); ff_open = false; return 0; }
    assert(nodes[n].opened);
    assert(!nodes[n].grabbed);
    nodes[n].opened = false;
    return 0;
}

static int fake_ioctl(int n, unsigned long req, void *arg) {
    if (n == NODE_LIMIT) {
        assert(ff_open);
        if (req == EVIOCRMFF) { assert((intptr_t)arg == 7); ++ff_removed; return 0; }
        assert(req == EVIOCSFF);
        struct ff_effect *e = arg;
        assert(e->type == FF_RUMBLE && e->replay.length == 300 && (e->id == -1 || e->id == 7));
        if (fail_upload) return -1;
        assert(e->u.rumble.strong_magnitude == 65535 && e->u.rumble.weak_magnitude == 257);
        e->id = 7;
        ++ff_uploads;
        return 0;
    }
    assert(nodes[n].opened);
    if (req == EVIOCGID) {
        *(struct input_id *)arg = nodes[n].id;
    } else if (req == EVIOCGUNIQ(80)) {
        memcpy(arg, nodes[n].unique, sizeof nodes[n].unique);
    } else if (req == EVIOCGPHYS(80)) {
        memset(arg, 0, 80);
    } else if (req == EVIOCGKEY(sizeof nodes[n].keys)) {
        if (nodes[n].fail_keys) return -1;
        memset(arg, 0, sizeof nodes[n].keys);
        if (nodes[n].down) SET((unsigned char *)arg, BTN_SOUTH);
    } else if (req == EVIOCGBIT(EV_FF, (FF_CNT+7)/8)) {
        if (nodes[n].ff) SET((unsigned char *)arg, FF_RUMBLE);
    } else if (req == EVIOCGRAB) {
        if (arg) {
            ++nodes[n].attempts;
            if (nodes[n].busy) { errno = EBUSY; return -1; }
        }
        nodes[n].grabbed = arg != NULL;
    } else if (req == EVIOCGBIT(EV_KEY, sizeof(nodes[n].keys))) {
        memcpy(arg, nodes[n].keys, sizeof(nodes[n].keys));
    } else if (req == EVIOCGBIT(EV_ABS, sizeof(nodes[n].axes))) {
        memcpy(arg, nodes[n].axes, sizeof(nodes[n].axes));
    } else if (req == EVIOCGMTSLOTS(2 * sizeof(int32_t))) {
        int32_t *slots = arg;
        assert(n == TOUCHPAD);
        slots[1] = slots[0] == ABS_MT_TRACKING_ID ? nodes[n].tracking :
                   slots[0] == ABS_MT_POSITION_X ? 255 : 0;
    } else {
        assert(req >= EVIOCGABS(ABS_X) && req <= EVIOCGABS(ABS_MAX));
        int axis_code = (int)(req - EVIOCGABS(ABS_X));
        bool trigger = nodes[n].id.product == 0x0268 ? axis_code == 0x30 || axis_code == 0x31 :
                       HAS(nodes[n].keys, BTN_C) ? axis_code == ABS_RX || axis_code == ABS_RY :
                       axis_code == ABS_Z || axis_code == ABS_RZ;
        struct input_absinfo a = { .maximum = 255, .value = trigger ? 0 : 128 };
        if (axis_code == ABS_X) a.value += nodes[n].dx;
        if (axis_code == ABS_Y) a.value += nodes[n].dy;
        if (axis_code == ABS_HAT0Y || axis_code == ABS_HAT0X)
            a = (struct input_absinfo){.minimum=-1,.maximum=1,.value=axis_code == ABS_HAT0Y ? nodes[n].hat : 0};
        if (nodes[n].sensor) a = (struct input_absinfo){.resolution=axis_code < 3 ? 8192 : 1024};
        *(struct input_absinfo *)arg = a;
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

static void connect_node(int n, bool raw) {
    nodes[n].present = true;
    SET(nodes[n].keys, BTN_EAST);
    SET(nodes[n].keys, BTN_SOUTH);
    SET(nodes[n].keys, BTN_THUMBR);
    if (raw) {
        SET(nodes[n].keys, BTN_C);
        SET(nodes[n].keys, BTN_Z);
    }
    for (int i = ABS_X; i <= ABS_RZ; i++) SET(nodes[n].axes, i);
}

static void attach(int n, bool raw) {
    connect_node(n, raw);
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
    assert(pad_poll(true, &state) == VIDAA_NONE && state.lx == 0);
    emit(GAME, EV_ABS, ABS_X, 128);
    assert(pad_poll(true, &state) == VIDAA_NONE && state.lx == 0);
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
    assert(state.buttons == (CIRCLE | PS | LEFT));
    assert(state.l2 == 127 && state.r2 == 255);
    assert(state.ly == INT16_MIN && state.rx == INT16_MIN && state.ry == INT16_MAX);
    ms += 101;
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
    assert(state.buttons == (CROSS | TOUCH));
    ms += 101;
    assert(pad_poll(true, &state) == VIDAA_NONE && state.buttons == (CROSS | TOUCH | OPTIONS));
    assert(state.rx == INT16_MAX && state.ry == INT16_MIN && state.l2 == 245 && state.r2 == 55);
    emit(RECONNECTED, EV_SYN, SYN_DROPPED, 0);
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[RECONNECTED].grabbed);
    neutral();
    emit(RECONNECTED, EV_KEY, 0x131, 1);
    emit(RECONNECTED, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(false, &state) == VIDAA_NONE && nodes[RECONNECTED].attempts == 1);
    neutral();
}

static void reset_nodes(void) {
    pad_close();
    pad_batteries(charge);
    assert(!ff_open && !pad_status().connected);
    for (unsigned i = 0; i < VIDAA_MAX_PADS; ++i)
        assert(!charge[i].serial && charge[i].percent == -1 && !charge[i].charging);
    for (int i = 0; i < NODE_LIMIT; i++) assert(!nodes[i].opened && !nodes[i].grabbed);
    memset(nodes, 0, sizeof nodes);
    seconds++;
    ms = 0;
    battery[0] = battery_status[0] = extra_battery[0] = extra_status[0] = 0;
}

static void extra_input_test(void) {
    reset_nodes();
    strcpy(battery, "35\n");
    strcpy(battery_status, "Discharging\n");
    strcpy(extra_battery, "5\n");
    strcpy(extra_status, "Charging\n");
    connect_node(GAME, false);
    connect_node(OTHER, true);
    for (int i = 0; i < NODE_LIMIT; ++i) {
        if (i != GAME && i != OTHER && i != SENSORS && i != TOUCHPAD) continue;
        nodes[i].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6};
        strcpy(nodes[i].unique, i == GAME ? "first" : "second");
        nodes[i].present = true;
    }
    nodes[SENSORS].sensor = true;
    for (unsigned i = 0; i <= ABS_RZ; ++i) SET(nodes[SENSORS].axes, i);
    SET(nodes[TOUCHPAD].keys, BTN_LEFT);
    SET(nodes[TOUCHPAD].axes, ABS_MT_POSITION_X);
    SET(nodes[TOUCHPAD].axes, ABS_MT_POSITION_Y);
    SET(nodes[TOUCHPAD].axes, ABS_MT_TRACKING_ID);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(pad_slot_count() == 2 && nodes[OTHER].grabbed);
    assert(pad_slot_mask() == 3);
    pad_batteries(charge);
    assert(charge[0].serial && charge[1].serial && charge[0].serial != charge[1].serial);
    assert(charge[0].percent == 35 && !charge[0].charging);
    assert(charge[1].percent == 5 && charge[1].charging);
    extra_status[0] = 0;
    ++seconds; /* Sibling nodes have lower event numbers than the gamepad. */
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(nodes[SENSORS].grabbed && nodes[TOUCHPAD].grabbed);
    assert(!pad_status().motion && !pad_status().touch);
    assert(pad_slot_status(1).motion && pad_slot_status(1).touch);
    pad_batteries(charge);
    assert(charge[1].charging); /* Cached alongside the capacity for 30 seconds. */
    emit(OTHER, EV_KEY, BTN_EAST, 1);
    emit(OTHER, EV_ABS, ABS_RX, 245);
    emit(OTHER, EV_ABS, ABS_RY, 55);
    emit(OTHER, EV_ABS, ABS_Z, 255);
    emit(OTHER, EV_ABS, ABS_RZ, 0);
    emit(SENSORS, EV_ABS, ABS_Y, 8192);
    emit(SENSORS, EV_ABS, ABS_RX, 90 * 1024);
    emit(SENSORS, EV_MSC, MSC_TIMESTAMP, 55555);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    emit(TOUCHPAD, EV_ABS, ABS_MT_TRACKING_ID, 4);
    emit(TOUCHPAD, EV_KEY, BTN_LEFT, 1);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    assert(!state.motion && !state.touch_down);
    VidaaPad other;
    assert(pad_slot_poll(1, &other));
    assert(other.buttons == (CROSS | TOUCH) && other.touch_down);
    assert(other.l2 == 245 && other.r2 == 55 && other.rx == INT16_MAX && other.ry == INT16_MIN);
    assert(other.motion && other.motion_ts == 55555 && other.accel_y == 1 &&
           other.gyro_x > 1.57f && other.gyro_x < 1.58f);
    emit(SENSORS, EV_SYN, SYN_DROPPED, 0);
    nodes[TOUCHPAD].present = false;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(pad_slot_poll(1, &other) && !other.motion && !other.touch_down && other.buttons == CROSS);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    emit(SENSORS, EV_ABS, ABS_X, 8192);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(pad_slot_poll(1, &other) && other.motion && other.accel_x == 1);
    nodes[GAME].present = false;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(nodes[SENSORS].grabbed && pad_slot_status(1).motion);
    reset_nodes();
}

static void tap_test(void) {
    reset_nodes();
    attach(GAME, false);
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    emit(GAME, EV_KEY, BTN_SOUTH, 0);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == CROSS);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_TL, 1);
    emit(GAME, EV_KEY, BTN_TR, 1);
    emit(GAME, EV_KEY, BTN_TL, 0);
    emit(GAME, EV_ABS, ABS_HAT0X, 1);
    emit(GAME, EV_ABS, ABS_HAT0X, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == (L1 | R1 | RIGHT));
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == R1);
    emit(GAME, EV_KEY, BTN_TR, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_TL, 1);
    emit(GAME, EV_KEY, BTN_TL, 0);
    assert(pad_poll(PAD_OVERLAY, &state) == VIDAA_L1);
    emit(GAME, EV_KEY, BTN_TR, 1);
    assert(pad_poll(PAD_UI, &state) == VIDAA_R1);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_TR, 0);
    emit(GAME, EV_KEY, BTN_SELECT, 1);
    emit(GAME, EV_KEY, BTN_START, 1);
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    emit(GAME, EV_KEY, BTN_SOUTH, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_BACK);
    neutral();
    pad_close();
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
}

static void resync_test(void) {
    reset_nodes();
    SET(nodes[GAME].axes, ABS_HAT0Y);
    attach(GAME, false);
    emit(GAME, EV_KEY, BTN_EAST, 1);
    emit(GAME, EV_KEY, BTN_SELECT, 1);
    emit(GAME, EV_SYN, SYN_DROPPED, 0);
    emit(GAME, EV_KEY, BTN_START, 1);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && nodes[GAME].grabbed);
    neutral();
    nodes[GAME].down = true;
    nodes[GAME].dx = 127;
    emit(GAME, EV_KEY, BTN_EAST, 1);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == CROSS && state.lx == INT16_MAX);
    nodes[GAME].down = false;
    nodes[GAME].dx = 0;
    nodes[GAME].hat = -1;
    emit(GAME, EV_SYN, SYN_DROPPED, 0);
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE && state.buttons == UP && !state.lx);
    ms += 349;
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE);
    ++ms;
    assert(pad_poll(PAD_UI, &state) == VIDAA_UP);
    ms += 179;
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE);
    ++ms;
    assert(pad_poll(PAD_UI, &state) == VIDAA_UP);
    nodes[GAME].hat = 0;
    nodes[GAME].dy = -128;
    emit(GAME, EV_SYN, SYN_DROPPED, 0);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE && !state.buttons && state.ly == INT16_MIN);
    ms += 350;
    assert(pad_poll(PAD_UI, &state) == VIDAA_UP);
    emit(GAME, EV_ABS, ABS_Y, 75); /* 41% falls inside the hysteresis band */
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE);
    emit(GAME, EV_ABS, ABS_Y, 50);
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE);
    emit(GAME, EV_ABS, ABS_Y, 128);
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE);
    emit(GAME, EV_ABS, ABS_X, 195);
    emit(GAME, EV_ABS, ABS_Y, 255);
    assert(pad_poll(PAD_UI, &state) == VIDAA_DOWN); /* dominant axis */
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    nodes[GAME].fail_keys = true;
    emit(GAME, EV_SYN, SYN_DROPPED, 0);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && !nodes[GAME].opened);
    neutral();
}

static void priority_test(void) {
    reset_nodes();
    connect_node(OTHER, false);
    nodes[OTHER].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6};
    strcpy(nodes[OTHER].unique, "priority");
    nodes[SENSORS].present = true;
    nodes[SENSORS].id = nodes[OTHER].id;
    strcpy(nodes[SENSORS].unique, "priority");
    SET(nodes[SENSORS].keys, BTN_LEFT);
    connect_node(GAME, false);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(nodes[OTHER].grabbed && nodes[SENSORS].grabbed);
    nodes[OTHER].present = false;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && !nodes[SENSORS].opened);
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && (nodes[GAME].grabbed || pad_slot_count() == 1));
    nodes[OTHER].present = nodes[OTHER].busy = true;
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && nodes[GAME].grabbed && !nodes[OTHER].opened);
    nodes[OTHER].busy = false;
    nodes[GAME].down = true;
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && nodes[GAME].grabbed && !nodes[OTHER].opened);
    nodes[GAME].down = false;
    ++seconds;
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && nodes[OTHER].grabbed && nodes[SENSORS].grabbed);
    neutral();
}

static void observed_layouts_test(void) {
    /* Hotaru docs/ds3-map-observed.txt and docs/switch-pro-map-observed.txt.
     * The old Sony pressure axes overlap the Linux multitouch range. */
    reset_nodes();
    nodes[GAME].present = true;
    nodes[GAME].id = (struct input_id){.bustype=BUS_USB,.vendor=0x054c,.product=0x0268};
    for (unsigned i = 0x120; i <= 0x12f; ++i) SET(nodes[GAME].keys, i);
    SET(nodes[GAME].keys, 0x2c0);
    SET(nodes[GAME].axes, ABS_X);
    SET(nodes[GAME].axes, ABS_Y);
    SET(nodes[GAME].axes, ABS_Z);
    SET(nodes[GAME].axes, ABS_RZ);
    for (unsigned i = 0x28; i <= 0x3e; ++i) SET(nodes[GAME].axes, i);
    assert(pad_poll(PAD_UI, &state) == VIDAA_NONE && nodes[GAME].grabbed && !pad_status().touch);
    emit(GAME, EV_KEY, 0x12e, 1);
    assert(pad_poll(PAD_UI, &state) == VIDAA_OK);
    emit(GAME, EV_KEY, 0x12e, 0);
    emit(GAME, EV_KEY, 0x124, 1);
    emit(GAME, EV_KEY, 0x2c0, 1);
    emit(GAME, EV_ABS, ABS_Z, 255);
    emit(GAME, EV_ABS, ABS_RZ, 0);
    emit(GAME, EV_ABS, 0x30, 151);
    emit(GAME, EV_ABS, 0x31, 99);
    emit(GAME, EV_ABS, ABS_MT_TRACKING_ID, 4);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == (PS | UP));
    assert(state.rx == INT16_MAX && state.ry == INT16_MIN && state.l2 == 151 && state.r2 == 99);
    assert(!state.touch_down);
    reset_nodes();
    nodes[GAME].present = true;
    nodes[GAME].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x057e,.product=0x2009,.version=0x8001};
    for (unsigned i = BTN_SOUTH; i <= BTN_THUMBR; ++i)
        if (i != BTN_C) SET(nodes[GAME].keys, i);
    SET(nodes[GAME].axes, ABS_X);
    SET(nodes[GAME].axes, ABS_Y);
    SET(nodes[GAME].axes, ABS_RX);
    SET(nodes[GAME].axes, ABS_RY);
    SET(nodes[GAME].axes, ABS_HAT0X);
    SET(nodes[GAME].axes, ABS_HAT0Y);
    for (int observed = 1; observed >= 0; --observed) {
        /* Standard Linux reports B as BTN_SOUTH, not the observed BTN_EAST. */
        if (!observed) nodes[GAME].id.version = 0;
        assert(pad_poll(PAD_UI, &state) == VIDAA_NONE && nodes[GAME].grabbed);
        unsigned cross = observed ? BTN_EAST : BTN_SOUTH;
        emit(GAME, EV_KEY, cross, 1);
        assert(pad_poll(PAD_UI, &state) == VIDAA_OK);
        emit(GAME, EV_KEY, cross, 0);
        emit(GAME, EV_KEY, BTN_TL2, 1);
        emit(GAME, EV_KEY, BTN_TL2, 0);
        emit(GAME, EV_KEY, BTN_TR2, 1);
        emit(GAME, EV_KEY, BTN_SELECT, 1);
        assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.buttons == (observed ? TOUCH : 0));
        assert(state.l2 == 255 && state.r2 == 255);
        assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.l2 == 0 && state.r2 == 255);
        pad_close();
    }
}

static void capture_test(void) {
    reset_nodes();
    nodes[GAME].present = true;
    SET(nodes[GAME].keys, BTN_EAST);
    SET(nodes[GAME].keys, BTN_SOUTH);
    for (int i = ABS_X; i <= ABS_RZ; ++i) SET(nodes[GAME].axes, i);
    SET(nodes[GAME].axes, ABS_HAT0Y);
    for (int i = 0; i < 6; ++i) {
        nodes[GAME].down = i == 0;
        nodes[GAME].dx = i == 1 ? -128 : i == 2 ? 127 : 0;
        nodes[GAME].dy = i == 3 ? -128 : i == 4 ? 127 : 0;
        nodes[GAME].hat = i == 5 ? -1 : 0;
        seconds++;
        assert(pad_poll(true, &state) == VIDAA_NONE);
        assert(!nodes[GAME].opened && !nodes[GAME].attempts);
        neutral();
    }
    nodes[GAME].hat = 0;
    nodes[GAME].busy = true;
    nodes[GAME].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6};
    strcpy(nodes[GAME].unique, "test-retry");
    nodes[TOUCHPAD] = nodes[GAME];
    memset(nodes[TOUCHPAD].keys, 0, sizeof nodes[TOUCHPAD].keys);
    SET(nodes[TOUCHPAD].keys, BTN_LEFT);
    nodes[TOUCHPAD].busy = false;
    seconds++;
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[GAME].attempts == 1);
    unsigned grabbed, failed;
    pad_capture_status(&grabbed, &failed);
    assert(!grabbed && failed == 1);
    nodes[GAME].busy = false;
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[GAME].attempts == 1);
    seconds++;
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[GAME].attempts == 2);
    assert(nodes[GAME].grabbed && pad_status().connected);
    pad_capture_status(&grabbed, &failed);
    assert(grabbed == 2 && !failed && pad_status().touch);
    nodes[KEYBOARD].present = true;
    SET(nodes[KEYBOARD].keys, KEY_A);
    seconds++;
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[KEYBOARD].opens == 1);
    /* A stable sysfs device that did not match a controller or the TV remote
     * must not be opened every ten seconds in the input loop. */
    for (int i = 0; i < 22; ++i) {
        ++seconds;
        assert(pad_poll(true, &state) == VIDAA_NONE && nodes[KEYBOARD].opens == 1);
    }
    /* The kernel may reuse an event number between two directory polls. */
    replaced_node = KEYBOARD;
    ++seconds;
    assert(pad_poll(true, &state) == VIDAA_NONE && nodes[KEYBOARD].opens == 2);
    replaced_node = 0;
    /* A button used for Play/Resume is not a click on the console. */
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    assert(pad_poll(false,&state) == VIDAA_OK);
    assert(pad_poll(true,&state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_SOUTH, 0);
    emit(GAME, EV_KEY, BTN_SOUTH, 1);
    assert(pad_poll(true,&state) == VIDAA_NONE && state.buttons == CROSS);
    emit(GAME, EV_KEY, BTN_SOUTH, 0);
    emit(GAME, EV_KEY, BTN_SELECT, 1);
    assert(pad_poll(true,&state) == VIDAA_NONE);
    neutral();
    ms += 43;
    emit(GAME, EV_KEY, BTN_START, 1);
    assert(pad_poll(true,&state) == VIDAA_BACK);
    neutral();
    assert(pad_poll(true,&state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_START, 0);
    emit(GAME, EV_KEY, BTN_SELECT, 0);
    assert(pad_poll(PAD_OVERLAY, &state) == VIDAA_NONE);
    emit(GAME, EV_KEY, BTN_START, 1);
    emit(GAME, EV_KEY, BTN_SELECT, 1);
    assert(pad_poll(PAD_OVERLAY, &state) == VIDAA_BACK);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    neutral();
    emit(GAME, EV_KEY, BTN_START, 0);
    emit(GAME, EV_KEY, BTN_SELECT, 0);
    emit(GAME, EV_KEY, BTN_START, 1);
    emit(GAME, EV_KEY, BTN_START, 0);
    assert(pad_poll(true,&state) == VIDAA_NONE && state.buttons == OPTIONS);
    assert(pad_poll(true,&state) == VIDAA_NONE);
    neutral();
    pad_close();
    nodes[GAME].down = true;
    assert(pad_poll(true,&state) == VIDAA_NONE && !nodes[GAME].grabbed);
    neutral();
}

static void dualsense_test(void) {
    reset_nodes();
    for (int i = 0; i < NODE_LIMIT; ++i) {
        if (i != GAME && i != TOUCHPAD && i != SENSORS && i != OTHER) continue;
        nodes[i].id = (struct input_id){.bustype=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6};
        strcpy(nodes[i].unique, i == OTHER ? "other" : "test");
        nodes[i].present = true;
    }
    nodes[SENSORS].sensor = true;
    for (unsigned i = 0; i <= ABS_RZ; ++i) SET(nodes[SENSORS].axes, i);
    SET(nodes[TOUCHPAD].keys, BTN_LEFT);
    SET(nodes[OTHER].keys, BTN_LEFT);
    SET(nodes[TOUCHPAD].axes, ABS_MT_POSITION_X);
    SET(nodes[TOUCHPAD].axes, ABS_MT_POSITION_Y);
    SET(nodes[TOUCHPAD].axes, ABS_MT_TRACKING_ID);
    strcpy(battery, "87");
    nodes[GAME].ff = true;
    attach(GAME, false);
    assert(!nodes[OTHER].opened && nodes[SENSORS].grabbed && nodes[TOUCHPAD].grabbed);
    PadStatus s = pad_status();
    pad_batteries(charge);
    assert(s.touch && s.motion && s.rumble && s.connected && charge[0].percent == 87 && !charge[0].charging);
    pad_rumble(255,1);
    assert(!ff_uploads);
    emit(TOUCHPAD, EV_ABS, ABS_MT_TRACKING_ID, 4);
    emit(TOUCHPAD, EV_ABS, ABS_MT_POSITION_X, 255);
    emit(TOUCHPAD, EV_ABS, ABS_MT_POSITION_Y, 255);
    emit(TOUCHPAD, EV_ABS, ABS_MT_SLOT, 1);
    emit(TOUCHPAD, EV_ABS, ABS_MT_POSITION_X, 0);
    emit(TOUCHPAD, EV_KEY, BTN_LEFT, 1);
    emit(SENSORS, EV_ABS, ABS_Y, 8192);
    emit(SENSORS, EV_ABS, ABS_RX, 90 * 1024);
    emit(SENSORS, EV_MSC, MSC_TIMESTAMP, 55555);
    assert(pad_poll(true,&state) == VIDAA_NONE && !state.motion);
    assert(state.touch_down && state.touch_x == 1919 && state.touch_y == 1079 && state.buttons == TOUCH);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(true,&state) == VIDAA_NONE && state.motion && state.motion_seq && state.motion_ts == 55555);
    assert(state.accel_y == 1 && state.gyro_x > 1.57f && state.gyro_x < 1.58f);
    emit(GAME, EV_SYN, SYN_DROPPED, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.touch_down && state.buttons == TOUCH && state.motion);
    emit(GAME, EV_SYN, SYN_REPORT, 0);
    emit(GAME, EV_KEY, BTN_EAST, 1);
    emit(TOUCHPAD, EV_SYN, SYN_DROPPED, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && !state.touch_down && state.buttons == CIRCLE && state.motion);
    nodes[TOUCHPAD].tracking = 3;
    emit(TOUCHPAD, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE && state.touch_down && state.touch_x == 1919 && !state.touch_y);
    emit(GAME, EV_KEY, BTN_EAST, 0);
    nodes[TOUCHPAD].present = false;
    emit(SENSORS, EV_SYN, SYN_DROPPED, 0);
    assert(pad_poll(true,&state) == VIDAA_NONE && !state.touch_down && !state.buttons && !state.motion);
    assert(!pad_status().touch && !pad_status().motion && nodes[SENSORS].grabbed);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    emit(SENSORS, EV_ABS, ABS_Y, 8192);
    emit(SENSORS, EV_SYN, SYN_REPORT, 0);
    assert(pad_poll(true,&state) == VIDAA_NONE && state.motion && state.accel_y == 1);
    assert(pad_status().motion && nodes[GAME].attempts == 1);
    pad_rumble(255,1);
    pad_rumble(255,1);
    assert(ff_uploads == 1 && ff_plays == 1);
    ms += 100;
    pad_rumble(0,0);
    assert(ff_stops == 1 && ff_open);
    const char *levels[] = {"127", "0%", "5", "5", "0", "Unknown"};
    const char *status[] = {"", "", "Full", "Charging", "Discharging", ""};
    int expected[] = {-1, -1, 5, 5, 0, -1};
    uint32_t serial = charge[0].serial;
    for (unsigned i = 0; i < sizeof levels / sizeof *levels; ++i) {
        strcpy(battery, levels[i]);
        strcpy(battery_status, status[i]);
        seconds += 31;
        assert(pad_poll(true,&state) == VIDAA_NONE);
        pad_batteries(charge);
        assert(charge[0].serial == serial && charge[0].percent == expected[i]);
        assert(charge[0].charging == (i == 2 || i == 3));
    }
    pad_rumble(255,1);
    assert(ff_plays == 2 && ff_uploads == 2);
    assert(pad_poll(false,&state) == VIDAA_NONE && ff_stops == 2);
    pad_close();
    assert(ff_removed == 1 && !ff_open);
    for (int i = 0; i < 3; ++i) {
        reset_nodes();
        nodes[GAME].ff = true;
        nodes[GAME].deny_ff = i == 0;
        ff_wrong = i == 1;
        fail_upload = i == 2;
        no_sysfs = i == 2;
        attach(GAME, false);
        assert(pad_poll(true,&state) == VIDAA_NONE);
        pad_rumble(255,1);
        assert(!ff_open && !pad_status().rumble && nodes[GAME].grabbed);
    }
    no_sysfs = ff_wrong = fail_upload = false;
}

int main(void) {
    remote_test();
    digits_test();
    standard_test();
    tap_test();
    resync_test();
    priority_test();
    observed_layouts_test();
    reset_nodes();
    raw_test();
    extra_input_test();
    capture_test();
    dualsense_test();
    reset_nodes();
    attach(GAME, false);
    scan_time_ms = 3;
    ++seconds; /* attach already ran the initial scan */
    assert(pad_poll(PAD_PLAY, &state) == VIDAA_NONE);
    assert(pad_status().scan_us == 3000 && pad_status().gap_ms == 0);
    ms += 8;
    pad_poll(PAD_PLAY, &state);
    assert(pad_status().gap_ms == 11);
    pad_poll(PAD_OVERLAY, &state);
    ms += 100;
    pad_poll(PAD_PLAY, &state);
    assert(pad_status().gap_ms == 11);
    pad_close();
    pad_close();
    assert(!pad_slot_mask());
    for (int i = 0; i < NODE_LIMIT; i++) assert(!nodes[i].opened);
    puts("PASS: evdev remote, digits, keyboard exclusion, gamepad capture, hotplug, menu, touch, motion and rumble");
    return 0;
}
