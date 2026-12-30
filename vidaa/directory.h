/* Shared row model for TV focus, drawing and activation. Indices always refer
 * to the saved pairings, including when a filtered list is on screen. */
#pragma once
#include "hotaru.h"

typedef enum {
    ROW_PLAYER, ROW_DEVICE, ROW_ADD_PLAYER, ROW_ADD_DEVICE, ROW_NEW_PLAYER,
    ROW_RENAME, ROW_LINK, ROW_ADDRESS, ROW_REMOVE, ROW_ACCEPT, ROW_CANCEL
} RowKind;
typedef struct { RowKind kind; size_t index; } DirectoryRow;
enum { DIRECTORY_MAX = VIDAA_MAX_CONSOLES + 4, PANEL_ID = 1, PANEL_LOOKUP, PANEL_DEVICES };

static inline bool directory_page(Page p) {
    return p == PICK_PROFILE || (p >= PROFILES && p <= CONFIRM_ID);
}

static inline bool same_account(const Pair *a, const Pair *b) {
    return !memcmp(a->account, b->account, sizeof a->account);
}

static inline uint64_t account_number(const Pair *p) {
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | p->account[i];
    return n;
}

static inline bool linked(const Model *m, const Pair *player, const Pair *device) {
    for (size_t i = 0; i < m->console_count; ++i) {
        const Pair *p = &m->consoles[i].pair;
        if (same_account(p, player) && vidaa_same_console(p, device)) return true;
    }
    return false;
}

/* A new console has no saved index until its first PIN succeeds. */
static inline const Pair *directory_device(const Model *m) {
    return m->device < m->console_count ? &m->consoles[m->device].pair : &m->settings.pair;
}

static inline int directory_rows(const Model *m, Page page, DirectoryRow rows[DIRECTORY_MAX]) {
    int n = 0;
    bool room = m->console_count < VIDAA_MAX_CONSOLES;
    if (page == CONFIRM_ID) {
        rows[n++] = (DirectoryRow){ROW_ACCEPT, m->person};
        rows[n++] = (DirectoryRow){ROW_CANCEL, 0};
    } else if (page == PROFILE_DETAIL || page == CONSOLES || page == LINK_TARGET || page == ADD_TARGET) {
        bool link = page == LINK_TARGET || page == PROFILE_DETAIL;
        if (link && m->person >= m->console_count) return 0;
        if (page == PROFILE_DETAIL) rows[n++] = (DirectoryRow){ROW_RENAME, m->person};
        size_t devices[VIDAA_MAX_CONSOLES];
        int count = vidaa_choices(m, PICK_CONSOLE, devices);
        for (int j = 0; j < count; ++j) {
            size_t i = devices[j];
            if (link && (!room || linked(m, &m->consoles[m->person].pair, &m->consoles[i].pair))) continue;
            if (page == PROFILE_DETAIL) {
                /* A single eligible target goes directly to verification. */
                if (n == 2) { rows[1].index = VIDAA_MAX_CONSOLES; break; }
                rows[n++] = (DirectoryRow){ROW_LINK, i};
            } else rows[n++] = (DirectoryRow){ROW_DEVICE, i};
        }
        if (room && page == CONSOLES) rows[n++] = (DirectoryRow){ROW_ADD_DEVICE, 0};
    } else {
        bool global = page == PROFILES || page == REUSE_PROFILE;
        if (page == CONSOLE_DETAIL) rows[n++] = (DirectoryRow){ROW_RENAME, m->device};
        for (size_t i = 0; i < m->console_count; ++i) {
            const Pair *p = &m->consoles[i].pair;
            if (global) {
                int j = 0;
                while (j < n && !same_account(p, &m->consoles[rows[j].index].pair)) ++j;
                if (j < n) continue;
                if (page == REUSE_PROFILE && m->adding_profile && linked(m, p, directory_device(m))) continue;
            } else if (!vidaa_same_console(p, directory_device(m))) continue;
            rows[n++] = (DirectoryRow){ROW_PLAYER, i};
        }
        if (room && page != UNLINK_PROFILE)
            rows[n++] = (DirectoryRow){page == REUSE_PROFILE ? ROW_NEW_PLAYER : ROW_ADD_PLAYER, 0};
        if (page == CONSOLE_DETAIL) {
            rows[n++] = (DirectoryRow){ROW_ADDRESS, m->device};
            rows[n++] = (DirectoryRow){ROW_REMOVE, m->device};
        }
    }
    return n;
}
