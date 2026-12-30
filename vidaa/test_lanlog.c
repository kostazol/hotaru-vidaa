/* Real libcurl handles. Mock the multi pump so tests never open a socket. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "version.h"
#include "settings.c"
#include <assert.h>
#include <curl/curl.h>

static CURLMcode pump(CURLM *, int *);
static CURLMsg *pump_message(CURLM *, int *);
static CURLcode response_status(CURL *, CURLINFO, long *);
#undef curl_easy_getinfo
#define curl_easy_getinfo response_status
#define curl_multi_perform pump
#define curl_multi_info_read pump_message
#include "lanlog.c"
#undef curl_multi_perform
#undef curl_multi_info_read
#undef curl_easy_getinfo

VideoStatus remote_video_status(void) { return (VideoStatus){0}; }
uint32_t remote_window_number(void) { return 0; }
#include "diagnostics.c"

#define HOST "172.20.1.25"
#define SESSION "0123456789abcdef0123456789abcdef"
static long status;
static CURLcode result;
static unsigned pumps;
static const char report[] = VIDAA_VERSION "  VIDAA\nStore 0  Paired 1  MI 720p60 10M 60ms\nMI OK  \n"
                             "V 50  Err 0  PCM 2  Quit 0\nRX 50 L 0 R 0 Q 0/1\nG 20 P 2 S 50 Re 0 Grab 2/0\n"
                             "C HDR/Main10 KB 1024 F 2 I 0\n\n\n\n\n3s  connected"
#include "test_metrics.inc"
;

static void schema(void) {
    Model m = {.settings.paired=true, .events={[4]="3s  connected"}, .pad_grabbed=2,
        .pad_mask=3, .last_report=10004, .panel_hdr={.state=1,.flags=7}, .video = {
        .attempted=true,.height=720,.fps=60,.mbps=10,.delay=60,.codec=STREAM_HDR,.stream=VIDEO_MAIN10,
        .samples=50,.audio=2,.received=50,.queue_peak=1,.gap_ms=20,.push_ms=2,.shown=50,.kib=1024,
        .core={.available=true,.socket_present=true,.socket_buffer=8388608},
        .drops_known=true, .socket_drops=3,
        .window={.number=42,.ms=1001,.frames=60,.kib=1960,.fps10=599,.kbps=16040,.lost=1,.restarts=2,
                     .packets=1500,.packet_gap_ms=107,.packet_gap50=1,.packet_gap100=1,
                 .end_ms=10000,.frame_at=9472,.sound_blocks=100,.sound_gap_ms=106,.sound_at=9472,
                 .submit_at=9450,.poll_ms=8,
                 .rx={.flags=23,.packets=1600,.stamped=1599,.invalid=1,.ingress_us=105000,
                      .ingress50=1,.ingress100=1,.read_us=106000,.read50=1,.read100=1,.oldest_us=2400,
                      .ingress_at=9470,.read_at=9471,.pair_valid=1,.pair_gap_us=105000,.before_us=200,.after_us=1200,
                      .video_packets=1500,.video_us=107000,.video_at=9470,.sound_packets=100,.sound_us=105000,.sound_at=9470,
                      .ingress_batch=112,.ingress_pause_us=105000,.read_batch=110,.read_pause_us=106000,
                      .headers=1590,.clock_count=1,.clocks={{9470,105000,7,1,1250,112,102500}},
                      .assembled=60,.assembly_us=107000,.assembly_at=9471,.matched=60,.delivery_us=1200,.delivery_at=9472},
                 .drops_known=true,.drops=3,.gap_ms=107,.gap50=2,.gap100=1,.queue_ms=8,.push_ms=3},
        .queue_ms=20,.delay_ms=57,.audio_peak=2,.audio_skips=1,.fec_failures=2,.idr_requests=3,
        .media={.ready=19,.ready_ms=43,.resumed=1,.clock_samples=7,.clock_advances=6,.lag_ms=23,
                .pcm_samples=30,.pcm_ms=18,.pcm_peak_ms=42,.pcm_underruns=1},
        .seats={.joined=3,.inputs={4,2}},
        .info={.width=1920,.height=1080,.profile=2,.sps=true,.vui=true,.pq=true,.bt2020=true,.sei137=true}
    }, .controller={.connected=true,.touch=true,.rumble=true,.scan_us=120,.gap_ms=7}};
    char wire[LAN_REPORT_SIZE];
    diagnostic_report(&m);
    assert(strstr(m.report, " KB 1024 F 2\n") && !strcmp(m.report, m.qr_url));
    assert(wire_report(&m, wire) && is_report(wire) && !is_report(m.report));
    assert(!strcmp(wire, report)); /* T11 keeps I 0 even when AV has three keyframe requests. */
    assert(!strcmp(m.report, m.qr_url)); /* LAN snapshots must not replace the visible QR text. */
    m.video.core.rx_received = 123456;
    m.video.recovery = (RecoveryStats){7,35,3,14,2,6,9};
    assert(wire_report(&m, wire) && is_report(wire));
    assert(strstr(wire, "\nREC 123456 7 35 3 14 2 6 9\n"));
    assert(!strstr(m.report, "REC ") && !strstr(m.report, "TRACE "));
    /* A PIN prompt is only a mask on the wire. Neither QR variant carries
     * the PLAY extension or the code entered by the player. */
    strcpy(m.digits, "95270314");
    m.pad_mask = 15;
    m.video.seats.pin = 4;
    m.video.seats.missing = 8;
    m.video.seats.refused = 7;
    m.video.media.pcm_underruns = 11;
    m.video.seats.inputs[2] = 19;
    m.video.seats.inputs[3] = 23;
    for (m.focus = 0; m.focus < 2; ++m.focus) {
        diagnostic_report(&m);
        assert(*m.qr_url && !strstr(m.qr_url, "PLAY") && !strstr(m.qr_url, m.digits));
        assert(!strstr(m.qr_url, "HDRCAP") && !strstr(m.qr_url, "EDGE") && !strstr(m.qr_url, "UDP"));
    }
    m.video.core.available = m.video.core.rtt_present = m.video.core.rx_present =
        m.video.core.vm_present = m.video.core.socket_present = true;
    m.video.core.assembled_video = 120;
    m.video.core.rtt_us = 3400;
    m.video.core.rx_jitter_us = 950;
    m.video.core.vm_throughput_bps = 15000000;
    m.video.core.late_reads = 2;
    m.video.core.longest_read_gap_us = 185000;
    assert(wire_report(&m, wire) && is_report(wire));
    assert(strstr(wire, "\nCORE 1 1 1 1 1 120 0 0 0 0 0 0 0 3400 0 0 950 0 15000000 0 0 0 2 185000"));
    char *edge = strstr(wire, "\nEDGE 9470 9471 1 ");
    assert(edge);
    edge[strlen("\nEDGE 9470 9471 ")] = '2';
    assert(!is_report(wire));
    assert(wire_report(&m, wire));
    char *udp = strstr(wire, "\nUDP 23 ");
    assert(udp);
    udp[5] = '5';
    assert(!is_report(wire));
    assert(wire_report(&m, wire));
    char *play = strstr(wire, "\nPLAY ");
    assert(play && !strcmp(play, "\nPLAY 15 3 4 8 7 11 4 2 19 23\nHDRCAP 1 7") &&
           !strstr(wire, m.digits));
    const char *invalid[] = {
        "", "\nPLAY 3 3 0 0 0 1 4 2 0", "\nPLAY 3 3 0 0 0 1 4 2 0 0 0",
        "\nPLAY 16 3 0 0 0 1 4 2 0 0", "\nPLAY 3 16 0 0 0 1 4 2 0 0",
        "\nPLAY 3 3 16 0 0 1 4 2 0 0", "\nPLAY 3 3 0 16 0 1 4 2 0 0",
        "\nPLAY 3 3 0 0 0 1 4 2 0 4294967296", "\nPLAY 3 3 0 0 0 1 4 2 0 private",
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        snprintf(play, sizeof wire - (size_t)(play-wire), "%s\nHDRCAP 1 7", invalid[i]);
        assert(!is_report(wire));
    }
    assert(wire_report(&m, wire));
    char *cap = strstr(wire, "\nHDRCAP ");
    assert(cap);
    const char *bad_caps[] = {
        "", "\nHDRCAP 1 7 extra", "\nHDRCAP 3 7", "\nHDRCAP 0 256",
    };
    for (size_t i = 0; i < sizeof bad_caps / sizeof bad_caps[0]; ++i) {
        strcpy(cap, bad_caps[i]);
        assert(!is_report(wire));
    }
    assert(wire_report(&m, wire));
    /* Worst-case uint32 counters across a multi-hour session must still fit LAN_REPORT_SIZE. */
    Model full = m;
    full.panel_hdr = (PanelHdr){.state=2,.flags=255};
    full.settings.paired = true;
    full.storage_code = 4095;
    full.pad_grabbed = 12;
    full.pad_failed = 2;
    full.video.attempted = full.video.software = true;
    full.video.quit = INT32_MIN;
    full.video.paced_restarts = UINT32_MAX;
    full.video.codec = STREAM_HEVC; full.video.stream = VIDEO_MAIN10;
    strcpy(full.video.hardware, "MI_MM_UnRegisterCallback");
    strcpy(full.video.failure, "Decoder closing");
    full.video.height = 1080; full.video.fps = 60; full.video.mbps = 50; full.video.delay = 200;
    full.video.gap_ms = full.video.push_ms = full.video.fec_failures = UINT32_MAX;
    full.video.samples = full.video.audio = full.video.received = full.video.shown = full.video.kib = UINT32_MAX;
    full.video.errors = full.video.lost = full.video.repaired = full.video.queue_drops = full.video.queue_peak = UINT32_MAX;
    full.video.window.number = full.video.window.ms = full.video.window.frames = full.video.window.kib = UINT32_MAX;
    full.video.window.fps10 = full.video.window.kbps = full.video.window.lost = full.video.window.fec = UINT32_MAX;
    full.video.window.gap_ms = full.video.window.queue_ms = full.video.window.push_ms = UINT32_MAX;
    full.video.window.packets = full.video.window.submitted = full.video.window.output_gap_ms = UINT32_MAX;
    full.controller.ds.effects_received = full.controller.ds.effects = UINT32_MAX;
    full.controller.ds.haptics_received = full.controller.ds.haptic_reports = full.controller.ds.dropped = UINT32_MAX;
    full.video.core.assembled_video = full.video.core.fec_repaired = full.video.core.rtt_us = UINT32_MAX;
    full.video.core.rtt_var_us = full.video.core.rtt_recent_max_us = full.video.core.rx_jitter_us = UINT32_MAX;
    full.video.core.vm_throughput_bps = full.video.core.vm_send_interval_us = UINT32_MAX;
    full.video.core.vm_recv_interval_us = full.video.core.vm_transfer_time_us = UINT32_MAX;
    full.video.core.late_reads = full.video.core.longest_read_gap_us = UINT32_MAX;
    full.video.core.socket_buffer = full.video.socket_drops = UINT32_MAX;
    full.video.queue_ms = full.video.delay_ms = full.video.audio_drops = full.video.audio_peak = UINT32_MAX;
    full.video.audio_skips = full.video.audio_errors = full.video.idr_requests = UINT32_MAX;
    full.video.media.ready = full.video.media.ready_ms = full.video.media.clock_samples = UINT32_MAX;
    full.video.media.clock_advances = full.video.media.lag_ms = full.video.media.pcm_samples = UINT32_MAX;
    full.video.media.pcm_ms = full.video.media.pcm_peak_ms = UINT32_MAX;
    full.video.window.restarts = full.video.window.drops = full.video.window.gap50 = full.video.window.gap100 = UINT32_MAX;
    full.video.window.queue_drops = full.video.window.audio_drops = full.video.window.packet_gap_ms = UINT32_MAX;
    full.video.window.output_gap50 = full.video.window.late_frames = full.video.window.late_ms = UINT32_MAX;
    full.video.core.dropped_posts = full.video.core.reorder_skipped = full.video.core.reorder_dropped = UINT32_MAX;
    full.video.core.loop_errors = full.video.core.audio_failures = full.video.core.controller_pending = UINT32_MAX;
    full.video.core.rx_lost = UINT32_MAX;
    full.controller.scan_us = full.controller.gap_ms = full.controller.ds.errors = UINT32_MAX;
    full.video.info.width = 3840;
    full.video.info.height = 2160;
    full.video.info.profile = 255;
    full.video.window.packet_gap50 = full.video.window.packet_gap100 = full.video.window.pacing_clamps = UINT32_MAX;
    full.video.media.resumed = UINT32_MAX;
    full.video.seats.joined = full.video.seats.pin = full.video.seats.missing = 15;
    full.video.seats.refused = full.video.media.pcm_underruns = UINT32_MAX;
    for (unsigned i = 0; i < VIDAA_MAX_PADS; ++i) full.video.seats.inputs[i] = UINT32_MAX;
    for (int i = 0; i < 5; ++i) strcpy(full.events[i], "7200s  lookup unavailable");
    memset(&full.video.window.rx, 0xff, sizeof full.video.window.rx);
    full.video.window.rx.flags = 23;
    full.video.window.rx.pair_valid = 1;
    full.video.window.rx.clock_count = RX_CLOCK_CAP;
    for (unsigned i = 0; i < RX_CLOCK_CAP; ++i) full.video.window.rx.clocks[i].flags = 7;
    full.video.window.end_ms = full.video.window.frame_at = full.video.window.sound_blocks = UINT32_MAX;
    full.video.window.sound_gap_ms = full.video.window.sound_at = full.video.window.submit_at = UINT32_MAX;
    full.video.window.poll_ms = UINT32_MAX;
    full.video.core.rx_received = UINT32_MAX;
    memset(&full.video.recovery, 0xff, sizeof full.video.recovery);
    char big[LAN_REPORT_SIZE];
    assert(wire_report(&full, big) && is_report(big));
    /* Verify that even the final T11 rows survived the worst case. */
    assert(strstr(big, "\nPLAY ") && strstr(big, " 4294967295 4294967295\nHDRCAP 2 255"));
    assert(strlen(big) < LAN_REPORT_SIZE && BODY_SIZE <= 28672);
    char *bad = strstr(big, "\nGAPS 8 ");
    assert(bad);
    bad[6] = '9';
    assert(!is_report(big));
    ++full.video.window.rx.clock_count;
    assert(!wire_report(&full, big));
    char *end = strstr(wire, "PAD ");
    assert(end);
    strcpy(end, "PAD 1 0 1 1 2 4294967296");
    assert(!is_report(wire));
    strcpy(end, "PAD 1 0 1 1 2 01");
    assert(!is_report(wire));
    strcpy(end, "PAD 1 0 1 1 2 private");
    assert(!is_report(wire));
    strcpy(end, "PAD 1 0 1");
    assert(!is_report(wire));
}

static CURLMcode pump(CURLM *multi, int *running) {
    assert(multi && sender.multi == multi && sender.easy);
    ++pumps;
    *running = !status && result == CURLE_OK;
    return CURLM_OK;
}

static CURLMsg *pump_message(CURLM *multi, int *remaining) {
    static CURLMsg msg;
    assert(multi == sender.multi);
    *remaining = 0;
    msg = (CURLMsg){.msg = CURLMSG_DONE, .easy_handle = sender.easy, .data.result = result};
    return &msg;
}

static CURLcode response_status(CURL *easy, CURLINFO field, long *value) {
    assert(easy == sender.easy && field == CURLINFO_RESPONSE_CODE);
    *value = status;
    return CURLE_OK;
}

static void check_request(bool identify) {
    char *url = NULL;
    assert(curl_easy_getinfo(sender.easy, CURLINFO_EFFECTIVE_URL, &url) == CURLE_OK);
    assert(url && !strcmp(url, identify ? "http://" HOST ":18746/hotaru/identify" :
                                         "http://" HOST ":18746/hotaru/event"));
    if (identify) {
        assert(!sender.headers);
        return;
    }
    struct curl_slist *h = sender.headers;
    assert(h && !strcmp(h->data, "X-Hotaru-Session: " SESSION));
    assert(h->next && !strcmp(h->next->data, "Content-Type: text/plain") && !h->next->next);
}

static void reply(uint32_t now, long http, CURLcode transport) {
    status = http;
    result = transport;
    lanlog_tick(now);
    status = 0;
    result = CURLE_OK;
}

static void identify(uint32_t now) {
    assert(lanlog_state() == LOG_CONNECTING);
    check_request(true);
    assert(read_token(SESSION, 1, 13, NULL) == 13);
    assert(read_token(SESSION + 13, 1, 19, NULL) == 19);
    reply(now, 200, CURLE_OK);
    assert(lanlog_state() == LOG_ACTIVE);
}

static void cleared(LanlogState expected) {
    assert(lanlog_state() == expected);
    assert(!sender.easy && !sender.multi && !sender.headers && !sender.attempts && !sender.queued);
    assert(!sender.started && !sender.acknowledged && !sender.received);
    assert(!memcmp(sender.events, (char[sizeof sender.events]){0}, sizeof sender.events));
    assert(!memcmp(sender.token, (char[sizeof sender.token]){0}, sizeof sender.token));
    assert(!memcmp(sender.ip, (char[sizeof sender.ip]){0}, sizeof sender.ip));
}

static void explicit_destination(void) {
    const char *invalid[] = { NULL, "", "localhost", "http://" HOST, "192.168.0.1:8000", "127.0.0.1",
                              "169.254.1.1", "172.32.0.1", "192.0.2.1", "::1", "10.0.0.1/other" };
    cleared(LOG_OFF);
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        assert(!lanlog_begin(invalid[i], 20));
        cleared(LOG_FAILED);
        lanlog_send(report, 20);
        lanlog_tick(21);
    }
    assert(!pumps);
    assert(lanlog_begin("10.2.3.4", 40));
    lanlog_send(report, 42);
    assert(lanlog_begin(HOST, 44));
    assert(!sender.queued && !pumps);
    lanlog_stop();
    lanlog_stop();
    cleared(LOG_OFF);
}

static void strict_handshake(void) {
    assert(lanlog_begin(HOST, 100));
    assert(!read_token("A", 1, 1, NULL) && !read_token("x", SIZE_MAX, 5, NULL));
    assert(!read_token("\0", 1, 1, NULL) && !read_token(SESSION "\n", 1, 33, NULL));
    assert(read_token(SESSION, 1, 31, NULL) == 31);
    reply(101, 200, CURLE_OK);
    cleared(LOG_FAILED);
    assert(lanlog_begin(HOST, 200));
    assert(read_token(SESSION, 1, 32, NULL) == 32);
    assert(read_token("\n", 1, 1, NULL) == 0);
    reply(201, 200, CURLE_WRITE_ERROR);
    cleared(LOG_FAILED);
    assert(lanlog_begin(HOST, 300));
    assert(read_token(SESSION, 1, 32, NULL) == 32);
    reply(301, 302, CURLE_OK);
    cleared(LOG_FAILED);
}

static void snapshots(void) {
    assert(lanlog_begin(HOST, UINT32_MAX - 10));
    lanlog_send(NULL, 0);
    lanlog_send("Authorization: value", 0);
    char data[LAN_REPORT_SIZE + 32];
    snprintf(data, sizeof data, "%s\n", report);
    lanlog_send(data, 0);
    snprintf(data, sizeof data, "%s\r", report);
    lanlog_send(data, 0);
    snprintf(data, sizeof data, "%s\xff", report);
    lanlog_send(data, 0);
    snprintf(data, sizeof data, "%s?code=secret", report);
    lanlog_send(data, 0);
    memset(data, 'a', sizeof data);
    memcpy(data, report, sizeof report - 1);
    data[512] = 0;
    lanlog_send(data, 0);
    memset(data, 'a', 512);
    memcpy(data, report, sizeof VIDAA_VERSION "  VIDAA\nStore " - 1);
    data[511] = '\n';
    lanlog_send(data, 0);
    assert(!sender.queued);
    strcpy(data, report);
    lanlog_send(data, 1);
    memset(data, 0, sizeof data);
    identify(2);
    lanlog_tick(3);
    check_request(false);
    const char *first = sender.events[sender.head];
    snprintf(data, sizeof data, "1 12\n%s", report);
    assert(!strcmp(first, data));
    for (uint32_t t = 4; t <= 40; ++t) lanlog_send(report, t);
    assert(!strcmp(first, data) && sender.queued == QUEUE_SIZE);
    reply(41, 204, CURLE_OK);
    assert(!first[0] && sender.acknowledged == 1);
    for (unsigned i = 2; i <= QUEUE_SIZE; ++i) {
        lanlog_tick(42);
        snprintf(data, sizeof data, "%u %u\n%s", i, i == QUEUE_SIZE ? 51 : i + 13, report);
        assert(!strcmp(sender.events[sender.head], data));
        reply(43, 204, CURLE_OK);
    }
    assert(!sender.queued && !sender.easy);
    Model m = {.video = {.attempted = true, .software = true, .hardware = "MM_Open 9", .failure = "H.264 init"}};
    m.panel_hdr = (PanelHdr){.flags=HDR_DRM | HDR_CATALOG};
    for (unsigned i = 0; i < 6; ++i) diagnostic_record(&m, "storage");
    strcpy(m.nickname, "SyntheticUser");
    strcpy(m.code, "SyntheticCode");
    strcpy(m.target.ip, HOST);
    diagnostic_event(&m, HOME, NO_DECODER);
    diagnostic_report(&m);
    char wire[LAN_REPORT_SIZE];
    assert(wire_report(&m, wire));
    lanlog_send(wire, 44);
    lanlog_tick(45);
    const char *body = sender.events[sender.head];
    assert(sender.queued == 1 && strstr(body, "9 55\n" VIDAA_VERSION) == body);
    assert(strstr(body, "MM_Open 9") && strstr(body, "video init failed"));
    assert(strstr(body, "\nHDRCAP 0 9"));
    assert(!strstr(body, HOST) && !strstr(body, m.nickname) && !strstr(body, m.code));
    lanlog_stop();
    cleared(LOG_OFF);
}

static void retries_and_expiry(void) {
    assert(lanlog_begin(HOST, 0));
    assert(!read_token("Busy", 1, 4, NULL));
    reply(1, 503, CURLE_WRITE_ERROR);
    assert(lanlog_state() == LOG_CONNECTING && sender.attempts == 1);
    lanlog_tick(501);
    identify(502);
    lanlog_send(report, 503);
    reply(504, 503, CURLE_WRITE_ERROR);
    assert(lanlog_state() == LOG_ACTIVE && sender.queued == 1);
    reply(1004, 204, CURLE_OK);
    assert(!sender.queued && sender.acknowledged == 1);
    lanlog_stop();
    assert(lanlog_begin(HOST, 0));
    lanlog_tick(TRANSFER_MS);
    assert(!sender.easy && sender.attempts == 1);
    lanlog_tick(TRANSFER_MS + 499);
    assert(!sender.easy);
    lanlog_tick(TRANSFER_MS + 500);
    assert(sender.attempts == 2);
    identify(TRANSFER_MS + 501);
    lanlog_send(report, 3000);
    reply(3001, 503, CURLE_OK);
    assert(!sender.easy && sender.queued == 1 && sender.attempts == 1);
    lanlog_tick(3501);
    check_request(false);
    assert(!strncmp(sender.events[sender.head], "1 3000\n", 7));
    reply(3502, 0, CURLE_RECV_ERROR);
    reply(4502, 0, CURLE_COULDNT_CONNECT);
    assert(lanlog_state() == LOG_CONNECTING && sender.reconnecting && !sender.queued);
    lanlog_tick(9501);
    assert(!sender.easy);
    lanlog_tick(9502);
    identify(9503);
    assert(lanlog_state() == LOG_ACTIVE && !sender.reconnecting && sender.acknowledged == 0);
    lanlog_stop();
    assert(lanlog_begin(HOST, 5000));
    identify(5001);
    lanlog_send(report, 5002);
    reply(5003, 200, CURLE_OK);
    cleared(LOG_FAILED);
    uint32_t start = UINT32_MAX - 1000;
    assert(lanlog_begin(HOST, start));
    identify(start + 1);
    lanlog_send(report, start + SESSION_MS - 1);
    lanlog_tick(start + SESSION_MS - 1);
    check_request(false);
    unsigned before = pumps;
    lanlog_tick(start + SESSION_MS);
    assert(before == pumps);
    cleared(LOG_OFF);
}

static void freeze_history(uint32_t base) {
    FreezeTrace t = {0};
    TraceEvent out[TRACE_CAP+1];
    /* A full second of 60fps, including bursts at ingress, is uneventful. */
    for (unsigned i = 0; i <= 125; ++i) {
        uint32_t now = base + i*16;
        if (!(i%25)) trace_record(&t, (TraceEvent){now, 82000, TRACE_UDP, 0});
        for (unsigned k = TRACE_ASSEMBLED; k <= TRACE_SUBMIT; ++k)
            trace_record(&t, (TraceEvent){now, 1, k, i});
    }
    trace_watch(&t, base+2049);
    assert(!trace_take(&t, out));
    trace_watch(&t, base+2050);
    unsigned n = trace_take(&t, out);
    assert(n > 180 && out[0].ms == base+1008 && out[n-1].kind == TRACE_STALL);
    assert(!trace_take(&t, out));
    trace_record(&t, (TraceEvent){base+2160, 160625, TRACE_UDP, 0});
    trace_record(&t, (TraceEvent){base+2161, 126, TRACE_FEC, 126});
    trace_record(&t, (TraceEvent){base+2162, 0, TRACE_IDR_QUEUED, 0});
    for (unsigned i=0; i<35; ++i)
        trace_record(&t, (TraceEvent){base+2170+i*9, 1, TRACE_DEPENDENCY, 127+i});
    trace_record(&t, (TraceEvent){base+2500, 0, TRACE_RESUMED, 162});
    trace_record(&t, (TraceEvent){base+2501, 2, TRACE_SUBMIT, 162});
    assert(trace_take(&t, out) == 41 && out[39].kind == TRACE_GAP && out[39].detail == 501);
    /* Second freeze extends the tail. No duplicated prefix across reports. */
    trace_record(&t, (TraceEvent){base+2601, 1, TRACE_SUBMIT, 163});
    assert(trace_take(&t, out)==2 && out[0].detail==100);
    for (unsigned i=1;i<=50;++i)
        trace_record(&t, (TraceEvent){base+2601+i*20, 1, TRACE_SUBMIT, 163+i});
    trace_record(&t, (TraceEvent){base+3602, 0, TRACE_ASSEMBLED, 214});
    assert(trace_take(&t, out)==50 && out[49].ms==base+3601 && t.count==1);
    trace_watch(&t, base+3651);
    trace_watch(&t, base+7000);
    trace_record(&t, (TraceEvent){base+7200, 0, TRACE_DELIVERED, 215});
    assert(trace_take(&t, out)==3 && out[1].kind==TRACE_STALL && out[2].ms==base+7200);
}

static void freeze_wire(void) {
    assert(lanlog_begin(HOST, 0));
    identify(1);
    lanlog_capture(true);
    lanlog_video(0, TRACE_SUBMIT, 1, 1);
    lanlog_video(50, TRACE_SUBMIT, 2, 1);
    lanlog_send(report, 51);
    assert(strstr(sender.events[0], "\nTRACE 3 0 4 1 1 50 16 2 50 50 4 2 1"));
    for (unsigned i=0; i<TRACE_CAP+8; ++i)
        lanlog_video(60, TRACE_DEPENDENCY, UINT16_MAX, UINT32_MAX);
    lanlog_send(report, 65);
    assert(strstr(sender.events[1], "\nTRACE 768 60 19 0 8 60 10 65535 4294967295"));
    lanlog_capture_end(99);
    lanlog_video(100, TRACE_SUBMIT, 9, 0);
    lanlog_send(report, 100);
    assert(strstr(sender.events[2], "\nTRACE 1 99 20 0 0"));
    lanlog_capture(true);
    lanlog_video(120, TRACE_ASSEMBLED, 3, 0);
    lanlog_send(report, 121);
    assert(!strstr(sender.events[3], "\nTRACE"));
    lanlog_stop();
    assert(!history.count && !atomic_load(&capturing));
}

int main(void) {
    freeze_history(0);
    freeze_history(UINT32_MAX-2200);
    schema();
    explicit_destination();
    strict_handshake();
    snapshots();
    retries_and_expiry();
    freeze_wire();
    puts("PASS: LAN reports, private destinations, strict handshake, bounded queue, timeout, retry and cleanup");
    return 0;
}
