/* vidaa/model.c - console selection, discovery, pairing and play. */
#include "directory.h"
#include "lookup.h"
#include "phone.h"
#include "psn.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void flush_settings(Model *m);
static void home_probe_stop(Model *m);
static void home_probe_start(Model *m, bool force);
static void connect_failed(Model *m, Result result, bool setup);
static void begin_connection(Model *m);

enum {
    RETRY_LIMIT = 10, RETRY_MS = 2000, CLOSE_MS = 30000,
    HOME_PROBE_MS = 3200, HOME_REFRESH_MS = 15000
};

static void focus_home_action(Model *m, HomeAction action) {
    int idx = vidaa_home_index(m, action);
    m->focus = idx >= 0 ? idx : 0;
}

static bool changing_player(const Model *m) {
    const Pair *p = &m->settings.pair;
    return m->played_ps5 && !m->pair_ps4 && m->settings.paired &&
           !memcmp(m->played_mac, p->mac, sizeof p->mac) &&
           memcmp(m->played_account, p->account, sizeof p->account);
}

static const Pair *previous_player(const Model *m) {
    if (!changing_player(m)) return NULL;
    for (size_t i = 0; i < m->console_count; ++i) {
        const SavedConsoleInfo *entry = &m->consoles[i];
        if (!entry->ps4 && vidaa_same_console(&m->settings.pair, &entry->pair) &&
            !memcmp(m->played_account, entry->pair.account, sizeof m->played_account))
            return &entry->pair;
    }
    return NULL;
}

static void set_console_state(Model *m, ConsoleState next, uint32_t now) {
    HomeAction previous_action = HOME_PLAY;
    HomeAction actions[HOME_ACTION_COUNT];
    int count = vidaa_home_actions(m, actions);
    if (m->focus >= 0 && m->focus < count) previous_action = actions[m->focus];
    bool changed = m->console_state != next;
    m->console_state = next;
    if (m->page == HOME && m->notice == REST_CONFIRMED &&
        next != CONSOLE_STANDBY && next != CONSOLE_CHECKING)
        m->notice = m->storage_error ? NO_STORE : HINT;
    if (next != CONSOLE_CHECKING) {
        m->console_checked_at = now;
        m->console_stale = false;
    }
    if (m->page == HOME && !m->rest_confirm) {
        focus_home_action(m, previous_action);
        if (changed) m->redraw = true;
    }
}

static void home_probe_stop(Model *m) {
    if (m->home_probing) {
        search_end();
        m->home_probing = false;
    }
}

static void home_probe_start(Model *m, bool force) {
    if (m->page != HOME || !m->settings.paired || m->rest_confirm ||
        m->home_probing || m->checking || remote_closing()) return;
    uint32_t now = vidaa_time();
    if (!force && !m->console_stale && m->console_state != CONSOLE_UNKNOWN &&
        now - m->console_checked_at < HOME_REFRESH_MS) return;
    if (search_begin(m->settings.pair.ip)) {
        m->home_probing = true;
        m->console_stale = false;
        m->last_probe = now;
        set_console_state(m, CONSOLE_CHECKING, now);
    } else {
        /* Even a previously confirmed READY expires when no socket can be opened. */
        set_console_state(m, CONSOLE_OFFLINE, now);
    }
}

/* A transient connectivity notice must not contradict a fresh positive status. */
static void clear_stale_notice(Model *m) {
    switch (m->notice) {
        case NO_REPLY: case NETWORK: case OFFLINE: case WRONG_HOST: case WAKE_TIMEOUT:
        case TIMED_OUT: case REFUSED: case BUSY_CONSOLE: case REST_TIMEOUT:
            m->notice = m->storage_error ? NO_STORE : HINT;
            m->redraw = true;
            break;
        default: break;
    }
}

static void page(Model *m, Page next, Notice note) {
    if (next != PLAYING && next != QUALITY) {
        flush_settings(m);
        if (vidaa_home_menu(next) && note == HINT && m->dirty) note = NO_STORE;
        m->display_blocked = false;
        m->low_battery = 0;
        /* An extra player's PIN does not end the stream. */
        if (next != LOGIN || !m->login_seat) memset(m->battery_warn, 0, sizeof m->battery_warn);
    }
    m->reveal_id = false;
    m->panel = m->linked_offset = 0;
    diagnostic_event(m, next, note);
    if (m->page == PHONE_QR) phone_close();
    if (m->page == SONY_QR && m->core_qr) {
        remote_psn_qr_cancel();
        m->core_qr = false;
        /* Authorization may complete concurrently with Back, before the PIN page. */
        m->has_psn = remote_has_psn_session();
        m->user_count = remote_user_count();
    }
    if (m->page == RESOLVING) {
        if (m->sony) psn_cancel();
        else lookup_cancel();
    }
    memset(m->qr_url, 0, sizeof m->qr_url);
    memset(m->code, 0, sizeof m->code);
    m->uppercase = false;
    m->replace_ip = false;
    home_probe_stop(m);
    if (vidaa_home_menu(next)) {
        memset(&m->target, 0, sizeof m->target);
        m->depth = 0;
        m->device = m->active_console;
        m->identify = m->reuse = m->offered = false;
        m->initial_picker = m->adding_profile = false;
        m->profile_origin = HOME;
        m->target_ps4 = false;
        search_set_ps4(m->pair_ps4);
        remote_set_ps4(m->pair_ps4);
        m->stream_menu = m->rest_confirm = false;
        m->play_after_pick = false;
        m->player_switch = SWITCH_NONE;
        m->stream_focus = 0;
        m->login_seat = 0;
        m->restarting = m->check_only = m->rest_from_home = m->rest_sent = m->rest_saw_ready = false;
        m->changing_ip = m->relocated = m->saw_other = false;
        m->retries = 0;
    }
    if (vidaa_home_menu(next) || next == ADDRESS || next == SCANNING) {
        memset(m->nickname, 0, sizeof m->nickname);
        m->account_method = NICKNAME;
    }
    /* Keep a manual-address generation probe alive if a saved account
     * is chosen before the PS4/PS5 reply arrives. */
    if (m->checking && next != REUSE_PROFILE && next != NICKNAME && next != PIN) {
        search_end();
        m->checking = false;
    }
    m->page = next;
    m->notice = note;
    m->started = vidaa_time();
    m->wait_seconds = next == WAKING ? power_seconds_left(0) : 0;
    memset(m->digits, 0, sizeof m->digits);
    m->focus = 0;
    m->redraw = true;
}

static void return_to_menu(Model *m, Page menu, HomeAction action) {
    if (m->settings.paired && menu == HOME) m->console_stale = true;
    page(m, menu, HINT);
    focus_home_action(m, action);
}

static void finish(Model *m, Notice note) {
    home_probe_stop(m);
    search_end();
    remote_stop();
    if (vidaa_streaming(m) || m->page == CONNECTING || m->page == LOGIN) m->video = remote_video_status();
    if (m->settings.paired && m->page != HOME) m->console_stale = true;
    m->login_seat = 0;
    page(m, HOME, note);
}

void vidaa_stream_error(Model *m) {
    finish(m, NO_VIDEO);
}

void vidaa_foreground(Model *m) {
    if (m->settings.paired) {
        m->console_stale = true;
        if (m->page == HOME) home_probe_start(m, true);
    }
}

void vidaa_suspend(Model *m) {
    bool picking = m->initial_picker && m->page == PICK_CONSOLE;
    int focus = m->focus;
    bool interrupted = vidaa_streaming(m) || m->page == VERIFYING || m->page == CONNECTING ||
                       m->page == LOGIN || m->page == RETRYING || m->page == RELOCATING ||
                       m->page == WAKING || m->page == LINKING || m->page == RESTING;
    finish(m, interrupted ? SUSPENDED : HINT);
    if (picking) {
        page(m, PICK_CONSOLE, HINT);
        m->initial_picker = true;
        m->focus = focus;
    }
    if (m->settings.paired) {
        m->console_state = CONSOLE_UNKNOWN;
        m->console_checked_at = 0;
        m->console_stale = true;
    }
    lanlog_stop();
    m->logging = LOG_OFF;
}

static bool save_profile(Model *m, const Profile *profile) {
    bool saved = vidaa_save(profile);
    m->settings_pending = false;
    m->storage_error = m->dirty = !saved;
    m->storage_code = vidaa_storage_error();
    diagnostic_record(m, saved ? "storage saved" : "store failed");
    return saved;
}

/* A failed write is retriable. Never automatically replace an unreadable profile
 * with the startup defaults. Explicit pairing may create a fresh profile. */
static bool save_settings(Model *m) {
    if (m->storage_error && !m->dirty) return false;
    if (!save_profile(m, &m->settings)) return false;
    if (m->address_pending) {
        if (!remote_update_console_address(&m->settings.pair, m->pair_ps4)) {
            m->storage_error = m->dirty = true;
            return false;
        }
        m->address_pending = false;
    }
    return true;
}

static bool same_pair(const Pair *a, const Pair *b) {
    return vidaa_same_console(a, b) &&
           !memcmp(a->account, b->account, sizeof a->account);
}

static void reload_profiles(Model *m) {
    memset(m->consoles, 0, sizeof m->consoles);
    m->console_count = remote_list_consoles(m->consoles, VIDAA_MAX_CONSOLES);
    vidaa_load_names(m->consoles, m->console_count);
    m->active_console = m->console_count;
    for (size_t i = 0; i < m->console_count; ++i)
        if (m->settings.paired && same_pair(&m->consoles[i].pair, &m->settings.pair)) {
            m->active_console = i;
            m->pair_ps4 = m->consoles[i].ps4;
            break;
        }
    m->user_count = remote_user_count();
}

static void select_profile(Model *m, size_t index) {
    m->active_console = index;
    m->settings.paired = true;
    m->settings.pair = m->consoles[index].pair;
    m->pair_ps4 = m->consoles[index].ps4;
    m->video = (VideoStatus){0};
}

static void open_picker(Model *m, Page picker, bool initial) {
    size_t rows[VIDAA_MAX_CONSOLES];
    int count = vidaa_choices(m, picker, rows);
    if (count < 2) {
        /* Core may still have the sole console if the old selection is absent. */
        if (initial && count && !m->settings.paired) select_profile(m, rows[0]);
        return;
    }
    m->device = m->active_console;
    page(m, picker, HINT);
    m->initial_picker = initial;
    for (int i = 0; i < count; ++i)
        if (rows[i] == m->active_console) m->focus = i;
}

void vidaa_load_profiles(Model *m) {
    reload_profiles(m);
    m->has_psn = remote_has_psn_session();
    if (m->active_console < m->console_count) {
        /* Internet play can refresh the keys independently of hotaru.v1. */
        Pair *saved = &m->consoles[m->active_console].pair;
        memcpy(m->settings.pair.key, saved->key, sizeof saved->key);
        memcpy(m->settings.pair.registration, saved->registration, sizeof saved->registration);
    }
    open_picker(m, PICK_CONSOLE, true);
    search_set_ps4(m->pair_ps4);
    remote_set_ps4(m->pair_ps4);
}

/* Only directory pages push a parent. Transient network and keyboard
 * steps share that parent so repeated retries cannot accumulate history. */
static void enter(Model *m, Page next) {
    if (m->depth >= sizeof m->trail / sizeof m->trail[0]) return;
    unsigned d = m->depth++;
    m->trail[d].page = m->page;
    m->trail[d].focus = m->focus;
    m->trail[d].person = m->person;
    m->trail[d].device = m->device;
    page(m, next, HINT);
}

static void go_back(Model *m) {
    if (!m->depth) {
        return_to_menu(m, HOME, m->page == PICK_CONSOLE ? HOME_SWITCH_CONSOLE : HOME_SWITCH_PROFILE);
        return;
    }
    unsigned d = --m->depth;
    m->person = m->trail[d].person;
    m->device = m->trail[d].device;
    page(m, m->trail[d].page, HINT);
    m->focus = m->trail[d].focus;
}

static void edit_name(Model *m, size_t index, bool player) {
    const SavedConsoleInfo *e = &m->consoles[index];
    m->rename_user = player;
    strcpy(m->alias, player ? e->user_alias : e->console_alias);
    m->name_russian = !m->settings.english;
    enter(m, EDIT_NAME);
    m->replace_alias = *m->alias != 0;
    m->uppercase = true;
}

static void name_key(Model *m, VidaaKey key) {
    m->redraw = true;
    if (key == VIDAA_BACK || (key == VIDAA_OK && m->focus == NAME_SAVE)) {
        if (key != VIDAA_BACK) {
            size_t index = m->rename_user ? m->person : m->device;
            size_t len = strlen(m->alias);
            while (len && m->alias[len-1] == ' ') m->alias[--len] = 0;
            if (index >= m->console_count ||
                !vidaa_save_name(&m->consoles[index].pair, !m->rename_user, m->alias)) {
                m->notice = CANNOT_SAVE;
                return;
            }
            vidaa_load_names(m->consoles, m->console_count);
        }
        memset(m->alias, 0, sizeof m->alias);
        go_back(m);
        return;
    }
    int f = m->focus;
    if (key == VIDAA_LEFT || key == VIDAA_RIGHT) {
        int n = f < NAME_KEYS ? 10 : NAME_ACTIONS;
        int base = f < NAME_KEYS ? f-f%10 : NAME_KEYS;
        m->focus = base+(f-base+(key == VIDAA_LEFT ? n-1 : 1))%n;
    } else if (key == VIDAA_UP || key == VIDAA_DOWN) {
        bool up = key == VIDAA_UP;
        if (f >= NAME_KEYS)
            m->focus = (up ? 40 : 0) + ((f-NAME_KEYS)*10+5)/NAME_ACTIONS;
        else if (up ? f < 10 : f >= 40)
            m->focus = NAME_KEYS + ((f%10)*2+1)*NAME_ACTIONS/20;
        else m->focus = f + (up ? -10 : 10);
    } else if (key == VIDAA_OK && f == NAME_LANG) m->name_russian = !m->name_russian;
    else if (key == VIDAA_OK && f == NAME_CASE) m->uppercase = !m->uppercase;
    else if (key == VIDAA_OK && f == NAME_CLEAR) {
        memset(m->alias, 0, sizeof m->alias);
        m->replace_alias = false;
        m->uppercase = true;
        m->notice = HINT;
    } else if (key == VIDAA_OK && f == NAME_ERASE) {
        m->replace_alias = false;
        size_t len = strlen(m->alias);
        if (len) {
            do { --len; } while (len && ((unsigned char)m->alias[len] & 0xc0) == 0x80);
            m->alias[len] = 0;
        }
        m->notice = HINT;
    } else if (key == VIDAA_OK || (key >= VIDAA_0 && key <= VIDAA_9)) {
        char glyph[3] = {0};
        if (key != VIDAA_OK) glyph[0] = '0'+key-VIDAA_0;
        else if (f == NAME_SPACE) glyph[0] = ' ';
        else name_letter(f, m->name_russian, m->uppercase, glyph);
        size_t n = m->replace_alias ? 0 : strlen(m->alias);
        if (*glyph == ' ' && (!n || m->alias[n-1] == ' ')) return;
        if ((n && name_length(m->alias) >= NAME_CHARS) || n+strlen(glyph) >= sizeof m->alias) {
            m->notice = INVALID;
            return;
        }
        m->replace_alias = false;
        strcpy(m->alias+n, glyph);
        if (!n) m->uppercase = false;
        m->notice = HINT;
    }
}

static void choose_player(Model *m, size_t index) {
    if (index != m->active_console) {
        if (m->address_pending && !save_settings(m)) {
            page(m, HOME, NO_STORE);
            return;
        }
        select_profile(m, index);
        save_settings(m);
    }
    m->console_state = CONSOLE_UNKNOWN;
    m->console_checked_at = 0;
    m->console_stale = true;
    bool play = m->play_after_pick && m->page == PICK_PROFILE;
    page(m, HOME, m->storage_error ? NO_STORE : HINT);
    if (play && !m->storage_error) {
        if (remote_closing()) page(m, RETRYING, WAIT_DECODER);
        else begin_connection(m);
    }
}

/* DHCP changes affect the console, including all of its other accounts. */
static bool remember_address(Model *m, const char *address) {
    Pair *p = &m->settings.pair;
    if (!strcmp(p->ip, address)) return !m->dirty || save_settings(m);
    memset(p->ip, 0, sizeof p->ip);
    strcpy(p->ip, address);
    for (size_t i = 0; i < m->console_count; ++i)
        if (vidaa_same_console(&m->consoles[i].pair, p))
            memcpy(m->consoles[i].pair.ip, p->ip, sizeof p->ip);
    m->redraw = true;
    m->address_pending = true;
    return save_settings(m);
}

static void clear_unused_names(const Model *m, const Pair *old) {
    bool user = false, device = false;
    for (size_t i = 0; i < m->console_count; ++i) {
        const Pair *p = &m->consoles[i].pair;
        user |= same_account(p, old);
        device |= vidaa_same_console(p, old);
    }
    if (!user) (void)vidaa_save_name(old, false, "");
    if (!device) (void)vidaa_save_name(old, true, "");
}

static bool forget_pair(Model *m) {
    if (m->person >= m->console_count) return false;
    Pair old = m->consoles[m->person].pair;
    if (!same_pair(&old, &m->settings.pair)) {
        if (!remote_remove_console(&old)) return false;
        reload_profiles(m);
        clear_unused_names(m, &old);
        return true;
    }
    Profile next = m->settings;
    next.paired = false;
    next.pair = (Pair){0};
    bool next_ps4 = false;
    for (size_t i = 0; i < m->console_count; ++i) {
        if (same_pair(&m->consoles[i].pair, &m->settings.pair)) continue;
        bool same_console = vidaa_same_console(&m->consoles[i].pair, &m->settings.pair);
        if (next.paired && !same_console) continue;
        next.pair = m->consoles[i].pair;
        next.paired = true;
        next_ps4 = m->consoles[i].ps4;
        if (same_console) break;
    }
    /* A failed profile write must leave the core untouched. If removing
     * the pairing fails, restore the previous selection and let the user retry. */
    if (!save_profile(m, &next)) return false;
    if (!remote_remove_console(&m->settings.pair)) {
        save_profile(m, &m->settings);
        return false;
    }
    m->settings = next;
    m->address_pending = false;
    m->pair_ps4 = next_ps4;
    reload_profiles(m);
    clear_unused_names(m, &old);
    m->video = (VideoStatus){0};
    m->console_state = CONSOLE_UNKNOWN;
    m->console_checked_at = 0;
    m->console_stale = next.paired;
    return true;
}

/* Coalesce live controls only. Pairing, address changes and explicit saves
 * keep their synchronous result. Returning to the original values costs no IO. */
static void remember_live_settings(Model *m) {
    if (m->settings_pending) return;
    m->previous_smoothing = m->settings.quality.smoothing;
    m->previous_stats_corner = m->settings.stats_corner;
    m->previous_rumble_off = m->settings.rumble_off;
    m->previous_touch_off = m->settings.touch_off;
}

static void defer_live_settings(Model *m) {
    m->settings_changed = vidaa_time();
    m->settings_pending = m->settings.quality.smoothing != m->previous_smoothing ||
                          m->settings.stats_corner != m->previous_stats_corner ||
                          m->settings.rumble_off != m->previous_rumble_off ||
                          m->settings.touch_off != m->previous_touch_off;
}

static void flush_settings(Model *m) {
    if (!m->settings_pending) return;
    m->settings_pending = false;
    if (!save_settings(m)) {
        m->notice = NO_STORE;
        m->redraw = true;
    }
}

static void edit_ip(Model *m, Page next, const char *address) {
    page(m, next, HINT);
    if (*address) {
        strcpy(m->digits, address);
        m->focus = 12;
        m->replace_ip = true;
    }
}

static void focus_current(Model *m) {
    DirectoryRow rows[DIRECTORY_MAX];
    int count = directory_rows(m, m->page, rows);
    for (int i = 0; i < count; ++i) {
        size_t index = rows[i].index;
        if (rows[i].kind == ROW_DEVICE && index == m->active_console) m->focus = i;
        if (rows[i].kind == ROW_PLAYER) {
            if (m->page == PROFILES ? same_account(&m->consoles[index].pair, &m->settings.pair) :
                index == (m->page == REUSE_PROFILE ? m->person : m->active_console)) m->focus = i;
        }
    }
}

static void start_add(Model *m, size_t device, bool reuse) {
    const SavedConsoleInfo *e = device < m->console_count ? &m->consoles[device] : NULL;
    if (m->address_pending && !save_settings(m)) { m->notice = NO_STORE; return; }
    home_probe_stop(m);
    search_set_ps4(e ? e->ps4 : m->pair_ps4);
    if (!search_begin(e ? e->pair.ip : m->settings.pair.ip)) {
        search_set_ps4(m->pair_ps4);
        m->notice = NETWORK;
        return;
    }
    m->profile_origin = m->page;
    enter(m, VERIFYING);
    m->device = device;
    m->adding_profile = m->check_only = true;
    m->reuse = reuse;
    m->target_ps4 = e ? e->ps4 : m->pair_ps4;
    m->target = (Pair){0};
    memset(m->nickname, 0, sizeof m->nickname);
}

static void cancel_add(Model *m) {
    search_end();
    m->checking = m->adding_profile = m->check_only = false;
    m->offered = m->reuse = m->relocated = m->saw_other = false;
    m->target = (Pair){0};
    m->target_ps4 = false;
    memset(m->nickname, 0, sizeof m->nickname);
    search_set_ps4(m->pair_ps4);
    remote_set_ps4(m->pair_ps4);
    m->profile_origin = HOME;
    go_back(m);
}

static void reuse_player(Model *m, size_t index) {
    /* Only the account travels. The target gets its own registration and keys. */
    memcpy(m->target.account, m->consoles[index].pair.account, sizeof m->target.account);
    m->person = index;
    m->reuse = true;
    m->account_method = REUSE_PROFILE;
    page(m, PIN, HINT);
}

static void offer_players(Model *m, Notice note) {
    DirectoryRow rows[DIRECTORY_MAX];
    m->offered = directory_rows(m, REUSE_PROFILE, rows) > 1;
    page(m, m->offered ? REUSE_PROFILE : NICKNAME, note);
}

static void end_lookup(Model *m, Notice result) {
    size_t match = m->person;
    m->identify = false;
    memset(m->nickname, 0, sizeof m->nickname);
    m->target = (Pair){0};
    go_back(m);
    if (result == ID_SAVED) {
        if (m->page == PROFILE_DETAIL) m->person = match;
        if (m->page == PROFILES) {
            DirectoryRow rows[DIRECTORY_MAX];
            int n = directory_rows(m, PROFILES, rows);
            for (int i = 0; i < n; ++i)
                if (rows[i].kind == ROW_PLAYER && rows[i].index == match) m->focus = i;
        }
    }
    m->notice = result;
}

static void profile_panel_key(Model *m, VidaaKey key, size_t index) {
    bool lookup = !*m->consoles[index].user;
    int links = 0;
    for (size_t i = 0; i < m->console_count; ++i)
        links += same_account(&m->consoles[index].pair, &m->consoles[i].pair);
    if (key == VIDAA_BACK || key == VIDAA_LEFT) {
        m->panel = m->linked_offset = 0;
        m->reveal_id = false;
    } else if (key == VIDAA_UP || key == VIDAA_DOWN) {
        if (m->panel == PANEL_DEVICES && key == VIDAA_DOWN && m->linked_offset+2 < links)
            ++m->linked_offset;
        else if (m->panel == PANEL_DEVICES && key == VIDAA_UP && m->linked_offset)
            --m->linked_offset;
        else if (key == VIDAA_UP)
            m->panel = m->panel == PANEL_DEVICES && lookup ? PANEL_LOOKUP : PANEL_ID;
        else if (m->panel == PANEL_ID && lookup) m->panel = PANEL_LOOKUP;
        else if (links > 2) m->panel = PANEL_DEVICES;
        m->reveal_id = false;
    } else if (key == VIDAA_OK && m->panel == PANEL_ID) {
        m->reveal_id = !m->reveal_id;
    } else if (key == VIDAA_OK && m->panel == PANEL_LOOKUP) {
        enter(m, NICKNAME);
        m->identify = true;
        m->target = (Pair){0};
        memset(m->nickname, 0, sizeof m->nickname);
    }
}

static void directory_key(Model *m, VidaaKey key) {
    DirectoryRow rows[DIRECTORY_MAX];
    int count = 0;
    m->redraw = true;
    if (m->page == PICK_CONSOLE) {
        size_t devices[VIDAA_MAX_CONSOLES];
        count = vidaa_choices(m, PICK_CONSOLE, devices);
        for (int i = 0; i < count; ++i) rows[i] = (DirectoryRow){ROW_DEVICE, devices[i]};
    } else count = directory_rows(m, m->page, rows);
    if (!count) { go_back(m); return; }
    if (m->focus < 0 || m->focus >= count) m->focus = 0;
    DirectoryRow row = rows[m->focus];
    size_t index = row.index;
    if (m->panel) {
        profile_panel_key(m, key, m->page == PROFILE_DETAIL ? m->person : index);
        return;
    }
    if (key == VIDAA_BACK) {
        if (m->page == REUSE_PROFILE) {
            if (m->adding_profile) cancel_add(m);
            else if (m->profile_origin == SCANNING) return_to_menu(m, ADD_CONSOLE, HOME_FIND);
            else edit_ip(m, ADDRESS, m->target.ip);
        } else if (m->page == CONFIRM_ID) end_lookup(m, HINT);
        else go_back(m);
        return;
    }
    if (key == VIDAA_RIGHT && (m->page == PROFILE_DETAIL || (m->page == PROFILES && row.kind == ROW_PLAYER))) {
        m->panel = PANEL_ID;
        return;
    }
    if (key == VIDAA_RIGHT && m->page == PICK_PROFILE && row.kind == ROW_PLAYER) {
        enter(m, PROFILE_DETAIL);
        m->person = index;
        return;
    }
    if (key == VIDAA_UP || key == VIDAA_LEFT) m->focus = (m->focus+count-1)%count;
    if (key == VIDAA_DOWN || key == VIDAA_RIGHT) m->focus = (m->focus+1)%count;
    if (key != VIDAA_OK) return;
    switch (row.kind) {
        case ROW_PLAYER:
            if (m->page == PICK_PROFILE) choose_player(m, index);
            else if (m->page == REUSE_PROFILE) reuse_player(m, index);
            else {
                enter(m, m->page == UNLINK_PROFILE ? FORGET : PROFILE_DETAIL);
                m->person = index;
            }
            break;
        case ROW_DEVICE:
            if (m->page == PICK_CONSOLE) {
                m->device = index;
                if (directory_rows(m, UNLINK_PROFILE, rows) > 1) {
                    enter(m, PICK_PROFILE);
                    focus_current(m);
                } else choose_player(m, index);
            } else if (m->page == CONSOLES) {
                enter(m, CONSOLE_DETAIL);
                m->device = index;
            } else start_add(m, index, m->page == LINK_TARGET);
            break;
        case ROW_ADD_PLAYER:
            if (m->page == PROFILES) {
                if (directory_rows(m, ADD_TARGET, rows) > 1) {
                    enter(m, ADD_TARGET);
                    focus_current(m);
                } else start_add(m, rows[0].index, false);
            } else start_add(m, m->device, false);
            break;
        case ROW_ADD_DEVICE: page(m, ADD_CONSOLE, HINT); break;
        case ROW_NEW_PLAYER:
            memset(m->target.account, 0, sizeof m->target.account);
            page(m, NICKNAME, HINT);
            break;
        case ROW_RENAME: edit_name(m, index, m->page == PROFILE_DETAIL); break;
        case ROW_LINK:
            if (index < m->console_count) start_add(m, index, true);
            else enter(m, LINK_TARGET);
            break;
        case ROW_ADDRESS:
            enter(m, CHANGE_IP);
            search_set_ps4(m->consoles[index].ps4);
            strcpy(m->digits, m->consoles[index].pair.ip);
            m->replace_ip = true;
            m->focus = 12;
            break;
        case ROW_REMOVE:
            if (directory_rows(m, UNLINK_PROFILE, rows) > 1) {
                enter(m, UNLINK_PROFILE);
                focus_current(m);
            } else {
                enter(m, FORGET);
                m->person = index;
            }
            break;
        case ROW_ACCEPT:
            if (!remote_save_home_user(m->target.account, m->nickname)) { m->notice = CANNOT_SAVE; break; }
            for (size_t i = 0; i < m->console_count; ++i)
                if (same_account(&m->target, &m->consoles[i].pair))
                    strcpy(m->consoles[i].user, m->nickname);
            end_lookup(m, ID_SAVED);
            break;
        case ROW_CANCEL: end_lookup(m, HINT); break;
    }
}

static void submit(Model *m) {
    const char *s = m->digits;
    size_t n = strlen(s);
    m->notice = INVALID;
    if (m->page == LOG_ADDRESS && vidaa_private(s)) {
        if (strcmp(m->settings.log_ip, s) || m->dirty) {
            strcpy(m->settings.log_ip, s);
            save_settings(m);
        }
        lanlog_begin(s, vidaa_time());
        m->logging = lanlog_state();
        page(m, DIAGNOSTICS, HINT);
        diagnostic_report(m);
    } else if (m->page == CHANGE_IP && vidaa_private(s)) {
        if (search_begin(s)) {
            m->changing_ip = true;
            strcpy(m->target.ip, s);
            page(m, VERIFYING, HINT);
        } else m->notice = NETWORK;
    } else if (m->page == ADDRESS && vidaa_private(s)) {
        diagnostic_record(m, "manual address");
        memset(&m->target, 0, sizeof m->target);
        m->target_ps4 = false;
        strcpy(m->target.ip, s);
        m->profile_origin = ADDRESS;
        offer_players(m, HINT);
        /* An address can still pair if discovery replies are filtered by the LAN. */
        search_set_dual(true);
        m->checking = search_begin(m->target.ip);
    } else if (m->page == ACCOUNT && vidaa_account(s, m->target.account)) {
        m->account_method = ACCOUNT;
        page(m, PIN, HINT);
    } else if (m->page == PIN && n == 8) {
        if (m->adding_profile && linked(m, &m->target, directory_device(m))) {
            m->notice = ALREADY_LINKED;
            return;
        }
        if (remote_closing()) m->notice = WAIT_DECODER;
        else {
            remote_set_ps4(m->target_ps4);
            /* The PIN can be accepted by another console after a DHCP change.
             * Pass the selected identity to Core before it can persist the keys. */
            if (m->adding_profile) {
                const Pair *expected = directory_device(m);
                if (!memcmp(expected->mac, (uint8_t[6]){0}, sizeof expected->mac)) {
                    page(m, HOME, WRONG_HOST);
                    return;
                }
                memcpy(m->target.mac, expected->mac, sizeof m->target.mac);
            } else memset(m->target.mac, 0, sizeof m->target.mac);
            if (remote_link(&m->target, (uint32_t)strtoul(s, NULL, 10))) page(m, LINKING, HINT);
            else page(m, PIN, FAILED);
        }
    } else if (m->page == LOGIN && n == 4) {
        if (m->login_seat > 0) {
            remote_seat_login(m->login_seat, s);
            m->login_seat = 0;
            page(m, PLAYING, HINT);
            return;
        }
        remote_login(s);
        if (m->rest_from_home) {
            bool from_home = true;
            page(m, RESTING, HINT);
            m->rest_from_home = from_home;
        } else page(m, CONNECTING, HINT);
    }
}

static void type_digit(Model *m, char ch) {
    size_t n = strlen(m->digits);
    size_t max = vidaa_ip_field(m->page) ? 15 : m->page == ACCOUNT ? 20 : m->page == LOGIN ? 4 : 8;
    if (n < max) {
        m->digits[n] = ch;
        m->digits[n+1] = 0;
        m->notice = HINT;
        if (n+1 == max) m->focus = 12;
    }
}

static void keyboard(Model *m, VidaaKey key) {
    bool replace = m->replace_ip;
    m->replace_ip = false;
    if (key >= VIDAA_0 && key <= VIDAA_9) {
        if (replace) m->digits[0] = 0;
        type_digit(m, '0' + key - VIDAA_0);
        /* Physical digit buttons leave OK free for separators and confirmation. */
        if (vidaa_ip_field(m->page)) {
            unsigned dots = 0;
            for (const char *p = m->digits; *p; ++p) dots += *p == '.';
            m->focus = dots < 3 && strlen(m->digits) < 15 ? 9 : 12;
        } else if (m->page == ACCOUNT) m->focus = 12;
        return;
    }
    int f = m->focus;
    if (key == VIDAA_UP) m->focus = f >= 3 ? f-3 : 12;
    if (key == VIDAA_DOWN) m->focus = f >= 12 ? 0 : f >= 9 ? 12 : f+3;
    if (key == VIDAA_LEFT) m->focus = (f+12)%13;
    if (key == VIDAA_RIGHT) m->focus = (f+1)%13;
    if (key != VIDAA_OK) return;
    if (f == 12) submit(m);
    else if (f == 11) {
        size_t n = strlen(m->digits);
        if (n) m->digits[n-1] = 0;
        m->notice = HINT;
    } else if (f == 9 && !vidaa_ip_field(m->page)) {
        memset(m->digits, 0, sizeof m->digits);
        m->notice = HINT;
    } else type_digit(m, "123456789.0"[f]);
}

/* 8 columns, then submit. The first column also leads left to the other methods. */
static void text_input(Model *m, VidaaKey key) {
    bool nickname = m->page == NICKNAME;
    bool methods = nickname && !m->identify;
    if (!nickname) m->started = vidaa_time();
    int f = m->focus;
    char *s = nickname ? m->nickname : m->code;
    size_t n = strlen(s), limit = nickname ? sizeof m->nickname - 1 : sizeof m->code - 1;
    if (key >= VIDAA_UP && key <= VIDAA_RIGHT) {
        if (f >= 41) {
            if (key == VIDAA_DOWN) m->focus = f == 43 ? 41 : f+1;
            if (key == VIDAA_UP) m->focus = f == 41 ? 43 : f-1;
            if (key == VIDAA_RIGHT || key == VIDAA_LEFT) m->focus = (f-41)*16;
        } else if (f == 40) {
            if (key == VIDAA_UP) m->focus = 32;
            if (key == VIDAA_DOWN || key == VIDAA_RIGHT) m->focus = 0;
            if (key == VIDAA_LEFT) m->focus = methods ? 43 : 39;
        } else {
            if (key == VIDAA_DOWN) m->focus = f >= 32 ? 40 : f+8;
            if (key == VIDAA_UP) m->focus = f < 8 ? 40 : f-8;
            if (key == VIDAA_LEFT) m->focus = f%8 ? f-1 : methods ? 41+f/16 : f+7;
            if (key == VIDAA_RIGHT) m->focus = f%8 == 7 ? f-7 : f+1;
        }
        return;
    }
    if (key == VIDAA_OK && f == 41) {
        page(m, PHONE_QR, HINT);
        if (!phone_begin(m->target.ip, m->settings.english, m->qr_url)) {
            page(m, NICKNAME, PHONE_FAILED);
            m->focus = 41;
        }
    } else if (key == VIDAA_OK && f == 42) {
        page(m, SONY_QR, HINT);
        if (remote_psn_qr_start()) {
            m->core_qr = true;
        } else if (!psn_url(m->qr_url)) {
            page(m, NICKNAME, SIGNIN_FAILED);
            m->focus = 42;
        }
    } else if (key == VIDAA_OK && f == 43) {
        page(m, ACCOUNT, HINT);
    } else if (key == VIDAA_OK && f == 40) {
        if (nickname ? !lookup_valid(s) : !psn_valid(s)) {
            m->notice = nickname ? BAD_NAME : BAD_CODE;
            return;
        }
        m->sony = !nickname;
        bool started = nickname ? lookup_begin(s) : psn_begin(s);
        if (started) page(m, RESOLVING, HINT);
        else {
            page(m, NICKNAME, nickname ? LOOKUP_FAILED : SIGNIN_FAILED);
            m->focus = m->identify ? 40 : 42;
        }
    } else if (key == VIDAA_OK && f == 38) {
        m->uppercase = !m->uppercase;
    } else if (key == VIDAA_OK && f == 39) {
        if (n) s[n-1] = 0;
        m->notice = HINT;
    } else if (key == VIDAA_OK || (key >= VIDAA_0 && key <= VIDAA_9)) {
        if (n == limit) {
            m->notice = nickname ? BAD_NAME : BAD_CODE;
            return;
        }
        s[n] = key == VIDAA_OK ? vidaa_letter(f, m->uppercase) : (char)('0' + key - VIDAA_0);
        s[n+1] = 0;
        m->notice = HINT;
        if (n+1 == limit) m->focus = 40;
    }
}

static void open_quality(Model *m) {
    m->draft_quality = vidaa_effective_quality(m);
    m->draft_route = m->route;
    m->preset = quality_preset(m->draft_quality);
    page(m, QUALITY, HINT);
}

static bool try_internet(Model *m) {
    if (m->rest_from_home || m->changing_ip || m->check_only) return false;
    if (m->route != ROUTE_INTERNET &&
        (m->route != ROUTE_AUTO || !remote_wan_ready(&m->settings.pair))) return false;
    m->second_choice = m->second_preview = 0;
    m->second_busy = false;
    Result r = remote_connect_wan(&m->settings.pair, vidaa_effective_quality(m));
    if (r == WAIT) {
        m->video = remote_video_status();
        page(m, CONNECTING, HINT);
    } else connect_failed(m, r, true);
    return true;
}

/* Explicit Internet must also bypass LAN discovery when a decoder just closed
 * or a stream is restarted. Power commands always verify the console on LAN. */
static void begin_connection(Model *m) {
    if (m->route == ROUTE_INTERNET && try_internet(m)) return;
    search_set_ps4(m->pair_ps4);
    if (search_begin(m->settings.pair.ip)) page(m, VERIFYING, HINT);
    else if (!try_internet(m)) {
        set_console_state(m, CONSOLE_OFFLINE, vidaa_time());
        page(m, HOME, NETWORK);
    }
}

static void home(Model *m, VidaaKey key) {
    if (m->rest_confirm) {
        if (key >= VIDAA_UP && key <= VIDAA_RIGHT) m->focus ^= 1;
        if (key != VIDAA_OK && key != VIDAA_BACK) return;
        bool confirmed = key == VIDAA_OK && m->focus;
        m->rest_confirm = false;
        focus_home_action(m, HOME_REST);
        if (confirmed) {
            home_probe_stop(m);
            if (remote_closing()) {
                page(m, RETRYING, WAIT_DECODER);
                m->rest_from_home = true;
            } else if (search_begin(m->settings.pair.ip)) {
                page(m, VERIFYING, HINT);
                m->rest_from_home = true;
            } else {
                set_console_state(m, CONSOLE_OFFLINE, vidaa_time());
                m->notice = NETWORK;
            }
        }
        return;
    }
    HomeAction actions[HOME_ACTION_COUNT];
    int count = vidaa_home_actions(m, actions);
    if (m->focus < 0 || m->focus >= count) m->focus = 0;
    if (actions[m->focus] == HOME_PLAY && (key == VIDAA_LEFT || key == VIDAA_RIGHT)) {
        size_t rows[VIDAA_MAX_CONSOLES];
        int n = vidaa_choices(m, PICK_PROFILE, rows);
        for (int i = 0; n > 1 && i < n; ++i) {
            if (rows[i] != m->active_console) continue;
            if (m->address_pending && !save_settings(m)) {
                m->notice = NO_STORE;
                return;
            }
            size_t next = rows[(i + (key == VIDAA_RIGHT ? 1 : n-1)) % n];
            if (strcmp(m->settings.pair.ip, m->consoles[next].pair.ip)) {
                home_probe_stop(m);
                m->console_state = CONSOLE_UNKNOWN;
                m->console_stale = true;
            }
            select_profile(m, next);
            m->notice = save_settings(m) ? HINT : NO_STORE;
            m->redraw = true;
            break;
        }
        return;
    }
    if (key == VIDAA_UP || key == VIDAA_LEFT) m->focus = (m->focus + count - 1) % count;
    if (key == VIDAA_DOWN || key == VIDAA_RIGHT) m->focus = (m->focus + 1) % count;
    if (key != VIDAA_OK) return;
    HomeAction action = actions[m->focus];
    switch (action) {
        case HOME_PLAY:
            home_probe_stop(m);
            if (remote_closing()) page(m, RETRYING, WAIT_DECODER);
            else begin_connection(m);
            break;
        case HOME_REST:
            home_probe_stop(m);
            m->rest_confirm = true;
            m->focus = 0;
            break;
        case HOME_ADD_PROFILE:
            start_add(m, m->active_console, false);
            break;
        case HOME_CHECK:
            home_probe_stop(m);
            search_set_ps4(m->pair_ps4);
            if (search_begin(m->settings.pair.ip)) {
                m->profile_origin = m->page;
                page(m, VERIFYING, HINT);
                m->check_only = true;
            } else {
                set_console_state(m, CONSOLE_OFFLINE, vidaa_time());
                m->notice = NETWORK;
            }
            break;
        case HOME_SWITCH_CONSOLE:
        case HOME_SWITCH_PROFILE:
            m->profile_origin = m->page;
            open_picker(m, action == HOME_SWITCH_CONSOLE ? PICK_CONSOLE : PICK_PROFILE, false);
            break;
        case HOME_SETTINGS:
            page(m, SETTINGS, HINT);
            break;
        case HOME_PROFILES:
        case HOME_CONSOLES:
            /* A temporary pairing may be the only copy when storage failed. */
            if (m->active_console >= m->console_count && m->console_count < VIDAA_MAX_CONSOLES) {
                m->device = m->active_console = m->console_count++;
                m->consoles[m->device] = (SavedConsoleInfo){.pair = m->settings.pair, .ps4 = m->pair_ps4};
            }
            enter(m, action == HOME_PROFILES ? PROFILES : CONSOLES);
            focus_current(m);
            break;
        case HOME_FIND:
            memset(&m->target, 0, sizeof m->target);
            m->searched = 0;
            search_set_dual(true);
            if (search_begin(NULL)) page(m, SCANNING, HINT);
            else {
                search_set_ps4(m->pair_ps4);
                m->notice = NETWORK;
            }
            break;
        case HOME_MANUAL_IP:
            memset(&m->target, 0, sizeof m->target);
            page(m, ADDRESS, HINT);
            break;
        case HOME_LANGUAGE:
            m->settings.english = !m->settings.english;
            m->notice = save_settings(m) ? HINT : NO_STORE;
            break;
        case HOME_SIGN_OUT:
            page(m, SIGN_OUT, HINT);
            break;
        case HOME_QUALITY:
            open_quality(m);
            break;
        case HOME_DIAGNOSTICS:
            page(m, DIAGNOSTICS, HINT);
            diagnostic_report(m);
            break;
        case HOME_ACTION_COUNT: break;
    }
}

static void retry(Model *m) {
    ++m->retries;
    page(m, RETRYING, remote_closing() ? WAIT_DECODER : HINT);
    if (m->storage_error && m->notice == HINT) m->notice = NO_STORE;
}

static void restart_stream(Model *m) {
    remote_stop();
    m->video = remote_video_status();
    m->stream_menu = false;
    m->stream_focus = 0;
    m->restarting = true;
    m->retries = 0;
    retry(m);
}

static void close_quality(Model *m, bool save) {
    bool restart = save && vidaa_needs_restart(m);
    bool delay = m->settings.quality.smoothing != m->draft_quality.smoothing;
    bool route_changed = save && m->route != m->draft_route;
    bool saved = true;
    if (save && (!m->stream_menu || restart || delay || route_changed || m->settings_pending || m->dirty)) {
        VideoQuality quality = m->draft_quality;
        if (m->pair_ps4) quality.codec = m->settings.quality.codec;
        m->settings.quality = quality;
        saved = save_settings(m);
        if (route_changed) {
            m->route = m->draft_route;
            remote_set_route(m->route);
            if (!vidaa_save_route(m->route)) saved = false;
        }
    }
    if (restart) restart_stream(m);
    else if (m->stream_menu) {
        if (save && delay) remote_set_delay(quality_delay_command(m->settings.quality));
        page(m, PLAYING, saved ? HINT : NO_STORE);
    } else {
        if (save) m->video = (VideoStatus){0};
        if (m->settings.paired) m->console_stale = true;
        page(m, HOME, saved ? HINT : NO_STORE);
        focus_home_action(m, HOME_QUALITY);
    }
}

static void quality_key(Model *m, VidaaKey key) {
    if (key == VIDAA_UP || key == VIDAA_DOWN) {
        int step = key == VIDAA_UP ? 7 : 1;
        do m->focus = (m->focus + step) % 8;
        while (m->pair_ps4 && m->focus == 4);
    }
    if (m->focus == 7 && key == VIDAA_OK) {
        close_quality(m, true);
    } else if (key == VIDAA_LEFT || key == VIDAA_RIGHT || key == VIDAA_OK) {
        VideoQuality *q = &m->draft_quality;
        int step = key == VIDAA_LEFT ? -1 : 1;
        switch (m->focus) {
            case 0: q->resolution = (q->resolution + 4 + step) % 4; break;
            case 1: q->fps ^= 1; break;
            case 2: q->bitrate = quality_step_bitrate(q->bitrate, step); break;
            case 3: q->smoothing = quality_step_delay(q->smoothing, step); break;
            case 4:
                if (!m->pair_ps4) q->codec = (q->codec + STREAM_CODEC_COUNT + step) % STREAM_CODEC_COUNT;
                break;
            case 5: m->draft_route = (RouteMode)(((int)m->draft_route + 3 + step) % 3); break;
            case 6: {
                unsigned p = m->preset;
                quality_set_preset(q, step > 0 ? (p == 3 ? 1 : p+1) : (p <= 1 ? 3 : p-1));
                break;
            }
        }
        m->preset = quality_preset(*q);
    }
}

static void stream_key(Model *m, VidaaKey key) {
    if (!m->stream_menu && key != VIDAA_BACK) return;
    m->redraw = true;
    m->notice = HINT;
    if (m->rest_confirm) {
        if (key >= VIDAA_UP && key <= VIDAA_RIGHT) m->focus ^= 1;
        if (key != VIDAA_OK && key != VIDAA_BACK) return;
        m->rest_confirm = false;
        if (key == VIDAA_OK && m->focus) {
            if (remote_rest()) {
                page(m, RESTING, REST_SENT);
                m->stream_menu = true;
            } else {
                m->notice = REST_FAILED;
                diagnostic_event(m, PLAYING, REST_FAILED);
            }
        }
        m->focus = 0;
    } else if (key == VIDAA_BACK) {
        m->second_preview = m->second_choice;
        m->second_busy = false;
        m->stream_menu = !m->stream_menu;
        m->stream_focus = 0;
    } else if (key == VIDAA_UP || key == VIDAA_DOWN) {
        size_t rows[VIDAA_MAX_CONSOLES+1];
        int step = key == VIDAA_UP ? MENU_COUNT-1 : 1;
        m->stream_focus = (m->stream_focus + step) % MENU_COUNT;
        if ((m->stream_focus == MENU_SECOND || m->stream_focus == MENU_SWITCH) &&
            vidaa_second_choices(m, rows) < 2)
            m->stream_focus = (m->stream_focus + step) % MENU_COUNT;
        m->second_preview = m->second_choice;
        m->second_busy = false;
    } else if (key == VIDAA_LEFT || key == VIDAA_RIGHT || key == VIDAA_OK) {
        if (m->stream_focus == MENU_SECOND) {
            size_t rows[VIDAA_MAX_CONSOLES+1];
            int count = vidaa_second_choices(m, rows);
            int i = m->second_preview;
            if (count < 2 || i < 0 || i >= count) return;
            m->second_busy = false;
            if (key != VIDAA_OK) m->second_preview = (i+(key == VIDAA_LEFT ? count-1 : 1))%count;
            else if (remote_select_second(i ? m->consoles[rows[i]].pair.account : NULL))
                m->second_choice = i;
            else m->second_busy = true;
            return;
        }
        if (m->stream_focus == MENU_DELAY || m->stream_focus == MENU_STATS ||
            m->stream_focus == MENU_RUMBLE || m->stream_focus == MENU_TOUCH) {
            Profile *p = &m->settings;
            remember_live_settings(m);
            if (m->stream_focus == MENU_DELAY) {
                p->quality.smoothing = quality_step_delay(p->quality.smoothing, key == VIDAA_LEFT ? -1 : 1);
                remote_set_delay(quality_delay_command(p->quality));
            } else if (m->stream_focus == MENU_STATS) {
                p->stats_corner = (p->stats_corner + (key == VIDAA_LEFT ? STATS_COUNT-1 : 1)) % STATS_COUNT;
            } else if (m->stream_focus == MENU_RUMBLE) p->rumble_off = !p->rumble_off;
            else p->touch_off = !p->touch_off;
            defer_live_settings(m);
            return;
        }
        if (key != VIDAA_OK) return;
        switch (m->stream_focus) {
            case MENU_RESUME: m->stream_menu = false; break;
            case MENU_QUALITY: open_quality(m); break;
            case MENU_RESTART: restart_stream(m); break;
            case MENU_DISCONNECT: finish(m, HINT); break;
            case MENU_SWITCH: {
                size_t rows[VIDAA_MAX_CONSOLES+1];
                if (vidaa_second_choices(m, rows) < 2) break;
                finish(m, HINT);
                open_picker(m, PICK_PROFILE, false);
                m->play_after_pick = m->page == PICK_PROFILE;
                break;
            }
            case MENU_REST: m->rest_confirm = true; m->focus = 0; break;
        }
    }
}

void vidaa_key(Model *m, VidaaKey key) {
    if (key == VIDAA_NONE) return;
    if (key == VIDAA_L1 || key == VIDAA_R1) {
        if (m->page != QUALITY && (m->page != PLAYING || !m->stream_menu || m->rest_confirm)) return;
        key = key == VIDAA_L1 ? VIDAA_LEFT : VIDAA_RIGHT;
    }
    if (key == VIDAA_HOME || (key == VIDAA_BACK && ((m->initial_picker && m->page == PICK_CONSOLE) || (m->page == HOME && !m->rest_confirm)))) {
        finish(m, HINT);
        m->quit = true;
        return;
    }
    if (m->page == EDIT_NAME) {
        name_key(m, key);
        return;
    }
    if (m->page == PICK_CONSOLE || directory_page(m->page)) {
        directory_key(m, key);
        return;
    }
    if (m->page == PLAYING) {
        stream_key(m, key);
        return;
    }
    if (m->page == SWITCH_PLAYER) {
        if (key == VIDAA_BACK) page(m, HOME, HINT);
        else if (key >= VIDAA_UP && key <= VIDAA_RIGHT) {
            m->focus ^= 1;
            m->redraw = true;
        } else if (key == VIDAA_OK) {
            /* Verify the host again. Never act on an address cached while
             * the user was reading the power warning. */
            m->player_switch = m->focus ? SWITCH_REST : SWITCH_HOME;
            m->rest_from_home = m->player_switch == SWITCH_REST;
            diagnostic_record(m, m->rest_from_home ? "switch via rest" : "switch via home");
            begin_connection(m);
        }
        return;
    }
    if (key == VIDAA_BACK || (key == VIDAA_OK && !m->focus && (m->page == FORGET || m->page == SIGN_OUT))) {
        if (m->page == SETTINGS) {
            return_to_menu(m, HOME, HOME_SETTINGS);
        } else if (m->page == ADD_CONSOLE) {
            return_to_menu(m, SETTINGS, HOME_CONSOLES);
            enter(m, CONSOLES);
            DirectoryRow rows[DIRECTORY_MAX];
            m->focus = directory_rows(m, CONSOLES, rows)-1;
        } else if (m->identify && m->page == NICKNAME) {
            end_lookup(m, HINT);
        } else if (m->page == PIN && m->reuse) {
            if (m->profile_origin == PROFILE_DETAIL || m->profile_origin == LINK_TARGET)
                cancel_add(m);
            else {
                m->reuse = false;
                page(m, REUSE_PROFILE, HINT);
                focus_current(m);
            }
        } else if (m->page == NICKNAME && m->offered) {
            page(m, REUSE_PROFILE, HINT);
            DirectoryRow rows[DIRECTORY_MAX];
            m->focus = directory_rows(m, REUSE_PROFILE, rows)-1;
        } else if (m->page == SCANNING || (m->page == NICKNAME && m->profile_origin == SCANNING)) {
            search_end();
            return_to_menu(m, m->settings.paired ? ADD_CONSOLE : HOME, HOME_FIND);
        } else if (m->page == ADDRESS) {
            return_to_menu(m, m->settings.paired ? ADD_CONSOLE : HOME, HOME_MANUAL_IP);
        } else if (m->page == CHANGE_IP) {
            search_set_ps4(m->pair_ps4);
            go_back(m);
        } else if (m->page == VERIFYING && m->changing_ip) {
            search_end();
            m->changing_ip = false;
            edit_ip(m, CHANGE_IP, m->target.ip);
        } else if (m->page == FORGET) {
            go_back(m);
        } else if (m->page == SIGN_OUT) {
            return_to_menu(m, m->settings.paired ? SETTINGS : HOME, HOME_SIGN_OUT);
        } else if (m->page == QUALITY) {
            close_quality(m, false);
        } else if (m->page == LOG_ADDRESS) {
            page(m, DIAGNOSTICS, HINT);
            diagnostic_report(m);
        } else if (m->page == DIAGNOSTICS) {
            return_to_menu(m, m->settings.paired ? SETTINGS : HOME, HOME_DIAGNOSTICS);
        } else if (m->page == PIN) {
            page(m, m->account_method == ACCOUNT ? ACCOUNT : NICKNAME, HINT);
            if (m->account_method == SONY_QR) m->focus = 42;
        } else if (m->page == ACCOUNT || m->page == PHONE_QR || m->page == SONY_QR ||
                   m->page == SONY_CODE || m->page == RESOLVING) {
            int f = m->page == ACCOUNT ? 43 : m->page == PHONE_QR ? 41 :
                    m->page == RESOLVING && !m->sony ? 40 : 42;
            page(m, NICKNAME, HINT);
            m->focus = f;
        } else if (m->page == LOGIN && m->login_seat > 0) {
            remote_seat_cancel(m->login_seat);
            m->login_seat = 0;
            page(m, PLAYING, HINT);
        } else if (m->adding_profile && (m->page == NICKNAME || m->page == VERIFYING || m->page == RELOCATING)) {
            cancel_add(m);
        } else if (m->page == NICKNAME) {
            edit_ip(m, ADDRESS, m->target.ip);
        } else finish(m, m->page == RESTING && (!m->rest_from_home || m->rest_sent) ? REST_SENT : HINT);
        return;
    }
    m->redraw = true;
    if (vidaa_home_menu(m->page)) home(m, key);
    else if (m->page == DIAGNOSTICS) {
        if (key == VIDAA_0) {
            bool running = m->logging == LOG_ACTIVE || m->logging == LOG_CONNECTING;
            lanlog_stop();
            m->logging = LOG_OFF;
            if (!running) edit_ip(m, LOG_ADDRESS, m->settings.log_ip);
        } else if (key == VIDAA_OK || (key >= VIDAA_UP && key <= VIDAA_RIGHT)) {
            m->focus ^= 1;
            diagnostic_report(m);
        }
    }
    else if (m->page == QUALITY) quality_key(m, key);
    else if (m->page == FORGET || m->page == SIGN_OUT) {
        if (key != VIDAA_OK) {
            if (key >= VIDAA_UP && key <= VIDAA_RIGHT) m->focus ^= 1;
        } else if (remote_closing()) page(m, HOME, WAIT_DECODER);
        else if (m->page == FORGET) {
            Pair old = m->settings.pair;
            bool removed = forget_pair(m);
            page(m, HOME, removed ? CLEARED : CANNOT_SAVE);
            if (removed && !vidaa_same_console(&old, &m->settings.pair)) open_picker(m, PICK_CONSOLE, true);
        }
        else if (!remote_sign_out_all()) page(m, HOME, CANNOT_SAVE);
        else {
            m->has_psn = false;
            reload_profiles(m);
            page(m, HOME, SIGNED_OUT);
        }
    } else if (m->page == NICKNAME || m->page == SONY_CODE) text_input(m, key);
    else if (m->page == SONY_QR && !m->core_qr && key == VIDAA_OK) page(m, SONY_CODE, HINT);
    else if (vidaa_editing(m->page)) keyboard(m, key);
}

static void connect_failed(Model *m, Result result, bool setup) {
    remote_stop();
    m->video = remote_video_status();
    /* A just-ended session may keep PS5 busy. Retry boundedly for any
     * explicitly initiated Play/restart and allow Back to cancel. */
    if ((result == RP_IN_USE || (setup && result == OUTPUT_BUSY)) &&
        m->retries < RETRY_LIMIT) {
        m->restarting = true;
        retry(m);
        return;
    }
    Notice note = OFFLINE;
    switch (result) {
        case REQUEST_FAILED: note = CHECK_PAIR; break;
        case RP_IN_USE: note = BUSY_CONSOLE; break;
        case RP_REFUSED: note = REFUSED; break;
        case RP_VERSION: note = INCOMPATIBLE; break;
        case RP_TIMEOUT: case WAIT: note = TIMED_OUT; break;
        case OUTPUT_BUSY: note = WAIT_DECODER; break;
        case VIDEO_FAIL: note = setup ? NO_DECODER : NO_VIDEO; break;
        default: break;
    }
    if (m->settings.paired) {
        m->console_stale = true;
        if (!setup && result != VIDEO_FAIL && result != OUTPUT_BUSY)
            m->console_state = CONSOLE_CHECKING;
    }
    page(m, HOME, note);
}

static void connect_verified(Model *m) {
    diagnostic_record(m, "video setup");
    m->second_choice = m->second_preview = 0;
    m->second_busy = false;
    Result r = remote_connect(&m->settings.pair, vidaa_effective_quality(m));
    if (r == WAIT) {
        m->video = remote_video_status();
        page(m, CONNECTING, HINT);
    } else connect_failed(m, r, true);
}

static void wake_tick(Model *m, uint32_t elapsed) {
    const Pair *p = &m->settings.pair;
    if (elapsed >= POWER_WAIT_MS) {
        search_end();
        uint32_t now = vidaa_time();
        if (now - m->console_checked_at >= HOME_PROBE_MS)
            set_console_state(m, CONSOLE_OFFLINE, now);
        page(m, HOME, WAKE_TIMEOUT);
        return;
    }
    char reply[16];
    Result r = search_poll(reply);
    uint32_t now = vidaa_time();
    if (r == READY || r == STANDBY) {
        if (!search_matches(p->mac)) {
            search_end();
            set_console_state(m, CONSOLE_WRONG_HOST, now);
            page(m, HOME, WRONG_HOST);
            focus_home_action(m, HOME_SETTINGS);
            return;
        }
        if (r == READY) {
            search_end();
            set_console_state(m, CONSOLE_READY, now);
            connect_verified(m);
            return;
        }
        set_console_state(m, CONSOLE_STANDBY, now);
        if (now - m->last_wake >= 1000) {
            remote_wake(p);
            m->last_wake = now;
        }
    }
    /* A PS5 may go briefly silent while booting. Re-arm the bounded unicast
     * probes, retaining the original 25 s deadline and the verified address. */
    if (now - m->last_probe >= 2000) {
        if (!search_begin(p->ip)) {
            set_console_state(m, CONSOLE_OFFLINE, now);
            page(m, HOME, NETWORK);
        }
        m->last_probe = now;
    }
}

static void search_progress(Model *m) {
    unsigned sent = search_direct_count();
    if (sent && (!m->searched || sent / 32 != m->searched / 32)) m->redraw = true;
    m->searched = sent;
}

static const Pair *verification_target(const Model *m) {
    return m->adding_profile || m->changing_ip ? directory_device(m) : &m->settings.pair;
}

static void verification_failed(Model *m, Notice note, uint32_t now) {
    if (vidaa_same_console(verification_target(m), &m->settings.pair))
        set_console_state(m, m->saw_other ? CONSOLE_WRONG_HOST : CONSOLE_OFFLINE, now);
    if (m->adding_profile && m->profile_origin != HOME) {
        cancel_add(m);
        m->notice = note;
        return;
    }
    page(m, HOME, note);
    focus_home_action(m, HOME_SETTINGS);
}

static void relocate_tick(Model *m, uint32_t elapsed) {
    char reply[16];
    Result r = elapsed < 4800 ? search_poll(reply) : WAIT;
    search_progress(m);
    if (r == READY || r == STANDBY) {
        if (!search_matches(verification_target(m)->mac)) return;
        /* Treat an automatic reply as a candidate. Confirm identity again with
         * a directed query before persisting a change or using the saved keys. */
        m->relocated = true;
        if (search_begin(reply)) {
            bool rest_from_home = m->rest_from_home;
            bool check_only = m->check_only;
            page(m, VERIFYING, HINT);
            m->relocated = true;
            m->rest_from_home = rest_from_home;
            m->check_only = check_only;
        } else page(m, HOME, NETWORK);
    } else if (elapsed >= 4800 || r == IO_ERROR) {
        search_end();
        if (try_internet(m)) return;
        verification_failed(m, m->saw_other ? WRONG_HOST : r == IO_ERROR ? NETWORK : OFFLINE, vidaa_time());
    }
}

static void home_probe_tick(Model *m, uint32_t now) {
    if (!m->settings.paired || m->rest_confirm) {
        home_probe_stop(m);
        return;
    }
    if (!m->home_probing) {
        if (!remote_closing() &&
            (m->console_stale || m->console_state == CONSOLE_UNKNOWN ||
             now - m->console_checked_at >= HOME_REFRESH_MS))
            home_probe_start(m, false);
        return;
    }
    char reply[16];
    Result r = search_poll(reply);
    uint32_t elapsed = now - m->last_probe;
    if (r == WAIT && elapsed < HOME_PROBE_MS) return;
    home_probe_stop(m);
    if (r == READY || r == STANDBY) {
        if (!search_matches(m->settings.pair.mac)) {
            set_console_state(m, CONSOLE_WRONG_HOST, now);
            return;
        }
        if (!remember_address(m, reply)) m->notice = NO_STORE;
        set_console_state(m, r == READY ? CONSOLE_READY : CONSOLE_STANDBY, now);
        clear_stale_notice(m);
    } else {
        set_console_state(m, CONSOLE_OFFLINE, now);
    }
}

static void start_rest_confirm(Model *m) {
    remote_stop();
    if (!m->rest_from_home) m->video = remote_video_status();
    uint32_t now = vidaa_time();
    if (search_begin(m->settings.pair.ip)) {
        page(m, RESTING, REST_SENT);
        m->rest_sent = true;
        m->wait_seconds = power_seconds_left(0);
        m->rest_saw_ready = false;
        m->last_probe = now;
    } else {
        set_console_state(m, CONSOLE_UNKNOWN, now);
        page(m, HOME, REST_SENT);
    }
}

static void verify_tick(Model *m, uint32_t elapsed) {
    char reply[16];
    Result r = elapsed < HOME_PROBE_MS ? search_poll(reply) : WAIT;
    if (r == WAIT && elapsed < HOME_PROBE_MS) return;
    search_end();
    uint32_t now = vidaa_time();
    const Pair *p = verification_target(m);
    bool answered = r == READY || r == STANDBY;
    if (!answered || !search_matches(p->mac)) {
        m->saw_other |= answered;
        if (!m->changing_ip && !m->relocated && search_begin(NULL)) {
            bool rest_from_home = m->rest_from_home;
            bool check_only = m->check_only;
            m->searched = 0;
            page(m, RELOCATING, HINT);
            m->rest_from_home = rest_from_home;
            m->check_only = check_only;
        } else {
            if (try_internet(m)) return;
            verification_failed(m, m->saw_other ? WRONG_HOST : r == IO_ERROR ? NETWORK : OFFLINE, now);
        }
        return;
    }
    if (vidaa_same_console(p, &m->settings.pair)) {
        remember_address(m, reply);
        set_console_state(m, r == READY ? CONSOLE_READY : CONSOLE_STANDBY, now);
    } else if (strcmp(p->ip, reply)) {
        Pair moved = *p;
        strcpy(moved.ip, reply);
        if (!remote_update_console_address(&moved, m->consoles[m->device].ps4)) {
            page(m, HOME, CANNOT_SAVE);
            return;
        }
        for (size_t i = 0; i < m->console_count; ++i)
            if (vidaa_same_console(p, &m->consoles[i].pair)) strcpy(m->consoles[i].pair.ip, reply);
    }
    if (m->changing_ip) {
        page(m, HOME, m->storage_error ? NO_STORE : ADDRESS_UPDATED);
    } else if (m->adding_profile) {
        strcpy(m->target.ip, reply);
        if (m->reuse) reuse_player(m, m->person);
        else offer_players(m, r == READY ? FOUND : ASLEEP);
    } else if (m->check_only) {
        page(m, HOME, m->storage_error ? NO_STORE : HINT);
    } else if (m->rest_from_home && !(r == STANDBY && m->player_switch == SWITCH_REST)) {
        if (r == STANDBY) {
            page(m, HOME, REST_CONFIRMED);
            return;
        }
        Pair control = *p;
        if (m->player_switch == SWITCH_REST) {
            const Pair *old = previous_player(m);
            if (!old) {
                page(m, HOME, CHECK_PAIR);
                return;
            }
            control = *old;
            strcpy(control.ip, p->ip);
        }
        Result started = remote_rest_console(&control);
        if (started == WAIT) {
            page(m, RESTING, HINT);
            m->rest_from_home = true;
        } else {
            Notice note = started == RP_IN_USE ? BUSY_CONSOLE : started == OUTPUT_BUSY ? WAIT_DECODER : REST_FAILED;
            page(m, HOME, note);
        }
    } else if (r == READY) {
        if (m->player_switch == SWITCH_NONE && previous_player(m))
            page(m, SWITCH_PLAYER, HINT);
        else connect_verified(m);
        return;
    } else {
        /* Already asleep, including a console put to rest during the prompt. */
        m->rest_from_home = false;
        if (changing_player(m)) m->player_switch = SWITCH_WAKE;
        if (!remote_wake(p)) {
            page(m, HOME, NETWORK);
            focus_home_action(m, HOME_PLAY);
        } else if (!search_begin(p->ip)) {
            page(m, HOME, NETWORK);
        } else {
            page(m, WAKING, HINT);
            m->last_probe = m->last_wake = m->started;
        }
    }
}

static void update_overlay(Model *m, uint32_t now) {
    bool blocked = remote_display_blocked();
    unsigned low = 0;
    for (unsigned i = 0; i < VIDAA_MAX_PADS; ++i) {
        PadBattery b = m->batteries[i];
        batt_warn_t *st = &m->battery_warn[i];
        if (st->serial != b.serial || b.charging)
            *st = (batt_warn_t){.serial=b.serial};
        if (!b.serial || b.charging || b.percent < 0) continue;
        /* Don't consume a warning behind a menu or protected video. */
        if ((m->stream_menu || blocked) && b.percent <= BATT_LOW) continue;
        unsigned bit = 1u << i;
        if (batt_warn_check(st, b.percent, now)) {
            low |= bit;
            m->redraw = true; /* Critical can replace a visible low warning. */
        } else if ((m->low_battery & bit) && battery_low(b) && now - st->warned_at < BATT_SHOW_MS)
            low |= bit;
    }
    if (blocked != m->display_blocked || low != m->low_battery) m->redraw = true;
    m->display_blocked = blocked;
    m->low_battery = low;
}

void vidaa_tick(Model *m) {
    uint32_t now = vidaa_time();
    uint32_t elapsed = now - m->started;
    if (m->page == WAKING || (m->page == RESTING && m->rest_sent)) {
        unsigned left = power_seconds_left(elapsed);
        if (m->wait_seconds != left) {
            m->wait_seconds = left;
            m->redraw = true;
        }
    }
    if (m->settings_pending && now - m->settings_changed >= 800) flush_settings(m);
    if (m->page == HOME) home_probe_tick(m, now);
    else if (m->page == VERIFYING) verify_tick(m, elapsed);
    else if (m->page == RELOCATING) relocate_tick(m, elapsed);
    else if (m->page == WAKING) wake_tick(m, elapsed);
    else if (m->page == RETRYING) {
        /* main polls remote_cleanup. A delayed join must not consume retries,
         * start a second session or leave us with a stale verified address. */
        if (remote_closing()) {
            if (elapsed >= CLOSE_MS) page(m, HOME, WAIT_DECODER);
            return;
        }
        if (m->restarting && elapsed < RETRY_MS) {
            if (m->notice == WAIT_DECODER) {
                m->notice = m->storage_error ? NO_STORE : HINT;
                m->redraw = true;
            }
            return;
        }
        m->relocated = m->saw_other = false;
        begin_connection(m);
    } else if (m->page == PHONE_QR) {
        char name[17] = {0};
        PhoneResult r = elapsed < 180000 ? phone_poll(name) : PHONE_ERROR;
        if (r == PHONE_WAIT) return;
        if (r == PHONE_READY && lookup_valid(name)) {
            strcpy(m->nickname, name);
            page(m, NICKNAME, PHONE_RECEIVED);
            m->focus = 40;
        } else {
            page(m, NICKNAME, elapsed >= 180000 ? QR_EXPIRED : PHONE_FAILED);
            m->focus = 41;
        }
    } else if (m->page == SONY_QR || m->page == SONY_CODE) {
        if (m->page == SONY_QR && m->core_qr) {
            char url[768] = {0}, code[16] = {0};
            uint8_t acc[8] = {0};
            int st = remote_psn_qr_poll(url, code, acc);
            if (st == 2) { /* CORE_QR_AWAITING */
                if (*url && strcmp(m->qr_url, url)) {
                    snprintf(m->qr_url, sizeof m->qr_url, "%s", url);
                    snprintf(m->code, sizeof m->code, "%s", code);
                    m->redraw = true;
                }
            } else if (st == 4) { /* CORE_QR_SIGNED_IN */
                memcpy(m->target.account, acc, 8);
                m->account_method = SONY_QR;
                page(m, PIN, HINT);
                return;
            } else if (st == 5) { /* CORE_QR_FAILED */
                remote_psn_qr_cancel();
                m->has_psn = remote_has_psn_session();
                m->user_count = remote_user_count();
                m->core_qr = false;
                if (!psn_url(m->qr_url)) {
                    page(m, NICKNAME, SIGNIN_FAILED);
                    m->focus = 42;
                } else m->redraw = true;
                return;
            }
        }
        if (elapsed >= 300000) {
            page(m, NICKNAME, QR_EXPIRED);
            m->focus = 42;
        }
    } else if (m->page == RESOLVING) {
        LookupResult r = m->sony ? psn_poll(m->target.account) : lookup_poll(m->target.account);
        if (r == LOOKUP_WAIT && elapsed < 30000) return;
        if (m->identify) {
            if (r == LOOKUP_OK) {
                for (size_t i = 0; i < m->console_count; ++i) {
                    if (!same_account(&m->target, &m->consoles[i].pair)) continue;
                    m->person = i;
                    page(m, CONFIRM_ID, HINT);
                    return;
                }
            }
            page(m, NICKNAME, r == LOOKUP_OK ? UNKNOWN_ACCOUNT : r == LOOKUP_MISSING ? NO_NAME : LOOKUP_FAILED);
            m->focus = 40;
        } else if (r == LOOKUP_OK) {
            m->account_method = m->sony ? SONY_QR : NICKNAME;
            page(m, PIN, HINT);
        } else {
            page(m, NICKNAME, m->sony ? SIGNIN_FAILED : r == LOOKUP_MISSING ? NO_NAME : LOOKUP_FAILED);
            m->focus = m->sony || r != LOOKUP_MISSING ? 42 : 40;
        }
    } else if ((m->page == NICKNAME || m->page == REUSE_PROFILE || m->page == PIN) && m->checking) {
        char reply[16];
        Result r = search_poll(reply);
        if (r == WAIT && elapsed < 3200) return;
        search_end();
        m->checking = false;
        if (r == READY || r == STANDBY) {
            m->target_ps4 = search_last_ps4();
            m->redraw = true;
        }
        if (m->notice == HINT && m->page != PIN) {
            if (r == STANDBY) m->notice = ASLEEP;
            if (r == READY) m->notice = FOUND;
            m->redraw = true;
        }
    } else if (m->page == SCANNING) {
        char reply[16];
        Result r = search_poll(reply);
        search_progress(m);
        if (r == READY || r == STANDBY) {
            /* A saved host can move to another IP. Its reply must not replace a
             * new standby console, including the generation used for pairing. */
            bool known = m->settings.paired && search_matches(m->settings.pair.mac);
            for (size_t i = 0; !known && i < m->console_count; ++i)
                known = search_matches(m->consoles[i].pair.mac);
            if (known) r = WAIT;
            else {
                strcpy(m->target.ip, reply);
                m->target_ps4 = search_last_ps4();
            }
        }
        /* Keep a standby address, but prefer a ready console if one answers later. */
        if ((r == WAIT || r == STANDBY) && elapsed < 4800) return;
        search_end();
        if (*m->target.ip) {
            m->profile_origin = SCANNING;
            offer_players(m, r == READY ? FOUND : ASLEEP);
        } else {
            page(m, m->settings.paired ? ADD_CONSOLE : HOME, r == IO_ERROR ? NETWORK : NO_REPLY);
            focus_home_action(m, HOME_MANUAL_IP);
        }
    } else if (m->page == RESTING) {
        if (m->rest_sent) {
            if (elapsed >= POWER_WAIT_MS) {
                search_end();
                /* Keep the last observed state instead of flashing "checking". */
                set_console_state(m, m->rest_saw_ready ? CONSOLE_READY : CONSOLE_OFFLINE, now);
                page(m, HOME, REST_TIMEOUT);
                return;
            }
            char reply[16];
            Result r = search_poll(reply);
            if (r == STANDBY && search_matches(m->settings.pair.mac)) {
                search_end();
                set_console_state(m, CONSOLE_STANDBY, now);
                if (m->player_switch == SWITCH_REST) {
                    diagnostic_record(m, "switch rest ready");
                    m->player_switch = SWITCH_WAKE;
                    m->rest_from_home = m->rest_sent = false;
                    m->restarting = true;
                    retry(m);
                    return;
                }
                page(m, HOME, REST_CONFIRMED);
                return;
            }
            if (r == READY && search_matches(m->settings.pair.mac)) m->rest_saw_ready = true;
            if (now - m->last_probe >= 2000) {
                if (!search_begin(m->settings.pair.ip)) {
                    set_console_state(m, m->rest_saw_ready ? CONSOLE_READY : CONSOLE_OFFLINE, now);
                    page(m, HOME, REST_TIMEOUT);
                }
                m->last_probe = now;
            }
            return;
        }
        Result r = remote_poll(&m->target);
        if (m->rest_from_home) {
            if (r == LOGIN_PIN || r == BAD_LOGIN_PIN) {
                page(m, LOGIN, r == BAD_LOGIN_PIN ? TRY_PIN : HINT);
                m->rest_from_home = true;
            } else if (r == STANDBY) {
                start_rest_confirm(m);
            } else if (r != WAIT && r != LIVE) {
                remote_stop();
                m->console_stale = true;
                Notice note = r == RP_IN_USE ? BUSY_CONSOLE : r == RP_REFUSED ? REFUSED :
                              r == RP_TIMEOUT ? TIMED_OUT : REST_FAILED;
                page(m, HOME, note);
            } else if (elapsed >= 15000) {
                remote_stop();
                m->console_stale = true;
                page(m, HOME, TIMED_OUT);
            }
        } else if (r == STANDBY || r == DISCONNECTED || elapsed >= 3000) {
            start_rest_confirm(m);
        } else if (r != WAIT && r != LIVE) {
            finish(m, REST_SENT);
        }
    } else if (m->page == LINKING || m->page == CONNECTING || m->page == LOGIN || vidaa_streaming(m)) {
        if (m->page == PLAYING && !m->stream_menu) {
            bool rejected = false;
            unsigned pin_seat = remote_seat_passcode_needed(&rejected);
            if (pin_seat > 0) {
                m->login_seat = pin_seat;
                page(m, LOGIN, rejected ? TRY_PIN : HINT);
                return;
            }
        }
        Result r = remote_poll(&m->target);
        if (m->page == PLAYING || r == LIVE) update_overlay(m, now);
        if (r == WAIT && m->page == LOGIN && m->login_seat > 0) {
            if (elapsed >= 60000u) {
                remote_seat_cancel(m->login_seat);
                m->login_seat = 0;
                page(m, PLAYING, HINT);
            }
            return;
        }
        if (r == WAIT && (vidaa_streaming(m) || elapsed < (m->page == LOGIN ? 60000u : 30000u))) return;
        if (r == PAIRED) {
            remote_stop();
            if (m->adding_profile && !vidaa_same_console(&m->target, directory_device(m))) {
                page(m, HOME, WRONG_HOST);
                return;
            }
            /* Core has already persisted the new pairing. Do not overwrite
             * a known nickname with a placeholder on PIN-only registration. */
            bool known = false;
            for (size_t i = 0; i < m->console_count; ++i)
                if (same_account(&m->target, &m->consoles[i].pair)) known = true;
            bool named = m->account_method == NICKNAME && m->nickname[0];
            bool user_saved = (known && !named) || remote_save_home_user(m->target.account,
                                                    named ? m->nickname : "Local player");
            if (m->settings.paired && m->profile_origin != HOME && m->profile_origin != PICK_PROFILE &&
                (m->adding_profile || m->reuse)) {
                Pair added = m->target;
                reload_profiles(m);
                page(m, SETTINGS, HINT);
                enter(m, PROFILES);
                DirectoryRow rows[DIRECTORY_MAX];
                int n = directory_rows(m, PROFILES, rows);
                for (int i = 0; i < n; ++i) {
                    if (rows[i].kind != ROW_PLAYER ||
                        !same_account(&added, &m->consoles[rows[i].index].pair)) continue;
                    m->focus = i;
                    enter(m, PROFILE_DETAIL);
                    m->person = rows[i].index;
                    m->notice = user_saved && linked(m, &added, &added) ? LINKED : CANNOT_SAVE;
                    return;
                }
                page(m, HOME, CANNOT_SAVE);
                return;
            }
            m->settings.pair = m->target;
            m->address_pending = false;
            m->settings.paired = true;
            m->pair_ps4 = m->target_ps4;
            save_profile(m, &m->settings);
            reload_profiles(m);
            m->video = (VideoStatus){0};
            m->console_state = CONSOLE_READY;
            m->console_checked_at = now;
            page(m, HOME, m->storage_error ? LINK_TEMP : !user_saved ? CANNOT_SAVE : LINKED);
        } else if (r == LIVE) {
            m->restarting = false;
            if (changing_player(m)) {
                remote_wait_for_extra_input();
                if (m->player_switch == SWITCH_WAKE) diagnostic_record(m, "switched after wake");
                else diagnostic_record(m, remote_go_home() ? "PS5 home queued" : "PS5 home refused");
            }
            m->played_ps5 = !m->pair_ps4;
            memcpy(m->played_mac, m->settings.pair.mac, sizeof m->played_mac);
            memcpy(m->played_account, m->settings.pair.account, sizeof m->played_account);
            m->player_switch = SWITCH_NONE;
            page(m, PLAYING, HINT);
        } else if (r == LOGIN_PIN || r == BAD_LOGIN_PIN) {
            m->restarting = false;
            page(m, LOGIN, r == BAD_LOGIN_PIN ? TRY_PIN : HINT);
        } else if (m->page == LINKING) {
            remote_stop();
            if (r == PAIR_WRONG_HOST) page(m, HOME, WRONG_HOST);
            else if (r == PAIR_NOT_SAVED) page(m, HOME, CANNOT_SAVE);
            else page(m, PIN, FAILED);
        } else connect_failed(m, r, false);
    }
}
