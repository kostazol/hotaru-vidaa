/* Only the UI thread owns Model. */
#pragma once
#include "remote.h"
#include "battery.h"
#include "lanlog.h"
#include "panel.h"
#include "runtime.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum { STATS_OFF, STATS_TOP_LEFT, STATS_TOP_RIGHT, STATS_BOTTOM_LEFT, STATS_BOTTOM_RIGHT, STATS_COUNT };

typedef struct {
    bool english, paired;
    Pair pair;
    VideoQuality quality;
    uint8_t legacy_buffer; /* HT04-HT07 byte 73. Preserved only for round trips. */
    char log_ip[16];
    bool rumble_off, touch_off;
    uint8_t stats_corner;
} Profile;

enum { MENU_RESUME, MENU_DELAY, MENU_QUALITY, MENU_STATS, MENU_RUMBLE, MENU_TOUCH, MENU_SECOND, MENU_RESTART,
       MENU_DISCONNECT, MENU_SWITCH, MENU_REST, MENU_COUNT };

typedef enum { HOME, SCANNING, ADDRESS, ACCOUNT, PIN, LINKING, CONNECTING, PLAYING, LOGIN, VERIFYING,
               NICKNAME, PHONE_QR, SONY_QR, SONY_CODE, RESOLVING, DIAGNOSTICS, LOG_ADDRESS, QUALITY,
               CHANGE_IP, RELOCATING, WAKING, RETRYING, RESTING, FORGET, SIGN_OUT,
               PICK_CONSOLE, PICK_PROFILE, SETTINGS, ADD_CONSOLE, EDIT_NAME, SWITCH_PLAYER,
               PROFILES, PROFILE_DETAIL, CONSOLES, CONSOLE_DETAIL, LINK_TARGET, ADD_TARGET,
               REUSE_PROFILE, UNLINK_PROFILE, CONFIRM_ID } Page;
typedef enum { SWITCH_NONE, SWITCH_HOME, SWITCH_REST, SWITCH_WAKE } PlayerSwitch;
static inline bool vidaa_home_menu(Page page) {
    return page == HOME || page == SETTINGS || page == ADD_CONSOLE;
}
static inline bool vidaa_ip_field(Page page) {
    return page == ADDRESS || page == LOG_ADDRESS || page == CHANGE_IP;
}
static inline bool vidaa_editing(Page page) {
    return vidaa_ip_field(page) || page == ACCOUNT || page == PIN || page == LOGIN ||
           page == NICKNAME || page == SONY_CODE || page == EDIT_NAME;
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
    HOME_PLAY, HOME_REST, HOME_CHECK, HOME_SWITCH_PROFILE, HOME_SWITCH_CONSOLE,
    HOME_ADD_PROFILE, HOME_FIND, HOME_MANUAL_IP,
    HOME_LANGUAGE,
    HOME_QUALITY, HOME_DIAGNOSTICS, HOME_SIGN_OUT, HOME_SETTINGS, HOME_PROFILES, HOME_CONSOLES, HOME_ACTION_COUNT
} HomeAction;

typedef enum { HINT, NO_REPLY, ASLEEP, NETWORK, INVALID, FAILED, LINKED, OFFLINE, NO_VIDEO, NO_STORE,
               NO_DECODER, TRY_PIN, LINK_TEMP, CLEARED, FOUND, CANNOT_SAVE, AWAKE, WRONG_HOST, CHECK_PAIR, WOKE,
               BAD_NAME, NO_NAME, LOOKUP_FAILED, PHONE_FAILED, QR_EXPIRED, PHONE_RECEIVED, SIGNIN_FAILED, BAD_CODE,
               ADDRESS_UPDATED, WAKE_TIMEOUT, BUSY_CONSOLE, REFUSED, INCOMPATIBLE, TIMED_OUT,
               REST_FAILED, REST_SENT, REST_CONFIRMED, REST_TIMEOUT, SUSPENDED, WAIT_DECODER, SIGNED_OUT, UNKNOWN_ACCOUNT, ID_SAVED, ALREADY_LINKED } Notice;

enum { VIDAA_PSN_CODE_MAX = 1024, VIDAA_MAX_CONSOLES = 64, NAME_CHARS = 24, NAME_BYTES = 2*NAME_CHARS+1 };

typedef struct {
    Pair pair;
    bool ps4;
    char name[32], user[32];
    char console_alias[NAME_BYTES], user_alias[NAME_BYTES];
} SavedConsoleInfo;
static inline const char *display_name(const SavedConsoleInfo *entry, bool console) {
    if (console) return *entry->console_alias ? entry->console_alias : entry->name;
    return *entry->user_alias ? entry->user_alias : entry->user;
}

void vidaa_load_names(SavedConsoleInfo *entries, size_t count);
bool vidaa_save_name(const Pair *pair, bool console, const char *alias);

enum { NAME_KEYS = 50, NAME_LANG = 50, NAME_CASE, NAME_SPACE, NAME_ERASE, NAME_CLEAR, NAME_SAVE,
       NAME_ACTIONS = NAME_SAVE + 1 - NAME_KEYS };

static inline unsigned name_length(const char *s) {
    unsigned n = 0;
    for (; *s; ++s) n += ((unsigned char)*s & 0xc0) != 0x80;
    return n;
}

static inline const char *name_letter(int index, bool russian, bool upper, char glyph[3]) {
    const char *lower = "абвгдеёжзийклмнопрстуфхцчшщъыьэюя";
    const char *caps = "АБВГДЕЁЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯ";
    const char *latin = upper ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ" : "abcdefghijklmnopqrstuvwxyz";
    if (russian && index < 33) {
        memcpy(glyph, (upper ? caps : lower)+2*index, 2);
        glyph[2] = 0;
    } else {
        glyph[0] = russian ? "0123456789-_.!()+ "[index-33] :
                   index < 26 ? latin[index] : "0123456789-_.,!()+=@#&?/"[index-26];
        glyph[1] = 0;
    }
    return glyph;
}


typedef struct {
    Profile settings;
    PanelHdr panel_hdr;
    Pair target;
    Page page;
    Notice notice;
    int focus;
    char digits[21];
    char alias[NAME_BYTES];
    /* Directory cursors reference pairings, never the active play selection. */
    size_t person, device;
    struct { Page page; int focus; size_t person, device; } trail[8];
    unsigned depth;
    int panel, linked_offset;
    bool reveal_id, identify, reuse, offered, rename_user;
    bool name_russian, replace_alias;
    char nickname[17], qr_url[768], code[VIDAA_PSN_CODE_MAX + 1];
    bool uppercase, sony, replace_ip;
    Page account_method;
    VideoStatus video;
    PadStatus controller;
    VideoQuality draft_quality;
    unsigned preset;
    bool stream_menu, rest_confirm;
    int stream_focus;
    int second_choice, second_preview;
    bool second_busy;
    /* Only the last live primary player, never a highlighted profile. RAM only. */
    bool played_ps5, play_after_pick;
    uint8_t played_mac[6], played_account[8];
    PlayerSwitch player_switch;
    bool display_blocked;
    unsigned low_battery; /* Visible warning bits, one per controller slot. */
    PadBattery batteries[VIDAA_MAX_PADS];
    batt_warn_t battery_warn[VIDAA_MAX_PADS];
    uint32_t settings_changed;
    bool settings_pending, previous_rumble_off, previous_touch_off;
    uint8_t previous_smoothing, previous_stats_corner;
    int storage_code;
    uint32_t boot, last_report, last_window;
    unsigned pad_grabbed, pad_failed;
    LanlogState logging;
    char events[5][32], report[512];
    uint32_t started;
    unsigned searched, wait_seconds;
    uint32_t last_wake, last_probe, console_checked_at;
    ConsoleState console_state;
    unsigned retries;
    bool changing_ip, relocated, saw_other, restarting;
    bool home_probing, console_stale, check_only, rest_from_home, rest_sent, rest_saw_ready;
    bool redraw, quit, checking, storage_error, dirty, address_pending;
    SavedConsoleInfo consoles[VIDAA_MAX_CONSOLES];
    size_t console_count, active_console;
    bool initial_picker, adding_profile;
    Page profile_origin;
    unsigned pad_count, pad_mask, login_seat;
    size_t user_count;
    bool pair_ps4, target_ps4, needs_second_account, core_qr, has_psn;
    RouteMode route, draft_route;
} Model;

/* Wake and the post-command rest probe each have their own deadline. */
enum { POWER_WAIT_MS = 25000 };
static inline unsigned power_seconds_left(uint32_t elapsed) {
    return elapsed >= POWER_WAIT_MS ? 0 : (POWER_WAIT_MS - elapsed + 999) / 1000;
}

static inline bool vidaa_streaming(const Model *m) {
    return m->page == PLAYING || (m->page == RESTING && !m->rest_from_home && !m->rest_sent) ||
           (m->page == QUALITY && m->stream_menu) || (m->page == LOGIN && m->login_seat > 0);
}

/* Keep the PS5 preference while using the codec supported by the selected console. */
static inline VideoQuality vidaa_effective_quality(const Model *m) {
    VideoQuality quality = m->settings.quality;
    if (m->pair_ps4) quality.codec = STREAM_AVC;
    return quality;
}

/* Smoothing is the only quality control applied to a running session. */
static inline bool vidaa_needs_restart(const Model *m) {
    VideoQuality a = vidaa_effective_quality(m), b = m->draft_quality;
    if (m->pair_ps4) b.codec = STREAM_AVC;
    return m->stream_menu && (a.resolution != b.resolution || a.fps != b.fps ||
           a.bitrate != b.bitrate || a.codec != b.codec ||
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
bool remote_remove_console(const Pair *pair);
void vidaa_load_profiles(Model *m);

static inline bool vidaa_same_console(const Pair *a, const Pair *b) {
    return !memcmp(a->mac, b->mac, sizeof a->mac);
}

/* Core stores one pairing per console and account. A console can have many
 * accounts. Different consoles can share a LAN address in different homes. */
static inline int vidaa_choices(const Model *m, Page picker, size_t out[VIDAA_MAX_CONSOLES]) {
    int n = 0;
    for (size_t i = 0; i < m->console_count; ++i) {
        const Pair *p = &m->consoles[i].pair;
        if (picker == PICK_PROFILE) {
            if (vidaa_same_console(p, &m->settings.pair)) out[n++] = i;
        } else {
            int j = 0;
            while (j < n && !vidaa_same_console(p, &m->consoles[out[j]].pair)) ++j;
            if (j == n) out[n++] = i;
            else if (i == m->active_console) out[j] = i;
        }
    }
    return n;
}

/* Index zero is automatic assignment. The other choices are pairings on
 * this PS5 only, never the main account or a user from another console. */
static inline int vidaa_second_choices(const Model *m, size_t out[VIDAA_MAX_CONSOLES+1]) {
    int count = 1;
    if (m->pair_ps4) return count;
    for (size_t i = 0; i < m->console_count; ++i) {
        const Pair *p = &m->consoles[i].pair;
        if (vidaa_same_console(&m->settings.pair, p) && memcmp(m->settings.pair.account, p->account, 8))
            out[count++] = i;
    }
    return count;
}

static inline int vidaa_home_actions(const Model *m, HomeAction out[HOME_ACTION_COUNT]) {
    int n = 0;
    if (!m->settings.paired || m->page == ADD_CONSOLE) {
        out[n++] = HOME_FIND;
        out[n++] = HOME_MANUAL_IP;
        if (m->page == ADD_CONSOLE) return n;
        out[n++] = HOME_LANGUAGE;
        if (m->has_psn) out[n++] = HOME_SIGN_OUT;
        out[n++] = HOME_QUALITY;
        out[n++] = HOME_DIAGNOSTICS;
        return n;
    }
    if (m->page == SETTINGS) {
        out[n++] = HOME_PROFILES;
        out[n++] = HOME_CONSOLES;
        out[n++] = HOME_DIAGNOSTICS;
        out[n++] = HOME_LANGUAGE;
        if (m->has_psn) out[n++] = HOME_SIGN_OUT;
        return n;
    }
    size_t rows[VIDAA_MAX_CONSOLES];
    bool profiles = vidaa_choices(m, PICK_PROFILE, rows) > 1;
    out[n++] = HOME_PLAY;
    if (profiles || m->console_count < VIDAA_MAX_CONSOLES)
        out[n++] = profiles ? HOME_SWITCH_PROFILE : HOME_ADD_PROFILE;
    if (vidaa_choices(m, PICK_CONSOLE, rows) > 1) out[n++] = HOME_SWITCH_CONSOLE;
    out[n++] = HOME_QUALITY;
    out[n++] = HOME_SETTINGS;
    /* Rest only when the console answers awake. Manual refresh is always
     * available except in standby, where Play itself wakes the console. */
    if (m->console_state == CONSOLE_READY) out[n++] = HOME_REST;
    else if (m->console_state != CONSOLE_STANDBY) out[n++] = HOME_CHECK;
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
void vidaa_draw_overlay(const Model *model, uint32_t *pixels, int width, int height, int stride);
