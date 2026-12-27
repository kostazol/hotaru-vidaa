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

#define chiaki_session_start fake_start
#define chiaki_session_join fake_join
#define chiaki_discovery_wakeup fake_wake
#define chiaki_regist_start fake_registration
#define chiaki_regist_stop(r) ((void)(r))
#define chiaki_regist_fini(r) ((void)(r))
#include "remote.c"

static atomic_int audio_frames, video_frames;
static bool opened, allow_media;
static bool allow_cpu, cpu_open;
bool software_open(void) { return cpu_open = allow_cpu; }
void software_close(void) { assert(cpu_open); cpu_open = false; }
int software_decode(const uint8_t *buf, size_t n) {
    assert(cpu_open && n == 5 && buf[4] == 0x65);
    atomic_fetch_add(&video_frames, 1);
    return 1;
}
bool media_busy(void) { return !allow_media; }
const char *media_error(void) { return allow_media ? "" : "MM_Open 9"; }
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
bool media_video(const uint8_t *buf, size_t n, uint32_t arrival) {
    (void)arrival;
    assert(opened);
    if (expected_codec == CHIAKI_CODEC_H264) assert(n == 5 && buf[3] == 1 && buf[4] == 0x65);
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
    g_session.audio_sink.header_cb(&header, NULL);
    g_session.audio_sink.frame_cb(data, n, NULL);
    memset(data, 0, sizeof data);
    opus_encoder_destroy(encoder);
    uint8_t unit[] = {0,0,0,1,0x65};
    assert(g_session.video_sample_cb(unit, sizeof unit, 0, false, NULL));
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
    assert(!has_picture(picture, 5, true, NULL));
    assert(has_picture((uint8_t[]){0,0,1,2,1}, 5, true, NULL));
    assert(!has_picture((uint8_t[]){0,0,1,0x44,1}, 5, true, NULL));
    assert(g_session.video_sample_cb(header, sizeof header, 0, false, NULL));
    assert(!remote_video_status().received);
    assert(g_session.video_sample_cb(picture, sizeof picture, 2, true, NULL));
    ChiakiEvent e = {.type=CHIAKI_EVENT_VIDEO_FEC_FAILURE, .video_fec_failure.idr_request_sent=true};
    g_session.event_cb(&e, NULL);
    for (int i = 0; i < 500 && video_frames < 2; ++i) usleep(10000);
    VideoStatus status = remote_video_status();
    assert(video_frames == 2 && status.received == 1 && status.lost == 2 && status.repaired == 1);
    assert(status.kib == 1 && status.fec_failures == 1 && status.idr_pending == 1);
    assert(status.codec == quality.codec && status.stream == (hdr ? VIDEO_MAIN10 : VIDEO_HEVC));
    uint8_t avc[] = {0,0,1,0x67,0x64};
    assert(!g_session.video_sample_cb(avc, sizeof avc, 0, false, NULL));
    assert(remote_poll(p) == VIDEO_FAIL && !strcmp(remote_video_status().failure, "codec mismatch"));
    remote_stop();
    assert(!opened && !cpu_open && !g_queue && remote_video_status().stream == VIDEO_AVC);
}

int main(void) {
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
    g_session.event_cb(&e, NULL);
    assert(remote_poll(&p) == LOGIN_PIN);
    e.login_pin_request.pin_incorrect = true;
    g_session.event_cb(&e, NULL);
    assert(remote_poll(&p) == BAD_LOGIN_PIN);
    remote_login("0429");
    assert(g_session.login_pin_size == 4 && !memcmp(g_session.login_pin, "0429", 4));
    e.type = CHIAKI_EVENT_CONNECTED;
    g_session.event_cb(&e, NULL);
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
    g_session.event_cb(&e, NULL);
    assert(remote_poll(&p) == REQUEST_FAILED);
    remote_stop();
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT);
    e.quit.reason = CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED;
    g_session.event_cb(&e, NULL);
    assert(remote_poll(&p) == DISCONNECTED);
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
    puts("PASS: real libchiaki session init, Opus round-trip and threaded queues with synthetic console and output");
    return 0;
}
