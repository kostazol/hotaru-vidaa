/* vidaa/model.c - remote-first, single-console LAN workflow. */
#include "hotaru.h"
#include "lookup.h"
#include "phone.h"
#include "psn.h"
#include <string.h>
#include <stdlib.h>

static void page(Model *m, Page next, Notice note) {
    diagnostic_event(m, next, note);
    if (m->page == PHONE_QR) phone_close();
    if (m->page == RESOLVING) {
        if (m->sony) psn_cancel();
        else lookup_cancel();
    }
    memset(m->qr_url, 0, sizeof m->qr_url);
    memset(m->code, 0, sizeof m->code);
    m->uppercase = false;
    if (next == HOME || next == ADDRESS || next == SCANNING) {
        memset(m->nickname, 0, sizeof m->nickname);
        m->account_method = NICKNAME;
    }
    if (m->checking) {
        search_end();
        m->checking = false;
    }
    m->page = next;
    m->notice = note;
    m->started = vidaa_time();
    memset(m->digits, 0, sizeof m->digits);
    m->focus = 0;
    m->redraw = true;
}

static void cancel(Model *m) {
    search_end();
    remote_stop();
    if (m->page == PLAYING || m->page == CONNECTING) m->video = remote_video_status();
    memset(&m->target, 0, sizeof m->target);
    page(m, HOME, HINT);
}

static bool save_profile(Model *m, const Profile *profile);

static void submit(Model *m) {
    const char *s = m->digits;
    size_t n = strlen(s);
    m->notice = INVALID;
    if (m->page == LOG_ADDRESS && vidaa_private(s)) {
        if (strcmp(m->settings.log_ip, s)) {
            strcpy(m->settings.log_ip, s);
            if (!m->storage_error) save_profile(m, &m->settings);
        }
        lanlog_begin(s, vidaa_time());
        m->logging = lanlog_state();
        page(m, DIAGNOSTICS, HINT);
        diagnostic_report(m);
    } else if (m->page == ADDRESS && vidaa_private(s)) {
        diagnostic_record(m, "manual address");
        memset(&m->target, 0, sizeof m->target);
        strcpy(m->target.ip, s);
        page(m, NICKNAME, HINT);
        /* An address can still pair if discovery replies are filtered by the LAN. */
        m->checking = search_begin(m->target.ip);
    } else if (m->page == ACCOUNT && vidaa_account(s, m->target.account)) {
        m->account_method = ACCOUNT;
        page(m, PIN, HINT);
    } else if (m->page == PIN && n == 8) {
        if (remote_link(&m->target, (uint32_t)strtoul(s, NULL, 10))) page(m, LINKING, HINT);
        else page(m, PIN, FAILED);
    } else if (m->page == LOGIN && n == 4) {
        remote_login(s);
        page(m, CONNECTING, HINT);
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
    if (key >= VIDAA_0 && key <= VIDAA_9) {
        if (m->page == LOG_ADDRESS && m->focus == 12 &&
            !strcmp(m->digits, m->settings.log_ip)) m->digits[0] = 0;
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
            if (key == VIDAA_LEFT) m->focus = nickname ? 43 : 39;
        } else {
            if (key == VIDAA_DOWN) m->focus = f >= 32 ? 40 : f+8;
            if (key == VIDAA_UP) m->focus = f < 8 ? 40 : f-8;
            if (key == VIDAA_LEFT) m->focus = f%8 ? f-1 : nickname ? 41+f/16 : f+7;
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
        if (!psn_url(m->qr_url)) {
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
            m->focus = 42;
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

void vidaa_suspend(Model *m) {
    if (m->page == PHONE_QR || m->page == SONY_QR || m->page == SONY_CODE || m->page == RESOLVING)
        page(m, NICKNAME, HINT);
}

static bool save_profile(Model *m, const Profile *profile) {
    bool saved = vidaa_save(profile);
    m->storage_error = !saved;
    m->storage_code = vidaa_storage_error();
    diagnostic_record(m, saved ? "storage saved" : "store failed");
    return saved;
}

static void home(Model *m, VidaaKey key) {
    bool paired = m->settings.paired;
    int count = paired ? 7 : 5;
    if (key == VIDAA_UP || key == VIDAA_LEFT) m->focus = (m->focus + count - 1) % count;
    if (key == VIDAA_DOWN || key == VIDAA_RIGHT) m->focus = (m->focus + 1) % count;
    if (key != VIDAA_OK) return;
    if (m->focus == count-1) {
        page(m, DIAGNOSTICS, HINT);
        diagnostic_report(m);
        return;
    }
    if (m->focus == count-2) {
        m->draft_quality = m->settings.quality;
        page(m, QUALITY, HINT);
        return;
    }
    if (paired && (m->focus == 0 || m->focus == 1)) {
        m->waking = m->focus == 1;
        if (search_begin(m->settings.pair.ip)) page(m, VERIFYING, HINT);
        else m->notice = NETWORK;
        return;
    }
    switch (m->focus) {
        case 0:
            memset(&m->target, 0, sizeof m->target);
            m->searched = 0;
            if (search_begin(NULL)) page(m, SCANNING, HINT);
            else m->notice = NETWORK;
            break;
        case 1:
        case 4:
            memset(&m->target, 0, sizeof m->target);
            page(m, ADDRESS, HINT);
            break;
        case 2:
            m->settings.english = !m->settings.english;
            m->notice = !m->storage_error && save_profile(m, &m->settings) ? HINT : NO_STORE;
            break;
        case 3: page(m, FORGET, HINT); break;
    }
}

void vidaa_key(Model *m, VidaaKey key) {
    if (key == VIDAA_NONE) return;
    if (key == VIDAA_HOME || (key == VIDAA_BACK && m->page == HOME)) {
        cancel(m);
        m->quit = true;
        return;
    }
    if (key == VIDAA_BACK) {
        if (m->page == QUALITY) {
            page(m, HOME, HINT);
            m->focus = m->settings.paired ? 5 : 3;
        } else if (m->page == LOG_ADDRESS) {
            page(m, DIAGNOSTICS, HINT);
            diagnostic_report(m);
        } else if (m->page == DIAGNOSTICS) {
            page(m, HOME, HINT);
            m->focus = m->settings.paired ? 6 : 4;
        } else if (m->page == PIN) {
            page(m, m->account_method == ACCOUNT ? ACCOUNT : NICKNAME, HINT);
            if (m->account_method == SONY_QR) m->focus = 42;
        } else if (m->page == ACCOUNT || m->page == PHONE_QR || m->page == SONY_QR ||
                   m->page == SONY_CODE || m->page == RESOLVING) {
            int f = m->page == ACCOUNT ? 43 : m->page == PHONE_QR ? 41 :
                    m->page == RESOLVING && !m->sony ? 40 : 42;
            page(m, NICKNAME, HINT);
            m->focus = f;
        } else if (m->page == NICKNAME) {
            page(m, ADDRESS, HINT);
            strcpy(m->digits, m->target.ip);
            m->focus = 12;
        } else cancel(m);
        return;
    }
    if (m->page == PLAYING) return;
    m->redraw = true;
    if (m->page == HOME) home(m, key);
    else if (m->page == DIAGNOSTICS) {
        if (key == VIDAA_0) {
            bool running = m->logging == LOG_ACTIVE || m->logging == LOG_CONNECTING;
            lanlog_stop();
            m->logging = LOG_OFF;
            if (!running) {
                page(m, LOG_ADDRESS, HINT);
                strcpy(m->digits, m->settings.log_ip);
                if (*m->digits) m->focus = 12;
            }
        } else if (key == VIDAA_OK || (key >= VIDAA_UP && key <= VIDAA_RIGHT)) {
            m->focus ^= 1;
            diagnostic_report(m);
        }
    }
    else if (m->page == QUALITY) {
        if (key == VIDAA_UP) m->focus = (m->focus + 5) % 6;
        if (key == VIDAA_DOWN) m->focus = (m->focus + 1) % 6;
        if (m->focus == 5 && key == VIDAA_OK) {
            m->settings.quality = m->draft_quality;
            m->video = (VideoStatus){0};
            bool saved = !m->storage_error && save_profile(m, &m->settings);
            page(m, HOME, saved ? HINT : NO_STORE);
            m->focus = m->settings.paired ? 5 : 3;
        } else if (m->focus < 5 && (key == VIDAA_LEFT || key == VIDAA_RIGHT || key == VIDAA_OK)) {
            VideoQuality *q = &m->draft_quality;
            int step = key == VIDAA_LEFT ? -1 : 1;
            switch (m->focus) {
                case 0: q->resolution = (q->resolution + 4 + step) % 4; break;
                case 1: q->fps ^= 1; break;
                case 2: q->bitrate = quality_step_bitrate(q->bitrate, step); break;
                case 3: q->smoothing = (q->smoothing + 3 + step) % 3; break;
                case 4: q->codec = (q->codec + STREAM_CODEC_COUNT + step) % STREAM_CODEC_COUNT; break;
            }
        }
    } else if (m->page == FORGET) {
        if (key != VIDAA_OK) {
            if (key >= VIDAA_UP && key <= VIDAA_RIGHT) m->focus ^= 1;
        } else if (!m->focus) cancel(m);
        else {
            Profile empty = m->settings;
            empty.paired = false;
            memset(&empty.pair, 0, sizeof empty.pair);
            bool removed = save_profile(m, &empty);
            if (removed) {
                m->settings = empty;
                m->video = (VideoStatus){0};
            }
            page(m, HOME, removed ? CLEARED : CANNOT_SAVE);
        }
    } else if (m->page == NICKNAME || m->page == SONY_CODE) text_input(m, key);
    else if (m->page == SONY_QR && key == VIDAA_OK) page(m, SONY_CODE, HINT);
    else if (vidaa_editing(m->page)) keyboard(m, key);
}

void vidaa_tick(Model *m) {
    uint32_t elapsed = vidaa_time() - m->started;
    if (m->page == VERIFYING) {
        char reply[16];
        Result r = search_poll(reply);
        if (r == WAIT && elapsed < 3200) return;
        search_end();
        const Pair *p = &m->settings.pair;
        if (r != READY && r != STANDBY) page(m, HOME, OFFLINE);
        else if (!search_matches(p->mac)) page(m, HOME, WRONG_HOST);
        else if (m->waking) {
            if (r == READY) page(m, HOME, AWAKE);
            else if (remote_wake(p)) page(m, HOME, WOKE);
            else {
                page(m, HOME, NETWORK);
                m->focus = 1;
            }
        } else if (r == STANDBY) {
            page(m, HOME, ASLEEP);
            m->focus = 1;
        } else {
            diagnostic_record(m, "video setup");
            Result connect = remote_connect(p, m->settings.quality);
            m->video = remote_video_status();
            if (connect == WAIT) page(m, CONNECTING, HINT);
            else page(m, HOME, connect == VIDEO_FAIL ? NO_DECODER : OFFLINE);
        }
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
        if (elapsed >= 300000) {
            page(m, NICKNAME, QR_EXPIRED);
            m->focus = 42;
        }
    } else if (m->page == RESOLVING) {
        LookupResult r = m->sony ? psn_poll(m->target.account) : lookup_poll(m->target.account);
        if (r == LOOKUP_WAIT && elapsed < 30000) return;
        if (r == LOOKUP_OK) {
            m->account_method = m->sony ? SONY_QR : NICKNAME;
            page(m, PIN, HINT);
        } else {
            page(m, NICKNAME, m->sony ? SIGNIN_FAILED : r == LOOKUP_MISSING ? NO_NAME : LOOKUP_FAILED);
            m->focus = m->sony || r != LOOKUP_MISSING ? 42 : 40;
        }
    } else if (m->page == NICKNAME && m->checking) {
        char reply[16];
        Result r = search_poll(reply);
        if (r == WAIT && elapsed < 3200) return;
        search_end();
        m->checking = false;
        if (m->notice == HINT) {
            if (r == STANDBY) m->notice = ASLEEP;
            if (r == READY) m->notice = FOUND;
            m->redraw = true;
        }
    } else if (m->page == SCANNING) {
        Result r = search_poll(m->target.ip);
        unsigned sent = search_direct_count();
        if (sent && (!m->searched || sent / 32 != m->searched / 32)) m->redraw = true;
        m->searched = sent;
        /* Keep a standby address, but prefer a ready console if one answers later. */
        if ((r == WAIT || r == STANDBY) && elapsed < 4800) return;
        search_end();
        if (r == READY) page(m, NICKNAME, FOUND);
        else if (*m->target.ip) page(m, NICKNAME, ASLEEP);
        else {
            page(m, HOME, r == IO_ERROR ? NETWORK : NO_REPLY);
            m->focus = 1;
        }
    } else if (m->page == LINKING || m->page == CONNECTING || m->page == LOGIN || m->page == PLAYING) {
        Result r = remote_poll(&m->target);
        if (r == WAIT && (m->page == PLAYING || elapsed < (m->page == LOGIN ? 60000u : 30000u))) return;
        if (r == PAIRED) {
            remote_stop();
            m->settings.pair = m->target;
            m->settings.paired = true;
            memset(&m->target, 0, sizeof m->target);
            save_profile(m, &m->settings);
            m->video = (VideoStatus){0};
            page(m, HOME, m->storage_error ? LINK_TEMP : LINKED);
        } else if (r == LIVE) page(m, PLAYING, HINT);
        else if (r == LOGIN_PIN || r == BAD_LOGIN_PIN) page(m, LOGIN, r == BAD_LOGIN_PIN ? TRY_PIN : HINT);
        else {
            remote_stop();
            if (m->page != LINKING) m->video = remote_video_status();
            if (m->page == LINKING) page(m, PIN, FAILED);
            else if (m->page == CONNECTING && r == REQUEST_FAILED) page(m, HOME, CHECK_PAIR);
            else page(m, HOME, r == VIDEO_FAIL ? NO_VIDEO : OFFLINE);
        }
    }
}
