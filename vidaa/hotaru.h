/* Only the UI thread owns Model. */
#pragma once
#include "remote.h"
#include "lanlog.h"
#include "runtime.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef struct {
    bool english, paired;
    Pair pair;
    VideoQuality quality;
    char log_ip[16];
    bool rumble_off, touch_off;
} Profile;

enum { MENU_RESUME, MENU_DELAY, MENU_QUALITY, MENU_RUMBLE, MENU_TOUCH, MENU_RESTART,
       MENU_DISCONNECT, MENU_REST, MENU_COUNT };

typedef enum { HOME, SCANNING, ADDRESS, ACCOUNT, PIN, LINKING, CONNECTING, PLAYING, LOGIN, VERIFYING,
               NICKNAME, PHONE_QR, SONY_QR, SONY_CODE, RESOLVING, DIAGNOSTICS, LOG_ADDRESS, QUALITY,
               CHANGE_IP, RELOCATING, WAKING, RETRYING, RESTING, FORGET, SIGN_OUT } Page;
static inline bool vidaa_ip_field(Page page) {
    return page == ADDRESS || page == LOG_ADDRESS || page == CHANGE_IP;
}
static inline bool vidaa_editing(Page page) {
    return vidaa_ip_field(page) || page == ACCOUNT || page == PIN || page == LOGIN ||
           page == NICKNAME || page == SONY_CODE;
}

static inline char vidaa_letter(int index, bool uppercase) {
    const char *letters = uppercase ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_" : "abcdefghijklmnopqrstuvwxyz0123456789-_";
    return index >= 0 && index < 38 ? letters[index] : 0;
}

typedef enum {
    CONSOLE_UNKNOWN, CONSOLE_CHECKING, CONSOLE_READY,
    CONSOLE_STANDBY, CONSOLE_OFFLINE, CONSOLE_WRONG_HOST
} ConsoleState;

typedef enum {
    HOME_PLAY, HOME_REST, HOME_CHECK, HOME_SWITCH, HOME_FIND, HOME_MANUAL_IP,
    HOME_LANGUAGE, HOME_FORGET, HOME_PAIR_AGAIN, HOME_CHANGE_IP,
    HOME_QUALITY, HOME_DIAGNOSTICS, HOME_SIGN_OUT, HOME_ACTION_COUNT
} HomeAction;

typedef enum { HINT, NO_REPLY, ASLEEP, NETWORK, INVALID, FAILED, LINKED, OFFLINE, NO_VIDEO, NO_STORE,
               NO_DECODER, TRY_PIN, LINK_TEMP, CLEARED, FOUND, CANNOT_SAVE, AWAKE, WRONG_HOST, CHECK_PAIR, WOKE,
               BAD_NAME, NO_NAME, LOOKUP_FAILED, PHONE_FAILED, QR_EXPIRED, PHONE_RECEIVED, SIGNIN_FAILED, BAD_CODE,
               ADDRESS_UPDATED, WAKE_TIMEOUT, BUSY_CONSOLE, REFUSED, INCOMPATIBLE, TIMED_OUT,
               REST_FAILED, REST_SENT, REST_CONFIRMED, REST_TIMEOUT, SUSPENDED, WAIT_DECODER, SIGNED_OUT } Notice;

enum { VIDAA_PSN_CODE_MAX = 1024, VIDAA_MAX_CONSOLES = 64 };

typedef struct {
    Pair pair;
    bool ps4;
    char name[32], user[32];
} SavedConsoleInfo;

typedef struct {
    Profile settings;
    Pair target;
    Page page;
    Notice notice;
    int focus;
    char digits[21];
    char nickname[17], qr_url[768], code[VIDAA_PSN_CODE_MAX + 1];
    bool uppercase, sony, replace_ip;
    Page account_method;
    VideoStatus video;
    PadStatus controller;
    VideoQuality draft_quality;
    unsigned preset;
    bool stream_menu, rest_confirm;
    int stream_focus;
    bool display_blocked, low_battery, battery_warned;
    uint32_t battery_started, settings_changed;
    bool settings_pending, previous_rumble_off, previous_touch_off;
    uint8_t previous_smoothing;
    int storage_code;
    uint32_t boot, last_report, last_window;
    unsigned pad_grabbed, pad_failed;
    LanlogState logging;
    char events[5][32], report[512];
    uint32_t started;
    unsigned searched;
    uint32_t last_wake, last_probe, console_checked_at;
    ConsoleState console_state;
    unsigned retries;
    bool changing_ip, relocated, saw_other, restarting;
    bool home_probing, console_stale, check_only, rest_from_home, rest_sent, rest_saw_ready;
    bool redraw, quit, checking, storage_error, dirty, address_pending;
    SavedConsoleInfo consoles[VIDAA_MAX_CONSOLES];
    size_t console_count, active_console;
    unsigned pad_count, login_seat;
    size_t user_count;
    bool pair_ps4, target_ps4, needs_second_account, core_qr, has_psn;
    RouteMode route, draft_route;
} Model;

static inline bool vidaa_streaming(const Model *m) {
    return m->page == PLAYING || (m->page == RESTING && !m->rest_from_home && !m->rest_sent) ||
           (m->page == QUALITY && m->stream_menu) || (m->page == LOGIN && m->login_seat > 0);
}

/* Smoothing is the only quality control applied to a running session. */
static inline bool vidaa_needs_restart(const Model *m) {
    VideoQuality a = m->settings.quality, b = m->draft_quality;
    return m->stream_menu && (a.resolution != b.resolution || a.fps != b.fps ||
           a.bitrate != b.bitrate || a.codec != b.codec || a.stock_buffer != b.stock_buffer ||
           m->route != m->draft_route);
}

bool vidaa_account(const char *decimal, uint8_t account[8]);
bool vidaa_load(Profile *profile);
const char *vidaa_data_dir(void);
int vidaa_storage_error(void);
void diagnostic_event(Model *m, Page next, Notice note);
void diagnostic_record(Model *m, const char *event);
void diagnostic_tick(Model *m);
void diagnostic_report(Model *m);
bool vidaa_save(const Profile *profile);
RouteMode vidaa_load_route(void);
bool vidaa_save_route(RouteMode mode);
size_t remote_list_consoles(SavedConsoleInfo *out, size_t max);
bool remote_save_console(const Pair *pair, bool ps4, const char *name);
bool remote_remove_console(const Pair *pair);
static inline int vidaa_home_actions(const Model *m, HomeAction out[HOME_ACTION_COUNT]) {
    int n = 0;
    if (!m->settings.paired) {
        out[n++] = HOME_FIND;
        out[n++] = HOME_MANUAL_IP;
        out[n++] = HOME_LANGUAGE;
        if (m->has_psn) out[n++] = HOME_SIGN_OUT;
        out[n++] = HOME_QUALITY;
        out[n++] = HOME_DIAGNOSTICS;
        return n;
    }
    out[n++] = HOME_PLAY;
    /* Rest only when the console answers awake. Manual refresh is always
     * available except in standby, where Play itself wakes the console. */
    if (m->console_state == CONSOLE_READY) out[n++] = HOME_REST;
    else if (m->console_state != CONSOLE_STANDBY) out[n++] = HOME_CHECK;
    if (m->console_count >= 2) out[n++] = HOME_SWITCH;
    out[n++] = HOME_LANGUAGE;
    out[n++] = HOME_FORGET;
    out[n++] = HOME_PAIR_AGAIN;
    out[n++] = HOME_CHANGE_IP;
    if (m->has_psn) out[n++] = HOME_SIGN_OUT;
    out[n++] = HOME_QUALITY;
    out[n++] = HOME_DIAGNOSTICS;
    return n;
}

static inline int vidaa_home_index(const Model *m, HomeAction action) {
    HomeAction actions[HOME_ACTION_COUNT];
    int count = vidaa_home_actions(m, actions);
    for (int i = 0; i < count; ++i)
        if (actions[i] == action) return i;
    return -1;
}

void vidaa_foreground(Model *model);
void vidaa_key(Model *model, VidaaKey key);
void vidaa_tick(Model *model);
void vidaa_suspend(Model *model);
void vidaa_stream_error(Model *model);
void vidaa_draw(const Model *model, uint32_t *pixels, int width, int height);
void vidaa_draw_battery(const Model *model, uint32_t *pixels, int width, int height, int stride);
