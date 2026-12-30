/* Session-only, allowlisted diagnostics. Do not copy console replies, input,
 * OAuth parameters, paths, protocol messages or device identifiers here. */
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
        case ADDRESS_UPDATED: event = "address updated"; break;
        case WAKE_TIMEOUT: event = "wake timeout"; break;
        case BUSY_CONSOLE: event = "console busy"; break;
        case REFUSED: event = "refused"; break;
        case INCOMPATIBLE: event = "wrong version"; break;
        case TIMED_OUT: event = "timed out"; break;
        case REST_FAILED: event = "rest failed"; break;
        case REST_SENT: event = "rest requested"; break;
        case REST_CONFIRMED: event = "rest confirmed"; break;
        case REST_TIMEOUT: event = "rest unconfirmed"; break;
        case SUSPENDED: event = "suspended"; break;
        case WAIT_DECODER: event = "decoder closing"; break;
        case FOUND: event = "found"; break;
        default: break;
    }
    if (!event) switch (next) {
        case SCANNING: event = "discover"; break;
        case VERIFYING: event = "check console"; break;
        case LINKING: event = "pair"; break;
        case CONNECTING: event = "connect"; break;
        case RELOCATING: event = "locate paired"; break;
        case WAKING: event = "waking"; break;
        case RETRYING: event = "retry"; break;
        case RESTING: event = "request rest"; break;
        case PLAYING: if (m->page == CONNECTING || m->page == LOGIN) event = "connected"; break;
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

static int format_report(const Model *m, char *out, size_t capacity, bool lan) {
    const VideoStatus *v = &m->video;
    static const char *const requests[] = {"H264", "H265", "HDR"};
    char mode[64] = "idle";
    if (v->attempted) snprintf(mode, sizeof mode, "%s %up%u %uM %ums",
        v->software ? "CPU" : "MI", v->height, v->fps, v->mbps, v->delay);
    /* Only locally produced stage names, status codes and counts enter the QR. */
    int count = snprintf(out, capacity,
        VIDAA_VERSION "  VIDAA\nStore %d  Paired %u  %s\nMI %s  %s\n"
        "V %u  Err %u  PCM %u  Quit %d\n"
        "RX %u L %u R %u Q %u/%u\nG %u P %u S %u Re %u Grab %u/%u\n"
        "C %s/%s KB %u F %u%s\n%s\n%s\n%s\n%s\n%s",
        m->storage_code, (unsigned)m->settings.paired, mode,
        *v->hardware ? v->hardware : v->attempted ? "OK" : "-", v->failure,
        v->samples, v->errors, v->audio, v->quit,
        v->received, v->lost, v->repaired, v->queue_drops, v->queue_peak,
        v->gap_ms, v->push_ms, v->shown, v->paced_restarts, m->pad_grabbed, m->pad_failed,
        requests[v->codec < STREAM_CODEC_COUNT ? v->codec : STREAM_AVC], video_stream_name(v->stream),
        /* T11 reserves the old I field. Core's independent AV count has different semantics. */
        v->kib, v->fec_failures, lan ? " I 0" : "",
        m->events[0], m->events[1], m->events[2], m->events[3], m->events[4]);
    if (count < 0 || (size_t)count >= capacity) {
        out[0] = 0;
        return 0;
    }
    return count;
}

/* Keep the on-screen QR small. The wire extension contains fixed numeric
 * fields only, all from the same observation as the compact report. */
static bool wire_report(const Model *m, char out[LAN_REPORT_SIZE]) {
    _Static_assert(VIDAA_MAX_PADS == 4, "Change the telemetry schema before adding controller slots");
    int header = format_report(m, out, LAN_REPORT_SIZE, true);
    if (!header) return false;
    const VideoStatus *v = &m->video;
    const VideoWindow *w = &v->window;
    const MediaStats *d = &v->media;
    const AnnexBInfo *a = &v->info;
    const RxMetrics *r = &w->rx;
    if (r->clock_count > RX_CLOCK_CAP) return false;
    char gaps[16 + RX_CLOCK_CAP * 7 * 11];
    int used = snprintf(gaps, sizeof gaps, "GAPS %u", r->clock_count);
    if (used < 0 || (size_t)used >= sizeof gaps) return false;
    for (unsigned i = 0; i < r->clock_count; ++i) {
        const RxClockGap *g = &r->clocks[i];
        int len = snprintf(gaps + used, sizeof gaps - used, " %u %u %u %u %u %u %u",
                           g->at, g->gap_us, g->flags, g->step, g->delta_us, g->packets, g->span_us);
        if (len < 0 || (size_t)len >= sizeof gaps - used) return false;
        used += len;
    }
    int n = snprintf(out + header, LAN_REPORT_SIZE - header,
        /* Preserve the three legacy tuning fields. Core owns the socket. */
        "\nT11 0 0 %u 0 %u %u\n"
        "W %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n"
        "AV %u %u %u %u %u %u %u\n"
        "MI2 %u %u %u %u %u %u %u %u %u\n"
        "SPS %u %u %u %u %u %u %u %u %u\n"
        "PAD %u %u %u %u %u %u\n"
        "RX4 %u %u %u %u\n"
        "OUT3 %u %u %u %u %u %u %u %u\n"
        "DS3 %u %u %u %u %u %u %u %u\n"
        "CORE %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n"
        "UDP %u %u %u %u %u %u %u %u %u %u %u %u %u\n"
        "EDGE %u %u %u %u %u %u %u %u %u %u %u %u\n"
        "BATCH %u %u %u %u\n"
        "PIPE %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n"
        "REC %u %u %u %u %u %u %u %u\n"
        "CLOCK %u %u\n%s\n"
        "PLAY %u %u %u %u %u %u %u %u %u %u\n"
        "HDRCAP %u %u",
        v->core.socket_buffer,
        (unsigned)v->drops_known, v->socket_drops,
        w->number, w->ms, w->frames, w->kib, w->fps10, w->kbps, w->lost, w->fec, w->restarts,
        (unsigned)w->drops_known, w->drops, w->gap_ms, w->gap50, w->gap100, w->queue_ms,
        w->push_ms, w->queue_drops, w->audio_drops,
        v->queue_ms, v->delay_ms, v->audio_drops, v->audio_peak, v->audio_skips, v->audio_errors, v->idr_requests,
        d->ready, d->ready_ms, d->resumed, d->clock_samples, d->clock_advances, d->lag_ms,
        d->pcm_samples, d->pcm_ms, d->pcm_peak_ms,
        a->width, a->height, a->profile, (unsigned)a->sps, (unsigned)a->vui, (unsigned)a->pq,
        (unsigned)a->bt2020, (unsigned)a->sei137, (unsigned)a->sei144,
        (unsigned)m->controller.connected, (unsigned)m->controller.touch, (unsigned)m->controller.motion,
        (unsigned)m->controller.rumble, m->controller.scan_us, m->controller.gap_ms,
        w->packets, w->packet_gap_ms, w->packet_gap50, w->packet_gap100,
        w->submitted, w->output_gap_ms, w->output_gap50, w->late_frames, w->late_ms,
        w->pacing_clamps, (unsigned)v->automatic, d->clock_valid,
        (unsigned)m->controller.ds.triggers, (unsigned)m->controller.ds.hd, m->controller.ds.effects_received,
        m->controller.ds.effects, m->controller.ds.haptics_received, m->controller.ds.haptic_reports,
        m->controller.ds.errors, m->controller.ds.dropped,
        (unsigned)v->core.available, (unsigned)v->core.rtt_present, (unsigned)v->core.rx_present,
        (unsigned)v->core.vm_present, (unsigned)v->core.socket_present, v->core.assembled_video,
        v->core.fec_repaired, v->core.dropped_posts, v->core.reorder_skipped, v->core.reorder_dropped,
        v->core.loop_errors, v->core.audio_failures, v->core.controller_pending,
        v->core.rtt_us, v->core.rtt_var_us, v->core.rtt_recent_max_us,
        v->core.rx_jitter_us, v->core.rx_lost,
        v->core.vm_throughput_bps, v->core.vm_send_interval_us, v->core.vm_recv_interval_us,
        v->core.vm_transfer_time_us, v->core.late_reads, v->core.longest_read_gap_us,
        r->flags, r->packets, r->stamped, r->invalid, r->truncated, r->ingress_us,
        r->ingress50, r->ingress100, r->read_us, r->read50, r->read100, r->oldest_us, r->queued20,
        r->ingress_at, r->read_at, r->pair_valid, r->pair_gap_us, r->before_us, r->after_us,
        r->video_packets, r->video_us, r->video_at, r->sound_packets, r->sound_us, r->sound_at,
        r->ingress_batch, r->ingress_pause_us, r->read_batch, r->read_pause_us,
        w->end_ms, w->number ? m->last_report - w->end_ms : 0u,
        r->assembled, r->assembly_us, r->assembly_at, r->matched, r->delivery_us, r->delivery_at,
        w->frame_at, w->sound_blocks, w->sound_gap_ms, w->sound_at, w->submit_at, w->poll_ms,
        v->core.rx_received, v->recovery.rejected_packets, v->recovery.dependency_rejections,
        v->recovery.assembly_rejections, v->recovery.stale, v->recovery.invalid,
        v->recovery.duplicate, v->recovery.decoder_rejections,
        r->headers, r->omitted, gaps,
        m->pad_mask, v->seats.joined, v->seats.pin, v->seats.missing, v->seats.refused,
        d->pcm_underruns, v->seats.inputs[0], v->seats.inputs[1], v->seats.inputs[2], v->seats.inputs[3],
        (unsigned)m->panel_hdr.state, (unsigned)m->panel_hdr.flags);
    return n > 0 && n < LAN_REPORT_SIZE - header;
}

static void snapshot(Model *m) {
    m->last_report = vidaa_time();
    if (vidaa_streaming(m) || m->page == CONNECTING) m->video = remote_video_status();
    m->last_window = m->video.window.number;
    char report[LAN_REPORT_SIZE];
    if (wire_report(m, report)) lanlog_send(report, m->last_report);
}

void diagnostic_tick(Model *m) {
    uint32_t now = vidaa_time();
    lanlog_tick(now);
    if (m->logging != lanlog_state()) {
        m->logging = lanlog_state();
        if (m->logging == LOG_ACTIVE) diagnostic_record(m, "enabled");
        if (m->page == DIAGNOSTICS) diagnostic_report(m);
        m->redraw = true;
        return;
    }
    /* Align with completed windows. Two independent one-second timers can
     * drift, duplicate an interval and omit the next one after a slow tick. */
    if (m->logging == LOG_ACTIVE &&
        ((vidaa_streaming(m) && m->last_window != remote_window_number()) ||
         ((m->page == CONNECTING || m->page == RETRYING) && now - m->last_report >= 1000) ||
         (!vidaa_streaming(m) && now - m->last_report >= 5000))) {
        snapshot(m);
    }
}

void diagnostic_report(Model *m) {
    int count = format_report(m, m->report, sizeof m->report, false);
    if (!count) { m->qr_url[0] = 0; return; }
    if (!m->focus) memcpy(m->qr_url, m->report, (size_t)count + 1);
    else if (!issue_link(m->qr_url, sizeof m->qr_url, m->report)) m->qr_url[0] = 0;
}
