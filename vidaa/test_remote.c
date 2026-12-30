/* Exercise the real VIDAA media adapter with a fake C boundary. The separate
 * test_core_bridge runs the actual Chiaki-ng Core library. No console access. */
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <stdatomic.h>
#include <string.h>
#include <opus/opus.h>
#include "core_bridge.h"

static CoreCallbacks net;
static void *net_token;
static CoreStats stats;
static VidaaPad input;
static char last_pin[5];
static unsigned requests, rests;
static bool fail_start, expect_cpu, low_profile;
static unsigned expected_codec = STREAM_AVC;
static atomic_bool block_join, joining;

bool core_init(void) { return true; }
void core_set_data_dir(const char *dir) { (void)dir; }
void core_set_ps4(bool ps4) { (void)ps4; }
static unsigned imports;
static bool import_failed;
bool core_migrate_pair(const char *dir, const Pair *p) {
    assert(dir && *dir && p);
    ++imports;
    return !import_failed;
}
size_t core_list_consoles(const char *dir, CoreConsoleEntry *out, size_t max) { (void)dir; (void)out; (void)max; return 0; }
bool core_update_console_address(const Pair *p, bool ps4) { (void)p; (void)ps4; return true; }
bool core_sign_out_all(const char *dir) { (void)dir; return true; }
bool core_has_psn_session(const char *dir) { (void)dir; return false; }
bool core_remove_console(const char *dir, const uint8_t a[8], const uint8_t m[6]) { (void)dir; (void)a; (void)m; return true; }
static unsigned mock_user_count;
static CoreUserEntry mock_users[4];
size_t core_list_users(const char *dir, CoreUserEntry *out, size_t max) {
    (void)dir;
    size_t n = mock_user_count < max ? mock_user_count : max;
    for (size_t i = 0; i < n; ++i) out[i] = mock_users[i];
    return n;
}
bool core_save_home_user(const char *dir, const uint8_t a[8], const char *name) {
    (void)dir; (void)a; (void)name; return true;
}
static unsigned seat_pins;
void core_seat_pin(unsigned seat, const char *pin) {
    assert(seat == 1 && !strcmp(pin, "0429"));
    ++seat_pins;
}
bool core_psn_qr_start(void) { return false; }
CoreQrStep core_psn_qr_poll(CoreQrStatus *out) { if (out) memset(out, 0, sizeof *out); return CORE_QR_IDLE; }
void core_psn_qr_cancel(void) {}
static Result pairing_error;
bool core_pair_start(const Pair *p, uint32_t pin, const CoreCallbacks *cb, void *token) {
    assert(pin == 12345 && p->account[0] == 2 && p->account[1] == 1);
    if (pairing_error) {
        cb->event(pairing_error, 0, token);
        return true;
    }
    Pair result = *p;
    memcpy(result.registration, "1234", 5);
    result.key[0] = 5;
    memcpy(result.mac, (uint8_t[]){1,2,3,4,5,6}, 6);
    cb->paired(&result, token);
    return true;
}
bool core_wake(const Pair *p) { return !memcmp(p->registration, "1234", 4); }
Result core_start(const Pair *p, unsigned h, unsigned fps, unsigned mbps,
                  unsigned codec, const CoreCallbacks *cb, void *token) {
    assert(p && codec == expected_codec);
    assert(h == (codec ? 1080 : low_profile ? 360 : expect_cpu ? 540 : 720));
    assert(fps == (low_profile || expect_cpu ? 30 : 60));
    assert(mbps == (codec ? 12 : low_profile ? 2 : expect_cpu ? 5 : 10));
    net = *cb; net_token = token;
    stats = (CoreStats){.available=true,.connecting=true};
    return fail_start ? IO_ERROR : WAIT;
}
static unsigned wan_starts;
Result core_start_wan(const Pair *p, unsigned height, unsigned fps, unsigned mbps,
                      unsigned codec, const CoreCallbacks *cb, void *token) {
    ++wan_starts;
    return core_start(p, height, fps, mbps, codec, cb, token);
}
bool core_wan_ready(const char *dir, const uint8_t a[8], const uint8_t m[6]) {
    (void)dir; (void)a; (void)m; return true;
}
Result core_rest_start(const Pair *p, const CoreCallbacks *cb, void *token) {
    assert(p && cb);
    net = *cb; net_token = token;
    stats = (CoreStats){.available=true,.connecting=true};
    return fail_start ? IO_ERROR : WAIT;
}
static unsigned seat_adds, seat_removes;
static bool refuse_during_add, busy_during_remove;
static uint8_t seat_account[VIDAA_MAX_PADS];
static VidaaPad seat_inputs[VIDAA_MAX_PADS];
void core_input_seat(unsigned seat, const VidaaPad *p) {
    if (seat == 0) input = *p;
    if (seat < VIDAA_MAX_PADS) seat_inputs[seat] = *p;
}
bool core_seat_add(unsigned seat, bool dualsense, const uint8_t *account) {
    (void)dualsense;
    if (seat == 0 || seat >= VIDAA_MAX_PADS) return false;
    ++seat_adds;
    seat_account[seat] = account ? account[0] : 0;
    if (refuse_during_add) net.seat_event(seat, false, 1, net_token);
    return true;
}
bool core_seat_remove(unsigned seat) {
    if (seat == 0 || seat >= VIDAA_MAX_PADS) return false;
    ++seat_removes;
    return !busy_during_remove;
}
unsigned core_seat_count(void) { return 1 + (seat_adds > seat_removes ? seat_adds - seat_removes : 0); }
static bool mock_extra_connected[VIDAA_MAX_PADS];
static VidaaPad mock_extra_pad[VIDAA_MAX_PADS];
bool pad_slot_poll(unsigned slot, VidaaPad *out) {
    if (slot >= VIDAA_MAX_PADS || !mock_extra_connected[slot]) return false;
    if (out) *out = mock_extra_pad[slot];
    return true;
}
bool pad_slot_is_dualsense(unsigned slot) { return slot < VIDAA_MAX_PADS && mock_extra_connected[slot]; }
void pad_slot_rumble(unsigned slot, uint8_t l, uint8_t r) { (void)slot; (void)l; (void)r; }
void core_pin(const char *p) { memcpy(last_pin,p,4); last_pin[4] = 0; }
static unsigned presented_calls, rejected_calls;
static int video_events[32];
static unsigned event_count;
bool core_request_idr(void) { ++requests; ++stats.keyframes; return true; }
void core_video_presented(void) {
    if (event_count < 32) video_events[event_count++] = -1;
    ++presented_calls;
}
void core_video_rejected(uint16_t frame, int cause) {
    assert(cause == -1);
    if (event_count < 32) video_events[event_count++] = frame;
    ++rejected_calls;
}
bool core_rest(void) { ++rests; return true; }
static unsigned home_requests;
bool core_go_home(void) { ++home_requests; return true; }
bool core_connecting(void) { return stats.connecting; }
CoreStats core_stats(void) { return stats; }
static unsigned disabled_metrics;
void core_disable_lan_metrics(void) { ++disabled_metrics; }
void core_stop(void) {
    joining = true;
    while (block_join) usleep(1000);
    joining = false;
}
#include "remote.c"
static LanlogState test_logging;
LanlogState lanlog_state(void) { return test_logging; }
static bool trace_enabled;
void lanlog_capture(bool enable) { trace_enabled = enable; }
void lanlog_capture_end(uint32_t now) { (void)now; trace_enabled = false; }
void lanlog_video(uint32_t ms, unsigned kind, uint16_t frame, uint32_t detail) {
    (void)ms; (void)kind; (void)frame; (void)detail;
}

static void stop_and_drain(void) {
    remote_stop();
    for (unsigned i = 0; remote_closing() && i < 3000; ++i) {
        if (remote_cleanup()) break;
        usleep(1000);
    }
    assert(!remote_closing());
}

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
const char *media_error(void) { return output_error ? "MM_Event 2" : allow_media ? "" : "MM_Open 9"; }
bool media_open_audio(void) { assert(cpu_open && !opened); return opened = true; }
static atomic_uint mock_shown;
unsigned media_shown(void) { return atomic_load(&mock_shown); }
bool media_open(unsigned w, unsigned h, unsigned fps, bool hevc) {
    assert(hevc == (expected_codec != STREAM_AVC));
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
    if (expected_codec == STREAM_AVC) {
        if (picture) assert(n == 5 && buf[4] == 0x65);
        else assert(buf[4] == 0x67 && (n == 5 || (n == 10 && buf[9] == 0x68)));
    }
    else if (n == 14) assert(buf[3] == 0x40 && buf[10] == 0x42 && buf[13] == (expected_codec == STREAM_HDR ? 2 : 1));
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
    CoreAudioFormat header = {.channels = 2, .rate = 48000, .frames = 480};
    net.format(header, net_token);
    assert(net.audio(data, n, net_token));
    memset(data, 0, sizeof data);
    opus_encoder_destroy(encoder);
    uint8_t unit[] = {0,0,0,1,0x65};
    assert(net.video(unit, sizeof unit, 0, false, 1, net_token));
    unit[4] = 0;
    for (int i = 0; i < 500 && (!audio_frames || !video_frames); ++i) usleep(10000);
    assert(audio_frames == 1 && video_frames == 1);
}

static void check_pacing(unsigned stall, unsigned delay, unsigned expected_resets) {
    VidaaPacer pacer = {0};
    double period = 1000.0 / 60;
    unsigned previous = 0, resets = 0;
    for (unsigned i = 0; i < 3600; ++i) {
        unsigned sent = i * 1000 / 60;
        unsigned phase = sent % 500;
        unsigned arrival = phase < stall ? sent - phase + stall : sent;
        unsigned before = pacer.restarts;
        unsigned due = (unsigned)vidaa_pacer_schedule(&pacer, arrival + 1, period, delay, false) - 1;
        /* Starting inside a burst allows one frame of phase correction
         * while the VIDAA scheduler learns the arrival timeline. */
        assert(due >= arrival && due - arrival <= delay + period);
        if (i >= 2400) {
            assert(due - arrival <= delay);
            resets += pacer.restarts - before;
            if (!expected_resets) assert(due - previous >= 16 && due - previous <= 17);
        }
        previous = due;
    }
    assert(resets == expected_resets);
}

static void check_vidaa_pacer(void) {
    /* A 60 Hz session may carry 60000/1001 video. Use the same millisecond
     * quantisation as feeder_push and verify the actual scheduling lead. */
    for (unsigned automatic = 0; automatic <= 1; ++automatic) {
        unsigned cap = automatic ? 200 : 120;
        VidaaPacer smooth = {0}, bunched = {0};
        for (unsigned i = 0; i < 36000; ++i) {
            double arrival = (i * 1001u / 60u) + 1.0;
            double due = vidaa_pacer_schedule(&smooth, arrival, 1000.0/60, cap, automatic);
            if (i >= 7200) {
                double floor_ms = automatic ? VIDAA_PACER_FLOOR : 0.85 * cap;
                assert(due - arrival >= floor_ms - 1.5 && due - arrival <= floor_ms + 1.5);
            }
            unsigned phase = i % 1800;
            unsigned f = phase >= 900 && phase < 906 ? i + 906 - phase : i;
            double delayed = (f * 1001u / 60u) + 1.0;
            vidaa_pacer_schedule(&bunched, delayed, 1000.0/60, cap, automatic);
        }
        assert(!smooth.restarts && !bunched.restarts);
    }
    VidaaPacer short_delay = {0}, auto_delay = {0};
    double previous = 0;
    for (unsigned i = 0; i < 1800; ++i) {
        double period = 1000.0 / 60;
        double arrival = i * period + 1;
        if (i % 24 < 6) arrival = (i - i % 24 + 6) * period + 1;
        double due = vidaa_pacer_schedule(&auto_delay, arrival, period, 200, true);
        vidaa_pacer_schedule(&short_delay, arrival, period, 60, false);
        assert(due >= arrival && due <= arrival + 200 + period + 0.01 && due >= previous);
        previous = due;
    }
    assert(short_delay.restarts > 30 && auto_delay.restarts < short_delay.restarts / 4);
    double later = previous + 250;
    unsigned restarts = auto_delay.restarts;
    assert(vidaa_pacer_schedule(&auto_delay, later, 1000.0 / 60, 200, true) >= later);
    assert(auto_delay.restarts == restarts + 1 && auto_delay.reserve <= 200);

    /* Recorded TV pattern: 60 fps, a 100 ms delivery burst every 30 s for
     * 6 minutes. After learning the burst, Auto must not decay back below
     * it and stall on every later burst. */
    VidaaPacer burst = {0};
    double period = 1000.0 / 60;
    unsigned late_restarts = 0;
    for (unsigned i = 0; i < 60 * 360; ++i) {
        double arrival = i * period + 1;
        unsigned phase = i % 1800;
        if (phase >= 900 && phase < 906) arrival = (i - phase + 906) * period + 1;
        unsigned before = burst.restarts;
        double due = vidaa_pacer_schedule(&burst, arrival, period, 200, true);
        assert(due >= arrival && due <= arrival + 200 + period + 0.01);
        if (i >= 60 * 90) late_restarts += burst.restarts - before;
    }
    assert(late_restarts == 0 && burst.envelope >= 90 && burst.reserve >= 90);

    /* Sparse 100 ms bursts every 90 s: Auto must still measure the real
     * burst depth (max_lead - min_lead) even after a post-burst clamp and
     * must not decay back to 60 ms. */
    VidaaPacer sparse = {0};
    unsigned sparse_late = 0;
    for (unsigned i = 0; i < 60 * 600; ++i) {
        double a = i * period + 1;
        unsigned phase = i % 5400;
        if (phase >= 2700 && phase < 2706) a = (i - phase + 2706) * period + 1;
        unsigned before = sparse.restarts;
        double due = vidaa_pacer_schedule(&sparse, a, period, 200, true);
        assert(due >= a && due <= a + 200 + period + 0.01);
        if (i >= 60 * 90) sparse_late += sparse.restarts - before;
    }
    assert(sparse_late == 0 && sparse.envelope >= 90 && sparse.reserve >= 90 &&
           sparse.next - (60 * 600 - 1) * period - 1 <= 150);

    /* A smooth zero-jitter line must glide down to the 60 ms floor and stay
     * there without mistaking its own clock slew for a network burst. */
    VidaaPacer clean = {0};
    for (unsigned i = 0; i < 60 * 120; ++i) {
        double a = i * period + 1;
        double due = vidaa_pacer_schedule(&clean, a, period, 200, true);
        if (i >= 60 * 45) assert(due - a >= 59.5 && due - a <= 62.5);
    }
    assert(clean.restarts == 0 && clean.reserve <= 62.0 && clean.envelope <= 30.5);

    /* An isolated 1.8 s dropout cannot be buffered: it restarts the clock
     * once without inflating the reserve to the cap. */
    VidaaPacer drop = {0};
    double arrival = 1, reserve = 0;
    for (unsigned i = 0; i < 600; ++i, arrival += period) vidaa_pacer_schedule(&drop, arrival, period, 200, true);
    reserve = drop.reserve;
    arrival += 1800;
    vidaa_pacer_schedule(&drop, arrival, period, 200, true);
    assert(drop.outages == 1 && drop.restarts == 1 && drop.reserve == reserve);
}

static void check_audio_clock(void) {
    AudioClock clock = {.frames=480, .rate=48000};
    assert(audio_due(&clock, 490, 490, 120, 120, 45) == 565 && clock.next == 620);
    /* A delayed 10 ms block at 615, with PCM due to empty at 620. */
    assert(audio_due(&clock, 615, 615, 120, 120, 5) == 615 && clock.next == 630);
    assert(audio_due(&clock, 615, 615, 120, 120, 15) == 615 && clock.next == 640);
    /* The next 10 ms block is ready after a burst. The old scheduler
     * waited 10 ms with just 10 ms left in ALSA. A small wakeup slip then
     * underruns. Refill now, preserving the original sample timeline. */
    assert(audio_due(&clock, 620, 620, 120, 120, 10) == 620 && clock.next == 650);
    assert(audio_due(&clock, 620, 620, 120, 120, 20) == 620 && clock.next == 660);
    assert(audio_due(&clock, 620, 620, 120, 120, 30) == 630 && clock.next == 670);
    assert(audio_due(&clock, 700, 700, 120, 120, 0) == 820);
    assert(audio_due(&clock, 710, 710, 120, 120, -1) == 710);
    assert(audio_due(&clock, 720, 720, 0, 0, 30) == 720);
    assert(audio_due(&clock, UINT32_MAX - 5, UINT32_MAX - 5, 60, 60, 10) == 44);
    assert(clock.next == 64);
    clock = (AudioClock){.frames=120, .rate=48000};
    for (unsigned i = 0; i < 4; ++i) audio_due(&clock, 100 + 3*i, 100 + 3*i, 60, 60, 0);
    assert(clock.next == 170);
    /* A higher cap must not move an already scheduled block, even if the
     * next packet in a batch has the very same arrival timestamp. */
    clock = (AudioClock){.frames=480, .rate=48000};
    assert(audio_due(&clock, 100, 100, 100, 100, 0) == 200);
    assert(audio_due(&clock, 100, 100, 100, 150, 10) == 200);
    assert(audio_due(&clock, 100, 100, 104, 200, 10) == 211);
    assert(audio_due(&clock, 110, 110, 60, 60, 10) == 160);
}

static void connected(Pair *p) {
    stats.connecting = false;
    net.event(LIVE, 0, net_token);
    assert(remote_poll(p) == LIVE);
}
static bool send_avc(uint8_t kind) {
    uint8_t bytes[] = {0,0,0,1,kind};
    ++stats.video_units;
    return net.video(bytes, sizeof bytes, 0, false, (uint16_t)stats.video_units, net_token);
}
static void check_codec(Pair *p, unsigned codec) {
    expected_codec = codec;
    VideoQuality quality = {.resolution=1,.bitrate=7,.codec=(uint8_t)codec,.smoothing=2};
    allow_media = false;
    assert(remote_connect(p, quality) == VIDEO_FAIL && !opened && !cpu_open);
    allow_media = true;
    assert(remote_connect(p, quality) == WAIT && opened);
    connected(p);
    uint8_t header[] = {0,0,1,0x40,1,0x0c,0,0,0,1,0x42,1,1,codec == STREAM_HDR ? 2 : 1};
    uint8_t picture[1010] = {0,0,0,1,0x26,1,0x80};
    assert(net.video(header, sizeof header, 0, false, 17, net_token));
    assert(net.video(picture, sizeof picture, 2, true, 17, net_token));
    net.gap(net_token);
    for (unsigned i=0; i<2000 && remote_video_status().samples<2; ++i) usleep(1000);
    assert(remote_video_status().samples == 2 && remote_video_status().lost == 2 && remote_video_status().repaired == 1);
    assert(remote_video_status().fec_failures == 1);
    stop_and_drain();
}
static void check_cancel_and_media(Pair *p) {
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    connected(p);
    void *first = net_token;
    net.blocked(true, first);
    atomic_store(&g_last_video, vidaa_time()-6000);
    assert(remote_display_blocked() && remote_poll(p)==WAIT);
    net.blocked(false, first);
    assert(!remote_display_blocked());
    net.event(LOGIN_PIN,0,first);
    assert(remote_poll(p)==LOGIN_PIN);
    remote_login("0429");
    assert(!strcmp(last_pin,"0429"));
    net.event(LIVE,0,first);
    assert(remote_poll(p)==LIVE);
    remote_pad(&(VidaaPad){.buttons=1,.rx=53,.l2=16}, false);
    assert(input.buttons==1 && input.rx==53 && input.l2==16);
    audio_frames=video_frames=0;
    send_media();
    stats.connecting=true;
    atomic_store(&g_last_video, vidaa_time()-6000);
    assert(remote_poll(p)==WAIT);
    stats.connecting=false;
    assert(remote_poll(p)==VIDEO_FAIL);
    block_join=true;
    remote_stop();
    while(!joining) usleep(1000);
    assert(remote_closing() && remote_connect(p,(VideoQuality){0})==OUTPUT_BUSY && opened);
    block_join=false;
    stop_and_drain();
    assert(!opened && !g_queue);
    assert(remote_connect(p,(VideoQuality){.smoothing=2})==WAIT);
    net.blocked(true,first);
    assert(!remote_display_blocked());
    connected(p);
    remote_set_delay(AUTO_DELAY_COMMAND);
    assert(remote_video_status().automatic && remote_video_status().delay_ms==150);
    remote_set_delay(100);
    uint32_t first_rx = vidaa_time() - 500;
    assert(pace(first_rx) == first_rx + 100);
    remote_set_delay(150);
    assert(!remote_video_status().automatic && remote_video_status().delay_ms==100);
    assert(pace(first_rx + 17) == first_rx + 116);
    remote_set_delay(AUTO_DELAY_COMMAND);
    assert(remote_video_status().automatic && remote_video_status().delay_ms==100);
    assert(pace(first_rx + 33) == first_rx + 133);
    remote_set_delay(0);
    assert(!remote_video_status().automatic && remote_video_status().delay_ms==0);
    stats.video_units=128;
    assert(send_avc(0x65));
    for (unsigned i=0;i<2000 && remote_video_status().samples<1;++i) usleep(1000);
    stats.rx = (RxMetrics){.flags=RX_ENABLED|RX_ATTACHED|RX_NANO|RX_OVERFLOW,
        .video_read_us=124321, .video_read50=2, .video_read100=1,
        .total_drops=7, .drops=3, .ingress_us=101350, .read_us=102341};
    close_window(g_window_start+1000,false);
    VideoStatus windowed = remote_video_status();
    assert(windowed.drops_known && windowed.socket_drops == 7 && windowed.window.drops == 3);
    assert(windowed.window.packet_gap_ms == 124 && windowed.window.packet_gap50 == 2 &&
           windowed.window.packet_gap100 == 1 && windowed.window.rx.ingress_us == 101350);
    assert(remote_video_status().window.rx.read_us == 102341);
    assert(remote_video_status().window.frames==1 && remote_video_status().window.packets==129);
    assert(remote_rest() && rests==1);
    stop_and_drain();
}
static void check_lan_metrics(Pair *p) {
    unsigned before = disabled_metrics;
    test_logging = LOG_CONNECTING;
    assert(remote_connect(p, (VideoQuality){.smoothing=QUALITY_AUTO}) == WAIT && net.measure_lan);
    connected(p);
    test_logging = LOG_ACTIVE;
    assert(remote_poll(p)==WAIT && disabled_metrics==before);
    test_logging = LOG_CONNECTING;
    assert(remote_poll(p)==WAIT && disabled_metrics==before);
    test_logging = LOG_ACTIVE;
    assert(remote_poll(p)==WAIT && disabled_metrics==before);
    test_logging = LOG_FAILED;
    assert(remote_poll(p)==WAIT && disabled_metrics==before+1);
    assert(remote_poll(p)==WAIT && disabled_metrics==before+1);
    stop_and_drain();
    test_logging = LOG_OFF;
}

static void check_audio_reserve(Pair *p) {
    unsigned before = disabled_metrics;
    test_logging = LOG_ACTIVE;
    assert(remote_connect(p, (VideoQuality){.smoothing=QUALITY_AUTO}) == WAIT && net.measure_lan);
    assert(trace_enabled && net.trace == lanlog_video);
    stats.recovery.dependency_rejections = 35;
    stats.rx_present = true;
    stats.rx_received = 4321;
    test_logging = LOG_OFF;
    connected(p);
    assert(disabled_metrics==before+1);
    assert(g_video.recovery.dependency_rejections==35 && g_video.core.rx_received==4321);
    /* No queued media in this fixture. Exercise the PCM path directly. */
    CoreAudioFormat header = {.channels=2, .rate=48000, .frames=480, .raw_pcm=true};
    int16_t block[480 * 2] = {0};
    uint32_t now = vidaa_time();
    play_audio(VIDAA_AUDIO_HEADER, (uint8_t *)&header, sizeof header, now);
    g_audio_clock = (AudioClock){.rate=48000,.frames=480,.started=true,.limit=200,.delay=180,.next=now+10};
    atomic_store(&g_av_delay, 60);
    /* The video reserve fell abruptly, but this block is still on the
     * running audio timeline. Do not cut it and restart the clock. */
    play_audio(VIDAA_AUDIO_FRAME, (uint8_t *)block, sizeof block, now-140);
    assert(g_video.audio == 1 && g_video.audio_skips == 0 && g_audio_clock.delay == 179);
    play_audio(VIDAA_AUDIO_FRAME, (uint8_t *)block, sizeof block, vidaa_time()-270);
    assert(g_video.audio == 1 && g_video.audio_skips == 1 && !g_audio_clock.started);
    g_audio_clock = (AudioClock){.rate=48000,.frames=480,.started=true,.limit=200,.delay=180,.next=vidaa_time()+10};
    remote_set_delay(60);
    play_audio(VIDAA_AUDIO_FRAME, (uint8_t *)block, sizeof block, vidaa_time()-140);
    assert(g_video.audio == 1 && g_video.audio_skips == 2);
    stop_and_drain();
    assert(!trace_enabled);
}

static void check_seat_feedback(void) {
    /* Seat 1 is waiting for its PIN. Exercise the primary and seat 2
     * through the same callbacks without touching the pending seat. */
    assert(net.seat_haptics && net.seat_rumble && net.seat_triggers && net.trigger_intensity &&
           net.seat_lightbar && net.seat_player_leds);
    assert(dualsense_status_slot(0).trigger_level == DS_LEVEL_STRONG);
    net.trigger_intensity(DS_LEVEL_MEDIUM, net_token);
    net.trigger_intensity(DS_LEVEL_OFF, &net);
    for (unsigned i = 0; i < VIDAA_MAX_PADS; ++i)
        assert(dualsense_status_slot(i).trigger_level == DS_LEVEL_MEDIUM);
    const uint8_t primary[] = {0, 64, 0, 0}, extra[] = {0, 32, 0, 0};
    const TriggerEffects effects = {.left = {0x21, 3, 4}, .right = {5}};
    DualSenseStatus before[3];
    for (unsigned i = 0; i < 3; ++i) before[i] = dualsense_status_slot(i);
    for (unsigned i = 0; i < HAPTIC_FRAMES; ++i) {
        net.seat_haptics(0, primary, sizeof primary, net_token);
        net.seat_haptics(2, extra, sizeof extra, net_token);
    }
    assert(g_rumble.left == 128 && g_rumble.right == 128);
    assert(g_extra_seats[1].left == 64 && g_extra_seats[1].right == 64);
    for (unsigned i = 0; i < 3; i += 2) {
        net.seat_triggers(i, &effects, net_token);
        net.seat_lightbar(i, 20, 40, 60, net_token);
        net.seat_player_leds(i, i + 1, net_token);
    }
    net.seat_haptics(0, extra, sizeof extra, &net);
    net.seat_triggers(2, &effects, &net);
    for (unsigned i = 0; i < 3; ++i) {
        const DualSenseStatus after = dualsense_status_slot(i);
        assert(after.effects_received == before[i].effects_received + (i != 1));
        assert(after.haptics_received == before[i].haptics_received + (i != 1 ? HAPTIC_FRAMES : 0));
    }
    net.seat_rumble(0, 20, 30, net_token);
    net.seat_rumble(2, 40, 50, net_token);
    net.seat_rumble(0, 0, 0, &net);
    assert(g_rumble.left == 20 && g_rumble.right == 30);
    assert(g_extra_seats[1].left == 40 && g_extra_seats[1].right == 50);
    net.seat_rumble(0, 0, 0, net_token);
    assert(!g_rumble.left && !g_rumble.right && g_extra_seats[1].right == 50);
    net.seat_rumble(2, 0, 0, net_token);
}

static void check_extra_seats(Pair *p) {
    assert(!remote_go_home());
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    assert(!remote_go_home());
    connected(p);
    assert(remote_go_home() && home_requests == 1);
    VidaaPad held = {.buttons=VIDAA_PAD_TOUCH | 1, .touch_down=true, .touch_x=53, .r2=220};
    mock_extra_connected[1] = true;
    mock_extra_pad[1] = held;
    remote_pad(NULL, false);
    assert(!seat_adds && !remote_seat_needs_account());
    remote_pad(&held, false);
    assert(!seat_adds && remote_seat_needs_account());
    assert(remote_video_status().seats.missing == 2);
    mock_extra_connected[1] = false;
    remote_pad(&held, false);
    assert(!remote_seat_needs_account());
    assert(!remote_video_status().seats.missing);
    mock_user_count = 3;
    memcpy(mock_users[0].account, p->account, 8);
    mock_users[1].account[0] = 3;
    mock_users[2].account[0] = 4;
    mock_extra_connected[1] = true;
    refuse_during_add = true;
    remote_pad(&held, false);
    assert(seat_adds == 1 && !g_extra_seats[0].active && g_extra_seats[0].retry_at);
    assert(remote_video_status().seats.refused == 1);
    refuse_during_add = false;
    mock_extra_connected[1] = false;
    remote_pad(&held, false);
    mock_extra_connected[1] = mock_extra_connected[2] = true;
    mock_extra_pad[2] = held;
    remote_pad(&held, false);
    assert(seat_adds == 3 && seat_account[1] == 3 && seat_account[2] == 4);
    assert(!remote_select_second(p->account));
    assert(!remote_select_second(mock_users[2].account));
    assert(remote_select_second(mock_users[1].account));
    assert(g_extra_seats[0].active && !seat_removes);
    net.seat_event(1, false, -1, net_token);
    net.seat_event(2, true, 0, net_token);
    check_seat_feedback();
    bool rejected;
    assert(remote_seat_passcode_needed(&rejected) == 1 && !rejected);
    remote_seat_login(1, "0429");
    assert(seat_pins == 1 && !remote_seat_passcode_needed(NULL));
    net.seat_event(1, false, -2, net_token);
    assert(remote_seat_passcode_needed(&rejected) == 1 && rejected);
    remote_pad(&held, false);
    assert(!seat_inputs[1].buttons && seat_inputs[2].buttons == held.buttons);
    VideoStatus snapshot = remote_video_status();
    assert(snapshot.seats.joined == 5 && snapshot.seats.pin == 2 && snapshot.seats.refused == 1);
    assert(snapshot.seats.inputs[0] == 1 && !snapshot.seats.inputs[1] && snapshot.seats.inputs[2] == 1);
    remote_pad(&held, false);
    assert(remote_video_status().seats.inputs[2] == 1);
    busy_during_remove = true;
    remote_seat_cancel(1);
    busy_during_remove = false;
    net.seat_event(1, false, 0, net_token);
    net.seat_event(1, false, -1, net_token);
    remote_pad(&held, true);
    assert(seat_removes == 2 && !remote_seat_passcode_needed(NULL));
    assert(!remote_video_status().seats.pin && remote_video_status().seats.refused == 1);
    assert(input.buttons == 1 && !input.touch_down && !input.touch_x && input.r2 == 220);
    assert(seat_inputs[2].buttons == 1 && !seat_inputs[2].touch_down && !seat_inputs[2].touch_x);
    remote_pad(NULL, false);
    assert(!input.buttons && !input.r2 && !seat_inputs[2].buttons && !seat_inputs[2].r2);
    remote_pad(&held, false);
    assert(seat_inputs[2].touch_down && seat_inputs[2].r2 == 220);
    assert(seat_adds == 3 && g_extra_seats[0].cancelled && !g_extra_seats[0].retry_at);
    mock_extra_connected[1] = false;
    remote_pad(&held, false);
    mock_extra_connected[1] = true;
    remote_pad(&held, false);
    assert(seat_adds == 4 && seat_account[1] == 3);
    mock_extra_connected[1] = mock_extra_connected[2] = false;
    remote_pad(&held, false);
    assert(seat_removes == 4);
    assert(remote_select_second(mock_users[2].account));
    mock_extra_connected[1] = true;
    remote_pad(&held, false);
    assert(seat_adds == 5 && seat_account[1] == 4);
    assert(remote_select_second(NULL));
    remote_pad(&held, false);
    assert(seat_adds == 6 && seat_account[1] == 3);
    mock_extra_connected[1] = false;
    remote_pad(&held, false);
    assert(remote_video_status().seats.joined == 1);
    /* A profile switch with an already connected controller must not
     * rejoin the prior player until a fresh press on that controller. */
    remote_wait_for_extra_input();
    mock_extra_connected[1] = true;
    mock_extra_pad[1] = held;
    remote_pad(&held, false);
    assert(seat_adds == 6);
    mock_extra_pad[1] = (VidaaPad){.rx=25,.motion=true};
    remote_pad(&held, false);
    assert(seat_adds == 6);
    mock_extra_pad[1] = held;
    remote_pad(&held, false);
    assert(seat_adds == 7);
    net.seat_event(1, true, 0, net_token);
    remote_pad(&held, false);
    assert(seat_inputs[1].buttons);
    unsigned removes = seat_removes;
    stop_and_drain();
    assert(!remote_go_home() && home_requests == 1);
    assert(seat_removes == removes+1 && !seat_inputs[1].buttons && !input.buttons);
    mock_extra_connected[1] = false;
    mock_user_count = 0;
    /* PS4 joins by controller number and never borrows a saved PSN account. */
    remote_set_ps4(true);
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    connected(p);
    for (unsigned i = 1; i < VIDAA_MAX_PADS; ++i) {
        mock_extra_connected[i] = true;
        mock_extra_pad[i] = (VidaaPad){.r2 = i};
    }
    remote_pad(&held, false);
    assert(seat_adds == 10 && !remote_seat_needs_account());
    assert(!remote_video_status().seats.refused && !remote_video_status().seats.inputs[2]);
    for (unsigned i = 1; i < VIDAA_MAX_PADS; ++i) {
        assert(!seat_account[i]);
        net.seat_event(i, true, 0, net_token);
    }
    remote_pad(&held, false);
    for (unsigned i = 1; i < VIDAA_MAX_PADS; ++i) assert(seat_inputs[i].r2 == i);
    assert(remote_video_status().seats.joined == 15);
    remote_pad(NULL, true);
    for (unsigned i = 1; i < VIDAA_MAX_PADS; ++i) {
        assert(!seat_inputs[i].r2);
        mock_extra_connected[i] = false;
    }
    removes = seat_removes;
    stop_and_drain();
    assert(seat_removes == removes+3);
    remote_set_ps4(false);
}

static void check_feedback_order(Pair *p) {
    assert(remote_connect(p, (VideoQuality){.smoothing=2}) == WAIT);
    connected(p);
    event_count = 0;
    stats.video_units = 65533;
    assert(send_avc(0x65));
    for (unsigned i=0; i<2000 && !remote_video_status().samples; ++i) usleep(1000);
    assert(remote_video_status().samples == 1 && remote_poll(p) == WAIT && !event_count);
    /* A successful MI push is not a displayed picture. Hold frame 65535
     * in the decoder and let the next two indices arrive before it fails. */
    output_failures = 2;
    inside_output = false;
    block_output = true;
    assert(send_avc(0x65));
    while (!inside_output) usleep(1000);
    assert(send_avc(0x65) && send_avc(0x65));
    ++mock_shown;
    block_output = false;
    for (unsigned i=0; i<2000 && remote_video_status().samples < 2; ++i) usleep(1000);
    assert(remote_video_status().samples == 2 && remote_video_status().errors == 2);
    ++mock_shown;
    assert(send_avc(0x65));
    for (unsigned i=0; i<2000 && remote_video_status().samples < 3; ++i) usleep(1000);
    ++mock_shown;
    assert(remote_poll(p) == WAIT && event_count == 5);
    assert(video_events[0] == -1 && video_events[1] == 65535 && video_events[2] == 0);
    assert(video_events[3] == -1 && video_events[4] == -1);
    assert(remote_poll(p) == WAIT && event_count == 5);
    stop_and_drain();
}
static void check_output_recovery(Pair *p) {
    assert(remote_connect(p,(VideoQuality){.smoothing=2})==WAIT);
    connected(p);
    atomic_store(&output_failures,1);
    assert(send_avc(0x67));
    /* The worker publishes the error before marking the recovery epoch.
     * Wait for the latter before driving the retry clock. */
    for (unsigned i=0;i<2000 && g_requested_epoch==g_accepted_epoch;++i) usleep(1000);
    assert(g_requested_epoch!=g_accepted_epoch);
    assert(remote_video_status().errors==1);
    unsigned before=requests;
    retry_keyframe(1000);
    retry_keyframe(1499);
    assert(requests==before+1);
    assert(send_avc(0x65));
    for (unsigned i=0;i<2000 && g_requested_epoch!=g_accepted_epoch;++i) usleep(1000);
    assert(g_requested_epoch==g_accepted_epoch);
    atomic_store(&block_output,true);
    atomic_store(&inside_output,false);
    assert(send_avc(0x65));
    while(!inside_output) usleep(1000);
    remote_stop();
    assert(remote_closing() && opened && g_queue);
    atomic_store(&block_output,false);
    stop_and_drain();
    assert(!opened && !g_queue);
}
int main(void) {
    alarm(30);
    assert(remote_init());
    Pair p={.ip="10.23.42.7",.account={2,1}};
    assert(remote_storage_dir("/tmp", NULL) && !imports);
    assert(!remote_storage_dir(NULL, &p) && !imports);
    import_failed = true;
    assert(!remote_storage_dir("/tmp", &p) && imports == 1);
    import_failed = false;
    assert(remote_storage_dir("/tmp", &p) && imports == 2);
    assert(!remote_wake(&p));
    assert(remote_link(&p,12345) && remote_poll(&p)==PAIRED);
    assert(p.key[0]==5 && p.registration[0]=='1' && p.mac[5]==6);
    stop_and_drain();
    /* A new pairing must receive its own terminal events after a prior stop. */
    const Result errors[] = {PAIR_WRONG_HOST, PAIR_NOT_SAVED};
    for (unsigned i = 0; i < 2; ++i) {
        pairing_error = errors[i];
        Pair initial = p;
        assert(remote_link(&p, 12345) && remote_poll(&p) == pairing_error);
        assert(!memcmp(&initial, &p, sizeof p));
        stop_and_drain();
    }
    pairing_error = WAIT;
    assert(remote_wake(&p));
    assert(remote_connect(&p,(VideoQuality){0})==VIDEO_FAIL);
    allow_cpu=expect_cpu=true;
    assert(remote_connect(&p,(VideoQuality){0})==WAIT && cpu_open);
    connected(&p);
    send_media();
    assert(remote_poll(&p) == WAIT && !presented_calls);
    remote_software_presented();
    assert(remote_poll(&p) == WAIT);
    stop_and_drain();
    assert(!opened && !cpu_open && remote_video_status().audio==1);
    assert(presented_calls > 0);
    expect_cpu=false; allow_media=true;
    fail_start=true;
    unsigned disabled_before = disabled_metrics;
    test_logging = LOG_CONNECTING;
    assert(remote_connect(&p,(VideoQuality){0})==IO_ERROR && !opened && !g_queue);
    assert(net.measure_lan && disabled_metrics==disabled_before+1 && !trace_enabled);
    test_logging = LOG_OFF;
    fail_start=false;
    check_cancel_and_media(&p);
    check_lan_metrics(&p);
    check_audio_reserve(&p);
    check_extra_seats(&p);
    check_output_recovery(&p);
    check_feedback_order(&p);
    check_codec(&p,STREAM_HEVC);
    check_codec(&p,STREAM_HDR);
    expected_codec=STREAM_AVC;
    low_profile=true;
    assert(remote_connect(&p,(VideoQuality){.resolution=2,.fps=1,.bitrate=3,.smoothing=2})==WAIT);
    assert(remote_video_status().height==360 && remote_video_status().fps==30);
    stop_and_drain();
    /* PS4 forces H.264 even if the saved quality requests HEVC. */
    low_profile = false;
    remote_set_ps4(true);
    assert(remote_connect(&p,(VideoQuality){.codec=STREAM_HEVC})==WAIT);
    assert(remote_video_status().codec==STREAM_AVC);
    remote_set_ps4(false);
    stop_and_drain();
    /* WAN route delegates to core_start_wan without opening a LAN probe. */
    assert(remote_wan_ready(&p));
    remote_set_route(ROUTE_AUTO);
    test_logging = LOG_ACTIVE;
    assert(remote_connect(&p, (VideoQuality){0}) == WAIT && opened && net.measure_lan);
    fail_start = true;
    net.event(RP_TIMEOUT, 0, net_token);
    assert(remote_poll(&p) == IO_ERROR && remote_closing());
    assert(!net.measure_lan && !trace_enabled && !g_measuring_lan);
    stop_and_drain();
    assert(!opened && !g_queue && !g_active);
    fail_start = false;
    remote_set_route(ROUTE_INTERNET);
    unsigned wan_before = wan_starts;
    assert(remote_connect(&p,(VideoQuality){0})==WAIT && wan_starts == wan_before + 1);
    assert(!net.measure_lan && !trace_enabled && !g_measuring_lan);
    test_logging = LOG_OFF;
    remote_set_route(ROUTE_LAN_ONLY);
    remote_set_rumble(false);
    assert(!g_rumble_enabled);
    remote_set_rumble(true);
    assert(g_rumble_enabled);

    /* Regression: 59.94 Hz (16.68335 ms) smooth stream must glide to 60 ms in Auto
     * without accumulating fake arrival jitter or inflating the burst envelope. */
    VidaaPacer ntsc = {0};
    double t = 1.0, last_out = 0.0;
    for (int f = 0; f < 10800; ++f) {
        last_out = vidaa_pacer_schedule(&ntsc, t, 1000.0 / 60.0, 200, true);
        t += 1000.0 / 59.94;
    }
    double lead = last_out - (t - 1000.0 / 59.94);
    assert(ntsc.restarts == 0 && ntsc.envelope <= 60.0 && lead >= 59.5 && lead <= 61.0);
    stop_and_drain();
    unsigned rests_before = rests;
    int prior_quit = remote_video_status().quit;
    unsigned presented_before = presented_calls, rejected_before = rejected_calls;
    assert(remote_rest_console(&p) == WAIT && !opened && !cpu_open);
    remote_pad(&(VidaaPad){.buttons=1}, false);
    net.event(LIVE, 0, net_token);
    assert(remote_poll(&p) == WAIT && rests == rests_before + 1);
    net.event(STANDBY, 7, net_token);
    assert(remote_poll(&p) == STANDBY && remote_video_status().quit == prior_quit);
    assert(presented_calls == presented_before && rejected_calls == rejected_before);
    stop_and_drain();
    check_pacing(115,60,40);
    check_pacing(115,100,40);
    check_pacing(115,120,0);
    check_pacing(142,120,40);
    check_pacing(142,150,0);
    check_pacing(142,200,0);
    check_vidaa_pacer();
    check_audio_clock();
    puts("PASS: new core C boundary, real Opus, media queues, cancellation and playback recovery");
    return 0;
}
