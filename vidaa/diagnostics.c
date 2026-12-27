/* Session-only, allowlisted diagnostics. Do not copy console replies, input,
 * OAuth parameters, paths, libchiaki messages or device identifiers here. */
#include "hotaru.h"
#include "version.h"
#include <stdio.h>
#include <string.h>

void diagnostic_event(Model *m, Page next, Notice note) {
    const char *event = NULL;
    if (m->page == DIAGNOSTICS || next == DIAGNOSTICS || m->page == LOG_ADDRESS) return;
    switch (note) {
        case NO_REPLY: event = "no reply"; break;
        case ASLEEP: event = "rest mode"; break;
        case NETWORK: event = "network error"; break;
        case FAILED: event = "pair failed"; break;
        case LINKED: event = "paired and saved"; break;
        case LINK_TEMP: event = "pair save failed"; break;
        case NO_STORE: case CANNOT_SAVE: event = "store failed"; break;
        case CLEARED: event = "pair removed"; break;
        case OFFLINE: event = m->page == VERIFYING ? "unreachable" : "disconnected"; break;
        case NO_VIDEO: event = "video stopped"; break;
        case NO_DECODER: event = "video init failed"; break;
        case CHECK_PAIR: event = "request failed"; break;
        case WRONG_HOST: event = "console mismatch"; break;
        case LOOKUP_FAILED: event = "lookup unavailable"; break;
        case NO_NAME: event = "no match"; break;
        case SIGNIN_FAILED: event = "sign-in failed"; break;
        case PHONE_FAILED: event = "phone unavailable"; break;
        case QR_EXPIRED: event = "QR expired"; break;
        case WOKE: event = "wake sent"; break;
        case FOUND: event = "found"; break;
        default: break;
    }
    if (!event) switch (next) {
        case SCANNING: event = "discover"; break;
        case VERIFYING: event = "check console"; break;
        case LINKING: event = "pair"; break;
        case CONNECTING: event = "connect"; break;
        case PLAYING: event = "connected"; break;
        case LOGIN: event = "login required"; break;
        case HOME: if (m->page == PLAYING) event = "user exit"; break;
        default: break;
    }
    if (event) diagnostic_record(m, event);
}

static void snapshot(Model *m);

void diagnostic_record(Model *m, const char *event) {
    memmove(m->events, m->events + 1, sizeof m->events - sizeof m->events[0]);
    snprintf(m->events[4], sizeof m->events[4], "%us  %.19s", (vidaa_time()-m->boot)/1000, event);
    if (m->logging == LOG_ACTIVE) snapshot(m);
}

static bool issue_link(char *out, size_t capacity, const char *report) {
    const char prefix[] = "https://github.com/kostazol/hotaru-vidaa/issues/new?title=VIDAA+"
                          VIDAA_RELEASE "+report&body=";
    const char hex[] = "0123456789ABCDEF";
    size_t n = sizeof prefix - 1;
    if (capacity <= n) return false;
    memcpy(out, prefix, n);
    while (*report) {
        unsigned char c = (unsigned char)*report++;
        if (n + 3 >= capacity) return false;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || strchr("-._~", c)) out[n++] = (char)c;
        else if (c == ' ') out[n++] = '+';
        else {
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        }
    }
    out[n] = 0;
    return true;
}

static int format_report(Model *m) {
    const VideoStatus *v = &m->video;
    static const char *const requests[] = {"H264", "H265", "HDR"};
    char mode[64] = "idle";
    if (v->attempted) snprintf(mode, sizeof mode, "%s %up%u %uM %ums",
        v->software ? "CPU" : "MI", v->height, v->fps, v->mbps, v->delay);
    /* Only locally produced stage names, status codes and counts enter the QR. */
    int count = snprintf(m->report, sizeof m->report,
        VIDAA_VERSION "  VIDAA\nStore %d  Paired %u  %s\nMI %s  %s\n"
        "V %u  Err %u  PCM %u  Quit %d\n"
        "RX %u L %u R %u Q %u/%u\nG %u P %u S %u Re %u Grab %u/%u\n"
        "C %s/%s KB %u F %u I %u\n%s\n%s\n%s\n%s\n%s",
        m->storage_code, (unsigned)m->settings.paired, mode,
        *v->hardware ? v->hardware : v->attempted ? "OK" : "-", v->failure,
        v->samples, v->errors, v->audio, v->quit,
        v->received, v->lost, v->repaired, v->queue_drops, v->queue_peak,
        v->gap_ms, v->push_ms, v->shown, v->paced_restarts, m->pad_grabbed, m->pad_failed,
        requests[v->codec < STREAM_CODEC_COUNT ? v->codec : STREAM_AVC], video_stream_name(v->stream),
        v->kib, v->fec_failures, v->idr_pending,
        m->events[0], m->events[1], m->events[2], m->events[3], m->events[4]);
    if (count < 0 || (size_t)count >= sizeof m->report) {
        m->report[0] = 0;
        return 0;
    }
    return count;
}

static void snapshot(Model *m) {
    m->last_report = vidaa_time();
    if (m->page == PLAYING || m->page == CONNECTING) m->video = remote_video_status();
    if (format_report(m)) lanlog_send(m->report, m->last_report);
}

void diagnostic_tick(Model *m) {
    uint32_t now = vidaa_time();
    lanlog_tick(now);
    if (m->logging != lanlog_state()) {
        m->logging = lanlog_state();
        if (m->logging == LOG_ACTIVE) diagnostic_record(m, "enabled");
        if (m->page == DIAGNOSTICS) diagnostic_report(m);
        m->redraw = true;
    }
    if (m->logging == LOG_ACTIVE && (m->page == PLAYING || m->page == CONNECTING) &&
        now - m->last_report >= 6000) {
        m->video = remote_video_status();
        snapshot(m);
    }
}

void diagnostic_report(Model *m) {
    int count = format_report(m);
    if (!count) { m->qr_url[0] = 0; return; }
    if (!m->focus) memcpy(m->qr_url, m->report, (size_t)count + 1);
    else if (!issue_link(m->qr_url, sizeof m->qr_url, m->report)) m->qr_url[0] = 0;
}
