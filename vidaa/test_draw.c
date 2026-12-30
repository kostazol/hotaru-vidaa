/* vidaa/test_draw.c - render every UI state and verify text bounds, alpha and focus. */
#include "directory.h"
#include "../src/vendor/qrcodegen.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t vidaa_time(void) { return 1000; }
VideoStatus remote_video_status(void) { return (VideoStatus){0}; }
uint32_t remote_window_number(void) { return 0; }
void lanlog_send(const char *text, uint32_t now) { (void)text; (void)now; abort(); }
void lanlog_tick(uint32_t now) { (void)now; }
LanlogState lanlog_state(void) { return LOG_OFF; }

static void dump(const char *name, const uint32_t *pixels, int width, int height) {
    char path[80];
    snprintf(path, sizeof path, "out/vidaa/%s-%d.bgra", name, height);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(pixels, 4, width*height, f) == (size_t)width*height);
    fclose(f);
}

/* Sample the shared gradient, logo and remote hint divider on full screens.
 * The video plane must remain transparent during actual playback. */
static void check_shell(const uint32_t *pixels, int w) {
    assert(pixels[0] == 0xff0f2139 && pixels[w-1] != pixels[0]);
    assert(pixels[(58*w/1280)*w + 76*w/1280] == 0xff81f5ce);
    assert(pixels[(634*w/1280)*w + 101*w/1280] == 0xff324d65);
}

static void check_report(const uint32_t *pixels, int w) {
    for (int i = 0; i < 12; ++i) {
        int baseline = 201 + 23*i + (i >= 7 ? 8 : 0);
        unsigned ink = i == 0 ? 0xff81f5ce : i < 7 ? 0xfff2f6ff : 0xffb4c9df;
        /* Look for actual glyphs, excluding the icon, background and separator. */
        int hits = 0;
        for (int y = (baseline-16)*w/1280; y < (baseline+3)*w/1280; ++y)
            for (int x = (i ? 84 : 120)*w/1280; x < 686*w/1280; ++x)
                hits += pixels[y*w+x] == ink;
        assert(hits > 10);
    }
}

/* Inspect every rendered pixel, including four whole white modules on each side. */
static void check_qr(const char *url, const uint32_t *pixels, int w) {
    uint8_t data[qrcodegen_BUFFER_LEN_MAX], scratch[qrcodegen_BUFFER_LEN_MAX];
    assert(qrcodegen_encodeText(url, scratch, data, qrcodegen_Ecc_MEDIUM,
                               1, qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true));
    int n = qrcodegen_getSize(data);
    int side = 448*w/1280, pitch = side/(n+8);
    assert(pitch >= 3);
    int x0 = 744*w/1280 + (side-n*pitch)/2;
    int y0 = 146*w/1280 + (side-n*pitch)/2;
    for (int y = -4; y < n+4; ++y) {
        for (int x = -4; x < n+4; ++x) {
            uint32_t color = qrcodegen_getModule(data, x, y) ? 0xff000000u : 0xffffffffu;
            for (int j = 0; j < pitch; ++j)
                for (int i = 0; i < pitch; ++i)
                    assert(pixels[(y0+y*pitch+j)*w + x0+x*pitch+i] == color);
        }
    }
}

static void account_screens(Model *m, uint32_t *pixels, int w, int h, bool save) {
    bool en = m->settings.english;
    m->notice = HINT;
    if (m->page == PHONE_QR || m->page == SONY_QR) {
        bool phone = m->page == PHONE_QR;
        strcpy(m->qr_url, phone ? "http://192.0.2.1:12345/0123456789abcdef0123456789abcdef" :
                                  "https://example.invalid/sign-in?test=");
        if (!phone) {
            size_t n = strlen(m->qr_url);
            memset(m->qr_url+n, 'a', 700-n);
            m->qr_url[700] = 0;
        }
        vidaa_draw(m, pixels, w, h);
        check_qr(m->qr_url, pixels, w);
        if (save) dump(phone ? (en ? "phone-en" : "phone-ru") : (en ? "sony-en" : "sony-ru"), pixels, w, h);
        if (!phone) {
            m->core_qr = true;
            strcpy(m->code, "123456");
            vidaa_draw(m, pixels, w, h);
            check_qr(m->qr_url, pixels, w);
            if (save) dump(en ? "sony-core-en" : "sony-core-ru", pixels, w, h);
            m->core_qr = false;
            m->code[0] = 0;
        }
        m->qr_url[0] = 0;
        return;
    }
    if (m->page != NICKNAME && m->page != SONY_CODE) return;
    bool nick = m->page == NICKNAME;
    if (save) dump(nick ? (en ? "nick-en" : "nick-ru") : (en ? "code-en" : "code-ru"), pixels, w, h);
    strcpy(m->nickname, "WWWWWWWWWWWWWWWW");
    memset(m->code, 'X', sizeof m->code-1);
    if (!nick) {
        /* Replacing an entire sign-in code at fixed length must change no visible pixel. */
        size_t bytes = (size_t)w*h*sizeof *pixels;
        uint32_t *masked = malloc(bytes);
        assert(masked);
        for (size_t n = 4; n <= VIDAA_PSN_CODE_MAX; n *= 2) {
            memset(m->code, 'A', n);
            m->code[n] = 0;
            vidaa_draw(m, masked, w, h);
            memset(m->code, 'b', n);
            vidaa_draw(m, pixels, w, h);
            assert(!memcmp(masked, pixels, bytes));
        }
        free(masked);
    }
    for (int i = 0; i <= (nick ? 43 : 40); ++i) {
        m->uppercase = i % 2;
        m->focus = i;
        vidaa_draw(m, pixels, w, h);
        int x = i < 40 ? 580+(i%8)*80 : i == 40 ? 580 : 92;
        int y = i < 40 ? 166+(i/8)*76 : i == 40 ? 548 : 409+(i-41)*68;
        assert(pixels[(y*w/1280)*w + x*w/1280] == 0xff81f5ce);
    }
    for (Notice n = BAD_NAME; n <= BAD_CODE; ++n) {
        m->notice = n;
        vidaa_draw(m, pixels, w, h);
    }
    if (nick) {
        m->notice = ASLEEP;
        vidaa_draw(m, pixels, w, h);
        m->notice = FOUND;
        vidaa_draw(m, pixels, w, h);
    }
    m->notice = HINT;
    m->nickname[0] = m->code[0] = 0;
    m->uppercase = false;
}

static void quality_screens(Model *m, uint32_t *pixels, int w, int h, bool save) {
    bool en = m->settings.english;
    m->notice = HINT;
    m->draft_quality = (VideoQuality){.resolution=1, .smoothing=4, .bitrate=11};
    for (unsigned codec = STREAM_AVC; codec < STREAM_CODEC_COUNT; ++codec) {
        m->page = QUALITY;
        m->draft_quality.codec = codec;
        for (int i = 0; i <= 7; ++i) {
            m->focus = i;
            vidaa_draw(m, pixels, w, h);
            int y = i == 7 ? 572 : 191 + 54*i;
            assert(pixels[(y*w/1280)*w + 633*w/1280] == 0xff81f5ce);
            if (save && codec == STREAM_HDR && i == 4)
                dump(en ? "quality-en" : "quality-ru", pixels, w, h);
        }
        m->page = HOME;
        m->settings.quality = m->draft_quality;
        m->video = (VideoStatus){0};
        vidaa_draw(m, pixels, w, h);
        m->video = (VideoStatus){.attempted=true, .codec=codec, .height=1080, .fps=60, .mbps=50,
            .stream=codec == STREAM_AVC ? VIDEO_AVC : codec == STREAM_HEVC ? VIDEO_HEVC : VIDEO_MAIN10};
        vidaa_draw(m, pixels, w, h);
        if (codec == STREAM_HDR) {
            m->notice = NO_DECODER;
            strcpy(m->video.failure, "HEVC needs MI");
            vidaa_draw(m, pixels, w, h);
            if (save) dump(en ? "hevc-error-en" : "hevc-error-ru", pixels, w, h);
        }
    }
    m->page = QUALITY;
    m->stream_menu = true;
    m->focus = 6;
    for (unsigned i = 0; i < 4; ++i) {
        m->preset = i;
        quality_set_preset(&m->draft_quality, i);
        vidaa_draw(m, pixels, w, h);
        if (save && i == 3) dump(en ? "preset-en" : "preset-ru", pixels, w, h);
    }
    m->preset = 0;
    m->stream_menu = false;
}

static void stats_screens(bool en, uint32_t *pixels, int w, int h, bool save) {
    Model model = {.page=PLAYING, .settings.english=en};
    Model *m = &model;
    m->video = (VideoStatus){.automatic=true, .delay_ms=141,
        .window={.ms=2002, .submitted=120, .fps10=299, .kbps=29435, .lost=4},
        .core={.available=true, .rtt_present=true, .rtt_us=12400}};
    size_t bytes = (size_t)w*h*sizeof *pixels;
    uint32_t *reference = malloc(bytes);
    assert(reference);
    for (unsigned corner = STATS_TOP_LEFT; corner < STATS_COUNT; ++corner) {
        m->settings.stats_corner = corner;
        bool right = corner == STATS_TOP_RIGHT || corner == STATS_BOTTOM_RIGHT;
        bool bottom = corner == STATS_BOTTOM_LEFT || corner == STATS_BOTTOM_RIGHT;
        vidaa_draw(m, pixels, w, h);
        assert(pixels[((bottom ? 640 : 65)*w/1280)*w + (right ? 837 : 85)*w/1280]);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (pixels[y*w+x]) assert((x >= w/2) == right && (y >= h/2) == bottom);
        if (save && corner == STATS_TOP_LEFT) dump(en ? "stats-en" : "stats-ru", pixels, w, h);
        m->stream_menu = true;
        m->stream_focus = MENU_STATS;
        vidaa_draw(m, pixels, w, h);
        for (int y = 0; y < h; ++y)
            for (int x = w/2; x < w; ++x) assert(!pixels[y*w+x]);
        m->stream_menu = false;
    }
    vidaa_draw(m, reference, w, h);
    m->video.window.fps10 = 600;
    vidaa_draw(m, pixels, w, h);
    assert(!memcmp(reference, pixels, bytes)); /* The receive rate must not substitute for submissions. */
    m->video.window.submitted = 119;
    vidaa_draw(m, pixels, w, h);
    assert(memcmp(reference, pixels, bytes));
    m->video.window.submitted = 120;
    m->video.core.rtt_present = false;
    vidaa_draw(m, pixels, w, h);
    assert(memcmp(reference, pixels, bytes));
    m->video.core.rtt_us = UINT32_MAX;
    vidaa_draw(m, reference, w, h);
    assert(!memcmp(reference, pixels, bytes));
    m->video.core.rtt_present = true;
    m->video.automatic = false;
    m->video.delay_ms = UINT32_MAX;
    m->video.window = (VideoWindow){.ms=1, .submitted=UINT32_MAX, .kbps=UINT32_MAX, .lost=UINT32_MAX};
    vidaa_draw(m, pixels, w, h);
    m->video.window.ms = 0;
    vidaa_draw(m, reference, w, h);
    assert(memcmp(reference, pixels, bytes));
    m->display_blocked = true;
    vidaa_draw(m, reference, w, h);
    m->settings.stats_corner = STATS_OFF;
    vidaa_draw(m, pixels, w, h);
    assert(!memcmp(reference, pixels, bytes));
    free(reference);
}

static void playing_screens(Model *m, uint32_t *pixels, int w, int h, bool save) {
    bool en = m->settings.english;
    stats_screens(en, pixels, w, h, save);
    m->page = PLAYING;
    m->notice = HINT;
    m->stream_menu = true;
    m->video = (VideoStatus){.attempted=true, .codec=STREAM_HDR, .stream=VIDEO_MAIN10,
        .height=1080, .fps=60, .mbps=30, .delay=150};
    m->settings.quality.smoothing = 3;
    vidaa_draw(m, pixels, w, h);
    m->controller = (PadStatus){.connected=true, .touch=true, .motion=true, .rumble=true};
    m->batteries[0] = (PadBattery){.serial=1, .percent=100, .charging=true};
    m->video.window = (VideoWindow){.ms=2000, .frames=119, .fps10=595, .kbps=29435, .queue_ms=153,
                                    .lost=4, .drops_known=true, .drops=1};
    m->pair_ps4 = false;
    m->console_count = 1;
    m->consoles[0].pair = m->settings.pair;
    ++m->consoles[0].pair.account[0];
    strcpy(m->consoles[0].user_alias, "WWWWWWWWWWWWWWWWWWWWWWWW");
    m->second_preview = 1;
    for (int i = 0; i < MENU_COUNT; ++i) {
        m->stream_focus = i;
        m->settings.rumble_off = i == MENU_RUMBLE;
        m->settings.touch_off = i == MENU_TOUCH;
        vidaa_draw(m, pixels, w, h);
        assert(pixels[((98+32*i)*w/1280)*w + 112*w/1280] == 0xff81f5ce);
        for (int y = 0; y < h; ++y)
            for (int x = w/2; x < w; ++x) assert(!pixels[y*w+x]);
        if (save && i == 1) {
            strcpy(m->consoles[0].user_alias, en ? "Helen" : "Лена");
            m->second_choice = 1;
            vidaa_draw(m, pixels, w, h);
            dump(en ? "stream-en" : "stream-ru", pixels, w, h);
            m->second_choice = 0;
            strcpy(m->consoles[0].user_alias, "WWWWWWWWWWWWWWWWWWWWWWWW");
        }
    }
    m->console_count = m->second_preview = 0;
    m->controller = (PadStatus){.connected=true};
    m->batteries[0].percent = -1;
    m->batteries[0].charging = false;
    m->notice = REST_FAILED;
    m->settings.quality.smoothing = 2;
    m->video.window = (VideoWindow){.ms=1000, .fps10=UINT32_MAX, .kbps=UINT32_MAX,
                                    .lost=UINT32_MAX, .queue_ms=UINT32_MAX};
    vidaa_draw(m, pixels, w, h);
    m->rest_confirm = true;
    for (int i = 0; i < 2; ++i) {
        m->focus = i;
        vidaa_draw(m, pixels, w, h);
        assert(!pixels[0] && pixels[h/2*w+w/2]);
        assert(pixels[(406*w/1280)*w + (335+338*i)*w/1280] == 0xff81f5ce);
        if (save && !i) dump(en ? "rest-en" : "rest-ru", pixels, w, h);
    }
    m->rest_confirm = m->stream_menu = false;
    vidaa_draw(m, pixels, w, h);
    for (int i = 0; i < w*h; ++i) assert(!pixels[i]);
    m->low_battery = true;
    vidaa_draw(m, pixels, w, h);
    for (int i = 0; i < w*h; ++i) assert(!pixels[i]); /* No battery measurement. */
    m->batteries[0].percent = 15;
    vidaa_draw(m, pixels, w, h);
    assert(!pixels[0] && pixels[(65*w/1280)*w+810*w/1280] && !pixels[w*h-1]);
    if (save) dump(en ? "battery-en" : "battery-ru", pixels, w, h);
    m->settings.stats_corner = STATS_TOP_RIGHT;
    vidaa_draw(m, pixels, w, h);
    assert(pixels[(65*w/1280)*w+810*w/1280] && pixels[(146*w/1280)*w+810*w/1280]);
    assert(!pixels[(104*w/1280)*w+810*w/1280]); /* Battery and stats never overlap. */
    for (unsigned i = 1; i < VIDAA_MAX_PADS; ++i) {
        m->batteries[i] = (PadBattery){.serial=i+1, .percent=10};
        m->low_battery |= 1u << i;
    }
    vidaa_draw(m, pixels, w, h);
    for (unsigned i = 0; i <= VIDAA_MAX_PADS; ++i) {
        assert(pixels[((65+72*i)*w/1280)*w+810*w/1280]);
        if (i < VIDAA_MAX_PADS) assert(!pixels[((104+72*i)*w/1280)*w+810*w/1280]);
    }
    bool low = false, critical = false;
    for (int i = 0; i < w*h; ++i) {
        low |= pixels[i] == 0xffffc686;
        critical |= pixels[i] == 0xffff948e;
    }
    assert(low && critical);
    if (save) dump(en ? "battery-multi-en" : "battery-multi-ru", pixels, w, h);
    int stride = w+9;
    uint32_t *surface = malloc((size_t)stride*h*sizeof *surface);
    assert(surface);
    for (int i = 0; i < stride*h; ++i) surface[i] = 0xff112233;
    vidaa_draw_overlay(m, surface, w, h, stride);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < stride; ++x)
            assert(surface[y*stride+x] == (x < w && pixels[y*w+x] ? pixels[y*w+x] : 0xff112233));
    free(surface);
    m->batteries[0].charging = true;
    m->batteries[1].percent = -1;
    m->batteries[2].serial = 0;
    vidaa_draw(m, pixels, w, h);
    assert(pixels[(65*w/1280)*w+810*w/1280] && pixels[(146*w/1280)*w+810*w/1280]);
    assert(!pixels[(225*w/1280)*w+810*w/1280]); /* Only controller 4 and stats. */
    memset(m->batteries, 0, sizeof m->batteries);
    m->display_blocked = true;
    for (int menu = 0; menu <= 1; ++menu) {
        m->stream_menu = menu;
        vidaa_draw(m, pixels, w, h);
        for (int i = 0; i < w*h; ++i) assert((pixels[i] >> 24) == 255);
        if (!menu) check_shell(pixels, w);
        if (save && !menu) dump(en ? "blocked-en" : "blocked-ru", pixels, w, h);
    }
    m->low_battery = m->display_blocked = m->stream_menu = false;
    m->settings.stats_corner = STATS_OFF;
}

static void check_home_focus(const uint32_t *pixels, int w, int count, const Model *m) {
    assert(count <= 7 && m->focus >= 0 && m->focus < count);
    HomeAction actions[HOME_ACTION_COUNT];
    assert(vidaa_home_actions(m, actions) == count);
    for (int i = 0; i < count; ++i) {
        bool utility = actions[i] == HOME_REST || actions[i] == HOME_CHECK;
        int y = utility ? 671 : (m->page == HOME && m->settings.paired) ?
                (i ? 365+(i-1)*70 : 273) : count > 6 ? 231+i*59 : 249+i*66;
        int x = utility ? 938 : 76;
        unsigned pixel = pixels[(y*w/1280)*w + x*w/1280];
        assert((pixel == 0xff81f5ce) == (i == m->focus));
        if (i != m->focus && !utility) assert(pixel == 0xff1b304a);
    }
    assert(pixels[(634*w/1280)*w + 101*w/1280] == 0xff324d65);
}

static void picker_screens(bool en, uint32_t *pixels, int w, int h, bool save) {
    Model m = {.settings.english=en, .settings.paired=true, .has_psn=true,
               .console_state=CONSOLE_READY, .console_count=5, .active_console=2};
    /* Two consoles share an address. The selected profile is the second
     * of three on the first console, with a PS4 entry in between. */
    const uint8_t consoles[] = {1, 2, 1, 1, 3};
    const char *names[] = {"", en ? "Living room" : "Гостиная", en ? "Studio" : "Кабинет", ""};
    const char *users[] = {"Sky", "Away", "Alex", "", "Guest"};
    for (size_t i = 0; i < m.console_count; ++i) {
        SavedConsoleInfo *entry = &m.consoles[i];
        entry->pair.mac[5] = consoles[i];
        entry->pair.account[0] = (uint8_t)(i+1);
        entry->ps4 = consoles[i] == 2;
        strcpy(entry->pair.ip, consoles[i] == 3 ? "192.0.2.14" : "192.0.2.10");
        strcpy(entry->name, names[consoles[i]]);
        strcpy(entry->user, users[i]);
    }
    m.settings.pair = m.consoles[m.active_console].pair;
    for (Page p = PICK_CONSOLE; p <= SWITCH_PLAYER; ++p) {
        m.page = p;
        vidaa_draw(&m, pixels, w, h);
        check_shell(pixels, w);
    }
    for (int i = 0; i < 2; ++i) {
        m.focus = i;
        vidaa_draw(&m, pixels, w, h);
        assert(pixels[((358+117*i)*w/1280)*w + 76*w/1280] == 0xff81f5ce);
        if (save && i) dump(en ? "switch-player-en" : "switch-player-ru", pixels, w, h);
    }
    m.focus = 0;
    m.page = HOME;
    /* Typical setup: two profiles on a single PS5. Only the profile
     * switcher belongs on HOME and quality must stay above the fold. */
    Model single = m;
    single.consoles[1] = m.consoles[2];
    single.console_count = 2;
    single.active_console = 1;
    single.focus = vidaa_home_index(&single, HOME_SWITCH_PROFILE);
    assert(single.focus >= 0 && vidaa_home_index(&single, HOME_SWITCH_CONSOLE) < 0);
    assert(vidaa_home_index(&single, HOME_QUALITY) >= 0 && vidaa_home_index(&single, HOME_QUALITY) < 9);
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "one-console-en" : "one-console-ru", pixels, w, h);
    strcpy(single.consoles[1].user_alias, en ? "Alex" : "Алексей");
    strcpy(single.consoles[0].user_alias, en ? "Helen" : "Лена");
    single.focus = 0;
    single.pad_count = 1;
    single.settings.quality = quality_default();
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "play-en" : "play-ru", pixels, w, h);
    single.device = single.person = 1;
    const uint64_t ids[] = {1872641223007396ULL, 1538242000014821ULL};
    for (int j = 0; j < 2; ++j)
        for (int k = 0; k < 8; ++k)
            single.consoles[j].pair.account[k] = (uint8_t)(ids[j] >> (8*k));
    single.settings.pair = single.consoles[1].pair;
    single.page = PROFILES;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "people-en" : "people-ru", pixels, w, h);
    single.page = EDIT_NAME;
    single.name_russian = !en;
    single.rename_user = true;
    strcpy(single.alias, single.consoles[1].user_alias);
    for (int i = 0; i <= NAME_SAVE; ++i) {
        single.focus = i;
        vidaa_draw(&single, pixels, w, h);
        int x = i < 50 ? 96+i%10*113 : 96+(i-50)*188;
        int y = i < 50 ? 306+i/10*55 : 590;
        assert(pixels[y*w/1280*w+x*w/1280] == 0xff81f5ce);
    }
    if (save) dump(en ? "rename-en" : "rename-ru", pixels, w, h);
    single.page = PICK_PROFILE;
    single.focus = 1;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "two-profiles-en" : "two-profiles-ru", pixels, w, h);
    single.page = PICK_CONSOLE;
    single.initial_picker = true;
    single.console_count = 3;
    single.consoles[2] = m.consoles[1];
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "choose-console-en" : "choose-console-ru", pixels, w, h);
    single.initial_picker = false;
    single.focus = 0;
    single.page = PROFILE_DETAIL;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "profile-card-en" : "profile-card-ru", pixels, w, h);
    single.consoles[3] = single.consoles[1];
    single.consoles[3].ps4 = true;
    single.consoles[3].pair.mac[5] = 2;
    strcpy(single.consoles[3].name, single.consoles[2].name);
    single.console_count = 4;
    single.notice = LINKED;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "linked-en" : "linked-ru", pixels, w, h);
    single.notice = HINT;
    single.console_count = 3;
    single.page = CONSOLES;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "devices-en" : "devices-ru", pixels, w, h);
    single.page = CONSOLE_DETAIL;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "device-en" : "device-ru", pixels, w, h);
    single.page = PIN;
    single.reuse = single.adding_profile = true;
    single.device = 2;
    single.target_ps4 = true;
    strcpy(single.digits, "123456");
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "link-profile-en" : "link-profile-ru", pixels, w, h);
    single.page = PROFILES;
    for (int j = 0; j < 2; ++j) single.consoles[j].user_alias[0] = single.consoles[j].user[0] = 0;
    single.console_count = 2;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "unknown-en" : "unknown-ru", pixels, w, h);
    single.panel = PANEL_ID;
    single.reveal_id = true;
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "revealed-en" : "revealed-ru", pixels, w, h);
    memset(single.consoles[0].pair.account, 0xff, 8);
    vidaa_draw(&single, pixels, w, h);
    single.panel = 0;
    single.reveal_id = false;
    single.page = NICKNAME;
    single.identify = true;
    single.adding_profile = false;
    strcpy(single.nickname, "sample_user");
    vidaa_draw(&single, pixels, w, h);
    if (save) dump(en ? "identify-en" : "identify-ru", pixels, w, h);
    for (Page p = PROFILES; p <= CONFIRM_ID; ++p) {
        Model menu = m;
        menu.page = p;
        menu.person = 0;
        menu.device = 2;
        DirectoryRow entries[DIRECTORY_MAX];
        int n = directory_rows(&menu, p, entries);
        assert(n > 0);
        for (int i = 0; i < n; ++i) {
            menu.focus = i;
            vidaa_draw(&menu, pixels, w, h);
            check_shell(pixels, w);
        }
    }
    HomeAction actions[HOME_ACTION_COUNT];
    int count = vidaa_home_actions(&m, actions);
    assert(count == 6 && vidaa_home_index(&m, HOME_SWITCH_CONSOLE) >= 0 && actions[4] == HOME_SETTINGS && actions[5] == HOME_REST);
    assert(vidaa_home_index(&m, HOME_SWITCH_PROFILE) >= 0 && vidaa_home_index(&m, HOME_ADD_PROFILE) < 0);
    for (int i = 0; i < count; ++i) {
        m.focus = i;
        vidaa_draw(&m, pixels, w, h);
        check_home_focus(pixels, w, count, &m);
        if (save && actions[i] == HOME_SWITCH_PROFILE)
            dump(en ? "profiles-en" : "profiles-ru", pixels, w, h);
    }
    const Page menus[] = {SETTINGS, ADD_CONSOLE, HOME};
    const int counts[] = {5, 2, 6};
    const char *names_ru[] = {"settings-ru", "add-console-ru", "unpaired-psn-ru"};
    const char *names_en[] = {"settings-en", "add-console-en", "unpaired-psn-en"};
    for (int p = 0; p < 3; ++p) {
        Model menu = m;
        menu.page = menus[p];
        menu.settings.paired = menu.page != HOME;
        count = vidaa_home_actions(&menu, actions);
        assert(count == counts[p]);
        for (int i = 0; i < count; ++i) {
            menu.focus = i;
            vidaa_draw(&menu, pixels, w, h);
            if (menu.page == SETTINGS) {
                int y = 135 + (i < 2 ? 108*i : 216+(i-2)*84) + 32;
                assert(pixels[y*w/1280*w + 581*w/1280] == 0xff81f5ce);
            } else check_home_focus(pixels, w, count, &menu);
            if (save && !i)
                dump(en ? names_en[p] : names_ru[p], pixels, w, h);
        }
        if (menu.page == ADD_CONSOLE) {
            menu.notice = NO_REPLY;
            vidaa_draw(&menu, pixels, w, h);
            check_home_focus(pixels, w, count, &menu);
        }
    }
    size_t bytes = (size_t)w*h*sizeof *pixels;
    uint32_t *before = malloc(bytes);
    assert(before);
    const Page pickers[] = {PICK_CONSOLE, PICK_PROFILE};
    for (int p = 0; p < 2; ++p) {
        m.page = pickers[p];
        m.focus = p ? 0 : 1;
        vidaa_draw(&m, before, w, h);
        if (save) dump(p ? (en ? "pick-profile-en" : "pick-profile-ru") :
                          (en ? "pick-console-en" : "pick-console-ru"), before, w, h);
        if (!p) {
            assert(before[350*w/1280*w + 655*w/1280] == 0xff81f5ce);
            assert(before[350*w/1280*w + 65*w/1280] != 0xff81f5ce);
        } else {
            bool marked = false;
            for (int y = 318*w/1280; y < 382*w/1280; ++y)
                for (int x = 666*w/1280; x < 690*w/1280; ++x)
                    if (before[y*w+x] == 0xff81f5ce) marked = true;
            assert(marked);
            assert(before[240*w/1280*w+78*w/1280] == 0xff81f5ce);
            assert(before[354*w/1280*w+78*w/1280] == 0xff1b304a);
            strcpy(m.consoles[1].user, "Hidden");
        }
        /* Credentials are never rendered. Profiles stay on their own console. */
        memset(m.consoles[2].pair.key, 0xa5, sizeof m.consoles[2].pair.key);
        memset(m.consoles[2].pair.registration, 0x5a, sizeof m.consoles[2].pair.registration);
        m.settings.pair = m.consoles[2].pair;
        vidaa_draw(&m, pixels, w, h);
        assert(!memcmp(before, pixels, bytes));
        strcpy(m.consoles[1].user, users[1]);
        m.initial_picker = true;
        vidaa_draw(&m, pixels, w, h);
        assert((memcmp(before, pixels, bytes) != 0) == !p);
        m.initial_picker = false;
    }
    /* An unrelated profile must not change this profile's ordinal or total. */
    m.page = HOME;
    m.focus = 0;
    vidaa_draw(&m, before, w, h);
    m.consoles[5] = m.consoles[1];
    ++m.consoles[5].pair.account[0];
    m.console_count++;
    vidaa_draw(&m, pixels, w, h);
    assert(!memcmp(before, pixels, bytes));
    /* Even identical names on this console remain distinguishable. */
    strcpy(m.consoles[0].user, m.consoles[2].user);
    m.active_console = 0;
    m.settings.pair = m.consoles[0].pair;
    vidaa_draw(&m, pixels, w, h);
    int line = (260*w/1280)*w;
    assert(memcmp(before+line, pixels+line, (size_t)(25*w/1280)*w*4));
    free(before);
    m.page = NICKNAME;
    m.target = m.settings.pair;
    m.adding_profile = true;
    vidaa_draw(&m, pixels, w, h);
    if (save) dump(en ? "add-profile-en" : "add-profile-ru", pixels, w, h);
    m.adding_profile = false;
    m.console_count = VIDAA_MAX_CONSOLES;
    m.active_console = m.console_count-1;
    for (int p = 0; p < 2; ++p) {
        for (size_t i = 0; i < m.console_count; ++i) {
            SavedConsoleInfo *entry = &m.consoles[i];
            entry->pair.mac[5] = p ? 1 : (uint8_t)(i+1);
            entry->pair.account[0] = (uint8_t)(i+1);
            entry->ps4 = true;
            strcpy(entry->pair.ip, "192.168.254.254");
            memset(entry->name, 'W', sizeof entry->name-1);
            memset(entry->user, 'W', sizeof entry->user-1);
        }
        m.pair_ps4 = true;
        m.settings.pair = m.consoles[m.active_console].pair;
        m.page = pickers[p];
        for (int i = 0; i < VIDAA_MAX_CONSOLES; ++i) {
            m.focus = i;
            vidaa_draw(&m, pixels, w, h);
            if (!p) {
                for (int j = 0; j < 2; ++j)
                    assert((pixels[350*w/1280*w+(65+j*590)*w/1280] == 0xff81f5ce) == (j == i%2));
                continue;
            }
            int row = i < 2 ? i : i < VIDAA_MAX_CONSOLES-2 ? 2 : i-(VIDAA_MAX_CONSOLES-4);
            for (int j = 0; j < 4; ++j)
                assert(pixels[((244+98*j)*w/1280)*w+78*w/1280] == (j == row ? 0xff81f5ce : 0xff1b304a));
            assert(pixels[(634*w/1280)*w + 101*w/1280] == 0xff324d65);
        }
        if (p) assert(pixels[(580*w/1280)*w+729*w/1280] == 0xff81f5ce);
        if (save) dump(p ? (en ? "profile-scroll-en" : "profile-scroll-ru") :
                          (en ? "console-scroll-en" : "console-scroll-ru"), pixels, w, h);
        m.focus = 0;
        m.page = HOME;
        vidaa_draw(&m, pixels, w, h);
        m.page = FORGET;
        vidaa_draw(&m, pixels, w, h);
    }
}

int main(int argc, char **argv) {
    (void)argv;
    for (int w = 1280; w <= 1920; w += 640) {
        int h = w*9/16;
        uint32_t *pixels = malloc(4*w*h);
        assert(pixels);
        for (int en = 0; en < 2; ++en) {
            Model m = {.settings.english = en, .settings.quality = quality_default()};
            m.searched = 506;
            for (Page p = HOME; p <= SIGN_OUT; p++) {
                m.page = p;
                m.focus = 0;
                strcpy(m.digits, "18446744073709551615");
                vidaa_draw(&m, pixels, w, h);
                if (p != PLAYING) check_shell(pixels, w);
                account_screens(&m, pixels, w, h, argc > 1);
                if (p == PLAYING) {
                    for (int i = 0; i < w*h; i++) assert(!pixels[i]);
                }
                if (p == PIN || p == RETRYING) {
                    m.target_ps4 = p == PIN;
                    m.notice = WAIT_DECODER;
                    vidaa_draw(&m, pixels, w, h);
                    m.target_ps4 = false;
                    m.notice = HINT;
                }
                if (argc > 1 && p == HOME) dump(en ? "home-en" : "home-ru", pixels, w, h);
                if (p == WAKING || p == RESTING) {
                    m.rest_sent = p == RESTING;
                    for (int seconds = 25; seconds >= 1; seconds -= 12) {
                        m.wait_seconds = seconds;
                        vidaa_draw(&m, pixels, w, h);
                        int y = 505*w/1280;
                        assert(pixels[y*w+448*w/1280] == 0xff81f5ce);
                        assert(pixels[y*w+630*w/1280] == (seconds >= 13 ? 0xff81f5ce : 0xff1b304a));
                        assert(pixels[y*w+832*w/1280] == (seconds == 25 ? 0xff81f5ce : 0xff1b304a));
                        if (argc > 1 && seconds == 13)
                            dump(p == WAKING ? (en ? "waking-en" : "waking-ru") :
                                               (en ? "resting-en" : "resting-ru"), pixels, w, h);
                    }
                    m.rest_sent = false;
                    m.wait_seconds = 0;
                }
                if (argc > 1 && p == SIGN_OUT) dump(en ? "sign-out-en" : "sign-out-ru", pixels, w, h);
                if (argc > 1 && p == LOG_ADDRESS) {
                    strcpy(m.digits, "192.0.2.1");
                    vidaa_draw(&m, pixels, w, h);
                    dump(en ? "pc-en" : "pc-ru", pixels, w, h);
                }
                if (argc > 1 && p == ACCOUNT) dump(en ? "id-en" : "id-ru", pixels, w, h);
                if (p == ADDRESS || p == CHANGE_IP) {
                    m.replace_ip = p == CHANGE_IP;
                    strcpy(m.digits, m.replace_ip ? "192.0.2.1" : "192.0");
                    m.focus = m.replace_ip ? 12 : 9;
                    vidaa_draw(&m, pixels, w, h);
                    if (argc > 1) dump(p == ADDRESS ? (en ? "address-en" : "address-ru") :
                                                       (en ? "change-ip-en" : "change-ip-ru"), pixels, w, h);
                    m.replace_ip = false;
                }
                if (vidaa_ip_field(p) || p == ACCOUNT || p == PIN || p == LOGIN) {
                    for (int i = 0; i <= 12; ++i) {
                        m.focus = i;
                        m.digits[0] = 0;
                        vidaa_draw(&m, pixels, w, h);
                        int y = i == 12 ? 515 : 168+(i/3)*86;
                        int x = i == 12 ? 820 : 816+(i%3)*137;
                        assert(pixels[(y*w/1280)*w + x*w/1280] == 0xff81f5ce);
                    }
                }
            }
            m.page = HOME;
            m.settings.paired = true;
            strcpy(m.settings.pair.ip, "192.168.254.254");
            const ConsoleState states[] = {CONSOLE_UNKNOWN, CONSOLE_CHECKING, CONSOLE_READY,
                                           CONSOLE_STANDBY, CONSOLE_OFFLINE, CONSOLE_WRONG_HOST};
            for (size_t s = 0; s < sizeof states / sizeof states[0]; ++s) {
                m.console_state = states[s];
                HomeAction actions[HOME_ACTION_COUNT];
                int count = vidaa_home_actions(&m, actions);
                for (Notice n = HINT; n <= SIGNED_OUT; ++n) {
                    m.notice = n;
                    m.focus = (int)n % count;
                    vidaa_draw(&m, pixels, w, h);
                    check_home_focus(pixels, w, count, &m);
                    if (argc > 1 && s == 2 && n == HINT) dump(en ? "paired-en" : "paired-ru", pixels, w, h);
                }
            }
            m.console_state = CONSOLE_READY;
            m.notice = HINT;
            picker_screens(en, pixels, w, h, argc > 1);
            m.rest_confirm = true;
            for (int i = 0; i < 2; ++i) {
                m.focus = i;
                vidaa_draw(&m, pixels, w, h);
                assert(pixels[(406*w/1280)*w + (335+338*i)*w/1280] == 0xff81f5ce);
                if (argc > 1 && i == 1) dump(en ? "home-rest-en" : "home-rest-ru", pixels, w, h);
            }
            m.rest_confirm = false;
            m.page = DIAGNOSTICS;
            m.video = (VideoStatus){.attempted=true, .software=true, .hardware="MM_Open 9", .samples=187,
                                   .height=540, .fps=30, .mbps=5, .delay=60, .received=190, .lost=3, .queue_peak=5};
            diagnostic_record(&m, "paired and saved");
            diagnostic_record(&m, "check console");
            diagnostic_record(&m, "connect");
            diagnostic_record(&m, "connected");
            diagnostic_record(&m, "user exit");
            for (int j = 0; j < 2; ++j) {
                m.focus = j;
                if (j) m.video = (VideoStatus){.attempted=true, .height=1080, .fps=60, .mbps=50,
                    .codec=STREAM_HDR, .stream=VIDEO_MAIN10, .kib=123456, .fec_failures=34, .idr_requests=21};
                diagnostic_report(&m);
                assert(*m.qr_url && !strstr(m.qr_url, m.settings.pair.ip));
                unsigned lines = 1;
                for (const char *p = m.report; *p; ++p) if (*p == '\n') ++lines;
                assert(lines == 12 && strstr(m.report, "\nC ") && strstr(m.report, "user exit"));
                assert(!strstr(m.report, " I ") && !strstr(m.qr_url, " I ") && !strstr(m.qr_url, "+I+"));
                if (j) assert(strstr(m.report, "\nC HDR/Main10 KB 123456 F 34\n"));
                vidaa_draw(&m, pixels, w, h);
                check_qr(m.qr_url, pixels, w);
                check_report(pixels, w);
                if (argc > 1) dump(j ? (en ? "issue-en" : "issue-ru") :
                                   (en ? "log-en" : "log-ru"), pixels, w, h);
            }
            m.focus = 0;
            diagnostic_report(&m);
            const LanlogState states_log[] = { LOG_CONNECTING, LOG_FAILED, LOG_ACTIVE };
            for (size_t i = 0; i < sizeof states_log / sizeof states_log[0]; ++i) {
                m.logging = states_log[i];
                vidaa_draw(&m, pixels, w, h);
                check_shell(pixels, w);
                check_report(pixels, w);
                check_qr(m.qr_url, pixels, w);
                if (argc > 1 && m.logging == LOG_ACTIVE)
                    dump(en ? "log-active-en" : "log-active-ru", pixels, w, h);
            }
            quality_screens(&m, pixels, w, h, argc > 1);
            playing_screens(&m, pixels, w, h, argc > 1);
            m.page = HOME;
            m.notice = NO_STORE;
            m.video = (VideoStatus){0};
            m.storage_code = 13;
            vidaa_draw(&m, pixels, w, h);
        }
        free(pixels);
    }
    puts("720p and 1080p layouts, EN/RU, shared header and footer, report rows, console and profile lists, keyboards, masked codes, QR modules, quiet zones, stream panel and transparency passed");
}
