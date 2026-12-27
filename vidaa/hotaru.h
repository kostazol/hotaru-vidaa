/* vidaa/hotaru.h - LAN-only model. Only the UI thread owns Model. */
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
} Profile;

typedef enum { HOME, SCANNING, ADDRESS, ACCOUNT, PIN, LINKING, CONNECTING, PLAYING, LOGIN, VERIFYING,
               NICKNAME, PHONE_QR, SONY_QR, SONY_CODE, RESOLVING, DIAGNOSTICS, LOG_ADDRESS, QUALITY, FORGET } Page;
static inline bool vidaa_ip_field(Page page) {
    return page == ADDRESS || page == LOG_ADDRESS;
}
static inline bool vidaa_editing(Page page) {
    return vidaa_ip_field(page) || page == ACCOUNT || page == PIN || page == LOGIN ||
           page == NICKNAME || page == SONY_CODE;
}

static inline char vidaa_letter(int index, bool uppercase) {
    const char *letters = uppercase ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_" : "abcdefghijklmnopqrstuvwxyz0123456789-_";
    return index >= 0 && index < 38 ? letters[index] : 0;
}

typedef enum { HINT, NO_REPLY, ASLEEP, NETWORK, INVALID, FAILED, LINKED, OFFLINE, NO_VIDEO, NO_STORE,
               NO_DECODER, TRY_PIN, LINK_TEMP, CLEARED, FOUND, CANNOT_SAVE, AWAKE, WRONG_HOST, CHECK_PAIR, WOKE,
               BAD_NAME, NO_NAME, LOOKUP_FAILED, PHONE_FAILED, QR_EXPIRED, PHONE_RECEIVED, SIGNIN_FAILED, BAD_CODE } Notice;

typedef struct {
    Profile settings;
    Pair target;
    Page page;
    Notice notice;
    int focus;
    char digits[21];
    char nickname[17], qr_url[768], code[129];
    bool uppercase, sony;
    Page account_method;
    VideoStatus video;
    VideoQuality draft_quality;
    int storage_code;
    uint32_t boot, last_report;
    unsigned pad_grabbed, pad_failed;
    LanlogState logging;
    char events[5][32], report[512];
    uint32_t started;
    unsigned searched;
    bool redraw, quit, checking, waking, storage_error;
} Model;

bool vidaa_account(const char *decimal, uint8_t account[8]);
bool vidaa_load(Profile *profile);
int vidaa_storage_error(void);
void diagnostic_event(Model *m, Page next, Notice note);
void diagnostic_record(Model *m, const char *event);
void diagnostic_tick(Model *m);
void diagnostic_report(Model *m);
bool vidaa_save(const Profile *profile);
void vidaa_key(Model *model, VidaaKey key);
void vidaa_tick(Model *model);
void vidaa_suspend(Model *model);
void vidaa_draw(const Model *model, uint32_t *pixels, int width, int height);
