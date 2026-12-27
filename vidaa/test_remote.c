/* vidaa/test_remote.c - run the production session setup and both Hotaru feeders with libchiaki.
 * Replace the outbound operations before starting the network thread. No device or network access. */
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <chiaki/session.h>
#include <chiaki/regist.h>
#include <chiaki/discovery.h>
#include <opus/opus.h>
#include <stdatomic.h>

static unsigned requests, rests;
static ChiakiErrorCode fake_idr(ChiakiSession *s) {
    assert(s->stream_connection.feedback_sender_active);
    ++requests;
    return CHIAKI_ERR_SUCCESS;
}
static ChiakiErrorCode fake_rest(ChiakiSession *s) {
    assert(!s->should_stop);
    ++rests;
    return CHIAKI_ERR_SUCCESS;
}

static bool fail_start, expect_cpu, low_profile;
static ChiakiCodec expected_codec = CHIAKI_CODEC_H264;
static ChiakiErrorCode fake_start(ChiakiSession *s) {
    bool hevc = expected_codec != CHIAKI_CODEC_H264;
    assert(s->connect_info.ps5 && s->connect_info.video_profile.codec == expected_codec);
    assert(s->connect_info.video_profile.width == (hevc ? 1920 : low_profile ? 640 : expect_cpu ? 960 : 1280));
    assert(s->connect_info.video_profile.height == (hevc ? 1080 : low_profile ? 360 : expect_cpu ? 540 : 720));
    assert(s->connect_info.video_profile.max_fps == (low_profile || expect_cpu ? 30 : 60));
    assert(s->connect_info.video_profile.bitrate == (hevc ? 12000 : low_profile ? 2000 : expect_cpu ? 5000 : 10000));
    assert(s->video_sample_cb && s->audio_sink.frame_cb && s->event_cb);
    assert(s->connect_info.enable_dualsense && s->haptics_sink.frame_cb);
    s->stream_connection.takion.sock = -1;
    return fail_start ? CHIAKI_ERR_UNKNOWN : CHIAKI_ERR_SUCCESS;
}

static ChiakiErrorCode fake_join(ChiakiSession *s) {
    assert(s->should_stop);
    return CHIAKI_ERR_SUCCESS;
}

static ChiakiErrorCode fake_wake(ChiakiLog *l, ChiakiDiscovery *d, const char *address, uint64_t value, bool ps5) {
    assert(l && !d && address && value == 0x1234 && ps5);
    return CHIAKI_ERR_SUCCESS;
}

static ChiakiErrorCode fake_registration(ChiakiRegist *r, ChiakiLog *l, const ChiakiRegistInfo *i,
                                         ChiakiRegistCb callback, void *u) {
    assert(r && l && !i->broadcast && i->pin == 12345 && i->target == CHIAKI_TARGET_PS5_1);
    assert(i->psn_account_id[0] == 2 && i->psn_account_id[1] == 1);
    ChiakiRegisteredHost host = {.target = CHIAKI_TARGET_PS5_1, .rp_regist_key = "1234", .rp_key = {5}, .server_mac = {1,2,3,4,5,6}};
    ChiakiRegistEvent e = {.type = CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS, .registered_host = &host};
    callback(&e, u);
    return CHIAKI_ERR_SUCCESS;
}

#define chiaki_session_request_idr fake_idr
#define chiaki_session_goto_bed fake_rest
#define chiaki_session_start fake_start
#define chiaki_session_join fake_join
#define chiaki_discovery_wakeup fake_wake
#define chiaki_regist_start fake_registration
#define chiaki_regist_stop(r) ((void)(r))
#define chiaki_regist_fini(r) ((void)(r))
#include "remote.c"

static atomic_int audio_frames, video_frames;
static bool opened, allow_media, output_error;
static atomic_bool block_output, inside_output;
static atomic_int header_count;
static atomic_uint output_failures;
static bool failed_output(void) {
    if (!atomic_load(&output_failures)) return false;
    atomic_fetch_sub(&output_failures, 1);
    return true;
}
MediaStats media_stats(void) { return (MediaStats){.pcm_samples=1, .pcm_ms=12}; }
int media_pcm_delay(void) { return 12; }
static bool allow_cpu, cpu_open;
bool software_open(void) { return cpu_open = allow_cpu; }
void software_close(void) { assert(cpu_open); cpu_open = false; }
int software_decode(const uint8_t *buf, size_t n) {
    assert(cpu_open && n == 5 && buf[4] == 0x65);
    atomic_fetch_add(&video_frames, 1);
    return 1;
}
bool media_busy(void) { return !allow_media; }
const char *media_error(void) { return output_error ? "MM_Event 2" : allow_media ? "" : "MM_Open 9"; }
bool media_open_audio(void) { assert(cpu_open && !opened); return opened = true; }
unsigned media_shown(void) { return (unsigned)video_frames; }
bool media_open(unsigned w, unsigned h, unsigned fps, bool hevc) {
    assert(hevc == (expected_codec != CHIAKI_CODEC_H264));
    assert(w == (hevc ? 1920u : low_profile ? 640u : 1280u));
    assert(h == (hevc ? 1080u : low_profile ? 360u : 720u) && fps == (low_profile ? 30u : 60u));
    assert(!opened);
    opened = allow_media;
    return opened;
}
void media_close(void) {
    assert(opened);
    opened = false;
}
bool media_video(const uint8_t *buf, size_t n, uint32_t arrival, bool picture) {
    (void)arrival;
    assert(opened);
    if (block_output) {
        atomic_store(&inside_output, true);
        while (block_output) usleep(1000);
    }
    if (failed_output()) return false;
    if (!picture) ++header_count;
    if (expected_codec == CHIAKI_CODEC_H264) {
        if (picture) assert(n == 5 && buf[4] == 0x65);
        else assert(buf[4] == 0x67 && (n == 5 || (n == 10 && buf[9] == 0x68)));
    }
    else if (n == 14) assert(buf[3] == 0x40 && buf[10] == 0x42 && buf[13] == (expected_codec == CHIAKI_CODEC_H265_HDR ? 2 : 1));
    else assert(n == 1010 && buf[4] == 0x26 && buf[5] == 1);
    atomic_fetch_add(&video_frames, 1);
    return true;
}
bool media_audio(const int16_t *samples, size_t n) {
    assert(opened && samples && n == 480);
    atomic_fetch_add(&audio_frames, 1);
    return true;
}

static void send_media(void) {
    /* Real stereo Opus, one silent 10 ms block. The video sentinel only tests queue ownership. */
    int error;
    OpusEncoder *encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &error);
    assert(encoder && error == OPUS_OK);
    int16_t pcm_samples[960] = {0};
    uint8_t data[2048];
    int n = opus_encode(encoder, pcm_samples, 480, data, sizeof data);
    assert(n > 0);
    ChiakiAudioHeader header = {.channels = 2, .bits = 16, .rate = 48000, .frame_size = 480};
    g_session.audio_sink.header_cb(&header, g_session.audio_sink.user);
    g_session.audio_sink.frame_cb(data, n, g_session.audio_sink.user);
    memset(data, 0, sizeof data);
    opus_encoder_destroy(encoder);
    uint8_t unit[] = {0,0,0,1,0x65};
    assert(g_session.video_sample_cb(unit, sizeof unit, 0, false, g_session.video_sample_cb_user));
    unit[4] = 0;
    for (int i = 0; i < 500 && (!audio_frames || !video_frames); ++i) usleep(10000);
    assert(audio_frames == 1 && video_frames == 1);
}

static void check_hevc(Pair *p, bool hdr) {
    VideoQuality quality = {.resolution=1, .bitrate=7, .codec=hdr ? STREAM_HDR : STREAM_HEVC};
    expected_codec = hdr ? CHIAKI_CODEC_H265_HDR : CHIAKI_CODEC_H265;
    allow_media = false;
    allow_cpu = true;
    assert(remote_connect(p, quality) == VIDEO_FAIL && !cpu_open && !opened);
    assert(!remote_video_status().software && !strcmp(remote_video_status().failure, "HEVC needs MI"));
    allow_media = true;
    video_frames = 0;
    assert(remote_connect(p, quality) == WAIT && opened);
    uint8_t header[] = {0,0,1,0x40,1,0x0c,0,0,0,1,0x42,1,1,hdr ? 2 : 1};
    uint8_t picture[1010] = {0,0,0,1,0x26,1,0x80};
    assert(!annexb_probe(picture, 5, true).picture);
    assert(annexb_probe((uint8_t[]){0,0,1,2,1}, 5, true).picture);
    assert(!annexb_probe((uint8_t[]){0,0,1,0x44,1}, 5, true).picture);
    assert(g_session.video_sample_cb(header, sizeof header, 0, false, g_session.video_sample_cb_user));
    assert(!remote_video_status().received);
    assert(g_session.video_sample_cb(picture, sizeof picture, 2, true, g_session.video_sample_cb_user));
    ChiakiEvent e = {.type=CHIAKI_EVENT_VIDEO_FEC_FAILURE, .video_fec_failure.idr_request_sent=true};
    g_session.event_cb(&e, g_session.event_cb_user);
    for (int i = 0; i < 500 && video_frames < 2; ++i) usleep(10000);
    VideoStatus status = remote_video_status();
    assert(video_frames == 2 && status.received == 1 && status.lost == 2 && status.repaired == 1);
    assert(status.kib == 1 && status.fec_failures == 1 && status.idr_pending == 1);
    assert(status.codec == quality.codec && status.stream == (hdr ? VIDEO_MAIN10 : VIDEO_HEVC));
    uint8_t avc[] = {0,0,1,0x67,0x64};
    assert(!g_session.video_sample_cb(avc, sizeof avc, 0, false, g_session.video_sample_cb_user));
    assert(remote_poll(p) == VIDEO_FAIL && !strcmp(remote_video_status().failure, "codec mismatch"));
    remote_stop();
    assert(!opened && !cpu_open && !g_queue && remote_video_status().stream == VIDEO_AVC);
}

static void connected(Pair *pair) {
    ChiakiEvent event = {.type=CHIAKI_EVENT_CONNECTED};
    g_session.event_cb(&event, g_session.event_cb_user);
    assert(remote_poll(pair) == LIVE);
}

static void check_socket(void) {
    StreamSocket stream = {.family=AF_INET, .port=0x1abc, .inode=98374};
    char row[] = "  93: 0100007F:1ABC 00000000:0000 07 0:0 00:0 0 42 0 98374 2 0000 34\n";
    char wrong[] = "  93: 0100007F:1ABC 00000000:0000 07 0:0 00:0 0 42 0 98375 2 0000 55\n";
    char missing[] = "  93: 0100007F:1ABC 00000000:0000 07 0:0 00:0 0 42 0 98374 2 0000\n";
    char invalid[] = "  93: 0100007F:1ABC 00000000:0000 07 0:0 00:0 0 42 0 98374 2 0000 -1\n";
    char reused[] = "  93: 0100007F:1ABD 00000000:0000 07 0:0 00:0 0 42 0 98374 2 0000 0\n";
    char ipv6[] = "  93: 00000000000000000000000000000000:1ABC 00000000:0000 07 0:0 00:0 0 42 0 98374 2 0000 0\n";
    uint32_t drops;
    assert(socket_row(row, &stream, &drops) && drops == 34);
    assert(!socket_row(wrong, &stream, &drops) && !socket_row(missing, &stream, &drops));
    assert(!socket_row(invalid, &stream, &drops) && !socket_row(reused, &stream, &drops));
    assert(socket_row(ipv6, &stream, &drops) && drops == 0);
    /* No bind, connect or datagram. Exercise the kernel's own SO_RCVBUF
     * bookkeeping without assuming any particular rmem_max. */
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(fd >= 0);
    StreamSocket stock = stream_socket(fd, true);
    assert(stock.before && stock.after && stock.applied && stock.target == 102400);
    StreamSocket big = stream_socket(fd, false);
    assert(big.before == stock.after && big.applied && big.target == 4194304 && big.after);
    assert(!socket_drops(&big, &drops));
    close(fd);
    assert(!stream_socket(fd, true).applied && !socket_current(&big));
}

static void check_events(Pair *p) {
    assert(!remote_rest());
    assert(remote_connect(p, (VideoQuality){.stock_buffer=1}) == WAIT);
    void *first = g_session.event_cb_user;
    ChiakiEvent e = {.type=CHIAKI_EVENT_LOGIN_PIN_REQUEST};
    g_session.event_cb(&e, first);
    e.type = CHIAKI_EVENT_CONNECTED;
    g_session.event_cb(&e, first);
    assert(remote_poll(p) == LOGIN_PIN && remote_poll(p) == LIVE);
    assert(remote_video_status().rcvbuf_target == 102400);
    assert(remote_rest() && rests == 1);
    for (unsigned i = 0; i < EVENT_CAPACITY + 2; ++i) publish(first, LOGIN_PIN);
    publish(first, VIDEO_FAIL);
    e = (ChiakiEvent){.type=CHIAKI_EVENT_QUIT, .quit.reason=CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE};
    g_session.event_cb(&e, first);
    publish(first, VIDEO_FAIL);
    publish(first, LIVE);
    assert(remote_poll(p) == RP_IN_USE);
    remote_stop();
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    g_session.event_cb(&e, first);
    assert(remote_poll(p) == WAIT);
    g_connect_at -= 30001;
    assert(remote_poll(p) == RP_TIMEOUT);
    remote_stop();
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    e.quit.reason = CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH;
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(p) == RP_VERSION);
    remote_stop();
}

static void check_fallback(Pair *p) {
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    connected(p);
    remote_set_delay(120);
    output_error = true;
    remote_stop();
    output_error = false;
    expect_cpu = true;
    assert(remote_connect(p, (VideoQuality){.smoothing=1}) == WAIT && remote_video_status().software);
    ChiakiEvent busy = {.type=CHIAKI_EVENT_QUIT, .quit.reason=CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE};
    g_session.event_cb(&busy, g_session.event_cb_user);
    assert(remote_poll(p) == RP_IN_USE);
    remote_stop();
    assert(remote_connect(p, (VideoQuality){.smoothing=1}) == WAIT && remote_video_status().software);
    connected(p);
    remote_stop();
    expect_cpu = false;
    assert(remote_connect(p, (VideoQuality){.smoothing=1}) == WAIT && !remote_video_status().software);
    remote_stop();
}

static void check_feedback(Pair *p) {
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    connected(p);
    remote_pad(&(VidaaPad){.touch_down=true, .touch_x=654, .touch_y=321, .motion=true,
                           .motion_seq=2, .motion_ts=24000, .accel_y=1});
    ChiakiControllerState state = g_session.controller_state;
    assert(state.touches[0].id == 0 && state.touches[0].x == 654 && state.touches[0].y == 321);
    remote_pad(&(VidaaPad){0});
    assert(g_session.controller_state.touches[0].id < 0 && !g_motion);
    uint8_t left, right;
    assert(!remote_rumble(&left, &right));
    int16_t samples[60];
    for (unsigned i = 0; i < 60; ++i) samples[i] = 8192;
    ChiakiAudioSink *sink = &g_session.haptics_sink;
    for (int i = 0; i < 3; ++i) sink->frame_cb((uint8_t *)samples, sizeof samples, sink->user);
    assert(remote_rumble(&left, &right) && left == 64 && right == left);
    g_rumble.sent -= 101;
    assert(remote_rumble(&left, &right) && left == 64 && right == left);
    g_rumble.last -= 121;
    assert(remote_rumble(&left, &right) && !left && !right);
    ChiakiEvent e = {.type=CHIAKI_EVENT_RUMBLE, .rumble={.left=15, .right=23}};
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_rumble(&left, &right) && left == 15 && right == 23);
    remote_stop();
}

static bool send_avc(uint8_t kind) {
    uint8_t bytes[] = {0,0,0,1,kind};
    return g_session.video_sample_cb(bytes, sizeof bytes, 0, false, g_session.video_sample_cb_user);
}

/* Adapt the upstream 60 fps stall test to this app's integer millisecond
 * clock and selectable delays. No sleeps, actual network or display. */
static void check_pacing(unsigned stall, unsigned delay, unsigned expected_resets) {
    pacer_t pacer;
    pacer_reset(&pacer);
    double period = 1000.0 / 60;
    unsigned previous = 0, resets = 0;
    for (unsigned i = 0; i < 3600; ++i) {
        unsigned sent = i * 1000 / 60;
        unsigned phase = sent % 500;
        unsigned arrival = phase < stall ? sent - phase + stall : sent;
        unsigned before = pacer.restarts;
        unsigned due = (unsigned)pacer_schedule(&pacer, arrival + 1, period, delay) - 1;
        assert(due >= arrival && due - arrival <= delay);
        if (i >= 2400) {
            resets += pacer.restarts - before;
            if (!expected_resets) assert(due - previous >= 16 && due - previous <= 17);
        }
        previous = due;
    }
    assert(resets == expected_resets);
}

static void check_intervals(Pair *p) {
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    connected(p);
    assert(!remote_window_number());
    assert(remote_video_status().rcvbuf_target == 4194304 && !remote_video_status().drops_known);
    assert(audio_hold(120, 45) == 75 && !audio_hold(0, 40) && !audio_hold(120, -1));
    remote_set_delay(200);
    assert(remote_video_status().delay == 200);
    remote_set_delay(0);
    assert(!remote_video_status().delay && !remote_video_status().delay_ms);
    g_video.kib = 1024;
    g_had_rx = true;
    g_last_rx = vidaa_time() - 150;
    assert(send_avc(0x65));
    g_last_rx = vidaa_time() - 50;
    assert(send_avc(0x65));
    while (remote_video_status().samples < 2) usleep(1000);
    close_window(g_window_start + 1000, false);
    VideoWindow w = remote_video_status().window;
    assert(w.number == 1 && remote_window_number() == 1);
    assert(w.ms == 1000 && w.frames == 2 && w.kbps == 8389 && w.fps10 == 20);
    assert(w.gap_ms >= 150 && w.gap50 == 2 && w.gap100 >= 1 && !w.drops_known);
    close_window(g_window_start + 500, false);
    assert(remote_video_status().window.frames == 2);
    close_window(g_window_start + 1000, false);
    w = remote_video_status().window;
    assert(w.number == 2 && remote_window_number() == 2);
    assert(w.ms == 1000 && !w.kbps && !w.frames && !w.gap_ms && !w.gap50 && !w.gap100);
    remote_set_delay(150);
    assert(send_avc(0x65));
    remote_stop();
    assert(!g_queue && remote_video_status().window.ms == 1000);
}

static void check_recovery(Pair *p) {
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    connected(p);
    atomic_store(&block_output, true);
    atomic_store(&inside_output, false);
    atomic_store(&header_count, 0);
    assert(send_avc(0x65));
    while (!inside_output) usleep(1000);
    for (unsigned i = 1; i < 24; ++i) assert(send_avc(0x65));
    assert(!send_avc(0x67) && g_rx_header.size == 5);
    assert(!send_avc(0x68) && g_rx_header.size == 10);
    assert(!send_avc(0x65));
    atomic_store(&block_output, false);
    while (remote_video_status().samples < 24) usleep(1000);
    /* The old IDRs in the FIFO must not dismiss a new request. */
    assert(atomic_load(&g_requested_epoch) != atomic_load(&g_accepted_epoch));
    g_session.stream_connection.feedback_sender_active = true;
    retry_keyframe(1000);
    retry_keyframe(1499);
    assert(requests == 1 && remote_video_status().idr_requests == 1);
    retry_keyframe(1500);
    assert(requests == 2);
    retry_keyframe(2000);
    retry_keyframe(2500);
    retry_keyframe(3000);
    assert(requests == 4);
    assert(send_avc(0x65) && !g_rx_header.size);
    while (atomic_load(&g_requested_epoch) != atomic_load(&g_accepted_epoch)) usleep(1000);
    retry_keyframe(3500);
    assert(requests == 4 && header_count == 1);
    atomic_store(&output_failures, 2);
    assert(send_avc(0x67));
    assert(send_avc(0x68));
    while (remote_video_status().errors < 2) usleep(1000);
    while (atomic_load(&g_requested_epoch) == atomic_load(&g_accepted_epoch)) usleep(1000);
    assert(send_avc(0x65));
    while (atomic_load(&g_requested_epoch) != atomic_load(&g_accepted_epoch)) usleep(1000);
    assert(header_count == 2 && remote_video_status().errors == 2);
    g_session.stream_connection.feedback_sender_active = false;
    recover();
    retry_keyframe(4000);
    assert(requests == 4);
    remote_stop();
}

static void check_blocked_output(Pair *p) {
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    connected(p);
    atomic_store(&block_output, true);
    atomic_store(&inside_output, false);
    assert(send_avc(0x65));
    while (!inside_output) usleep(1000);
    remote_stop();
    assert(g_releasing && g_queue && opened && !g_active);
    assert(remote_connect(p, (VideoQuality){0}) == OUTPUT_BUSY);
    assert(!strcmp(remote_video_status().failure, "Decoder closing"));
    remote_stop();
    assert(opened && g_queue);
    atomic_store(&block_output, false);
    unsigned ticks = 0;
    while (!remote_cleanup() && ++ticks < 3000) usleep(1000);
    assert(!g_releasing && !opened && !g_queue && !remote_cleanup());
    assert(remote_connect(p, (VideoQuality){0}) == WAIT);
    remote_stop();
}

int main(void) {
    alarm(30);
    assert(remote_init());
    Pair p = {.ip = "10.23.42.7", .account = {2,1}};
    assert(!remote_wake(&p));
    assert(remote_link(&p, 12345) && remote_poll(&p) == PAIRED);
    assert(p.key[0] == 5 && p.registration[0] == '1' && p.mac[5] == 6);
    remote_stop();
    assert(remote_wake(&p));
    assert(remote_connect(&p, (VideoQuality){0}) == VIDEO_FAIL);
    assert(remote_video_status().busy && !strcmp(remote_video_status().failure, "H.264 init"));
    allow_cpu = expect_cpu = true;
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT && cpu_open && remote_video_status().software);
    connected(&p);
    send_media();
    remote_stop();
    VideoStatus snapshot = remote_video_status();
    assert(snapshot.samples == 1 && snapshot.audio == 1 && !strcmp(snapshot.hardware, "MM_Open 9"));
    assert(!opened && !cpu_open && !g_queue);
    audio_frames = video_frames = 0;
    expect_cpu = false;
    allow_media = true;
    fail_start = true;
    assert(remote_connect(&p, (VideoQuality){0}) == IO_ERROR && !opened && !g_queue);
    fail_start = false;
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT && opened);
    assert(!remote_link(&p, 12345) && !remote_wake(&p));
    ChiakiEvent e = {.type = CHIAKI_EVENT_LOGIN_PIN_REQUEST};
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(&p) == LOGIN_PIN);
    e.login_pin_request.pin_incorrect = true;
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(&p) == BAD_LOGIN_PIN);
    remote_login("0429");
    assert(g_session.login_pin_size == 4 && !memcmp(g_session.login_pin, "0429", 4));
    e.type = CHIAKI_EVENT_CONNECTED;
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(&p) == LIVE);
    remote_pad(&(VidaaPad){.buttons=1, .rx=53, .l2=16});
    assert(g_session.controller_state.buttons == CHIAKI_CONTROLLER_BUTTON_CROSS);
    assert(g_session.controller_state.right_x == 53 && g_session.controller_state.l2_state == 16);
    send_media();
    atomic_store(&g_last_video, vidaa_time() - 6000);
    assert(remote_poll(&p) == VIDEO_FAIL);
    remote_stop();
    assert(!opened && !g_queue);
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT);
    e = (ChiakiEvent){.type = CHIAKI_EVENT_QUIT, .quit.reason = CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN};
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(&p) == REQUEST_FAILED);
    remote_stop();
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT);
    e.quit.reason = CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED;
    g_session.event_cb(&e, g_session.event_cb_user);
    assert(remote_poll(&p) == RP_REFUSED);
    remote_stop();
    low_profile = true;
    assert(remote_connect(&p, (VideoQuality){.resolution=2, .fps=1, .bitrate=3, .smoothing=2}) == WAIT);
    VideoStatus low = remote_video_status();
    assert(low.height == 360 && low.fps == 30 && low.mbps == 2 && low.delay == 0 && !low.software);
    remote_stop();
    low_profile = false;
    check_hevc(&p, false);
    check_hevc(&p, true);
    assert(remote_connect(&p, (VideoQuality){.codec=STREAM_CODEC_COUNT}) == IO_ERROR);
    expected_codec = CHIAKI_CODEC_H264;
    check_socket();
    check_events(&p);
    check_fallback(&p);
    check_feedback(&p);
    check_pacing(115, 60, 40);
    check_pacing(115, 100, 40);
    check_pacing(115, 120, 0);
    check_pacing(142, 120, 40);
    check_pacing(142, 150, 0);
    check_pacing(142, 200, 0);
    check_intervals(&p);
    check_recovery(&p);
    check_blocked_output(&p);
    puts("PASS: real libchiaki session init, Opus round-trip and threaded queues with synthetic console and output");
    return 0;
}
