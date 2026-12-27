/* vidaa/test_draw.c - render every UI state and verify text bounds, alpha and focus. */
#include "hotaru.h"
#include "../src/vendor/qrcodegen.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t vidaa_time(void) { return 1000; }
VideoStatus remote_video_status(void) { return (VideoStatus){0}; }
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
        m->qr_url[0] = 0;
        return;
    }
    if (m->page != NICKNAME && m->page != SONY_CODE) return;
    bool nick = m->page == NICKNAME;
    if (save) dump(nick ? (en ? "nick-en" : "nick-ru") : (en ? "code-en" : "code-ru"), pixels, w, h);
    strcpy(m->nickname, "WWWWWWWWWWWWWWWW");
    memset(m->code, 'X', sizeof m->code-1);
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
    m->draft_quality = (VideoQuality){.resolution=1, .smoothing=1, .bitrate=11};
    for (unsigned codec = STREAM_AVC; codec < STREAM_CODEC_COUNT; ++codec) {
        m->page = QUALITY;
        m->draft_quality.codec = codec;
        for (int i = 0; i <= 5; ++i) {
            m->focus = i;
            vidaa_draw(m, pixels, w, h);
            int y = i == 5 ? 542 : 207 + 64*i;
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
}

int main(int argc, char **argv) {
    (void)argv;
    for (int w = 1280; w <= 1920; w += 640) {
        int h = w*9/16;
        uint32_t *pixels = malloc(4*w*h);
        assert(pixels);
        for (int en = 0; en < 2; ++en) {
            Model m = {.settings.english = en};
            m.searched = 506;
            for (Page p = HOME; p <= FORGET; p++) {
                m.page = p;
                m.focus = 0;
                strcpy(m.digits, "18446744073709551615");
                vidaa_draw(&m, pixels, w, h);
                account_screens(&m, pixels, w, h, argc > 1);
                if (p == PLAYING) {
                    for (int i = 0; i < w*h; i++) assert(!pixels[i]);
                }
                if (argc > 1 && p == HOME) dump(en ? "home-en" : "home-ru", pixels, w, h);
                if (argc > 1 && p == ACCOUNT) dump(en ? "id-en" : "id-ru", pixels, w, h);
                if (argc > 1 && p == ADDRESS) {
                    strcpy(m.digits, "192.0");
                    m.focus = 9;
                    vidaa_draw(&m, pixels, w, h);
                    dump(en ? "address-en" : "address-ru", pixels, w, h);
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
            strcpy(m.settings.pair.ip, "192.0.2.1");
            for (Notice n = HINT; n <= WOKE; ++n) {
                m.notice = n;
                m.focus = (int)n % 5;
                vidaa_draw(&m, pixels, w, h);
                if (argc > 1 && n == HINT) dump(en ? "paired-en" : "paired-ru", pixels, w, h);
            }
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
                    .codec=STREAM_HDR, .stream=VIDEO_MAIN10, .kib=123456, .fec_failures=34, .idr_pending=21};
                diagnostic_report(&m);
                assert(*m.qr_url && !strstr(m.qr_url, m.settings.pair.ip));
                unsigned lines = 1;
                for (const char *p = m.report; *p; ++p) if (*p == '\n') ++lines;
                assert(lines == 12 && strstr(m.report, "\nC ") && strstr(m.report, "user exit"));
                if (j) assert(strstr(m.report, "\nC HDR/Main10 KB 123456 F 34 I 21\n"));
                vidaa_draw(&m, pixels, w, h);
                check_qr(m.qr_url, pixels, w);
                bool last_event = false;
                for (int y = 438*w/1280; y < 456*w/1280; ++y)
                    for (int x = 80*w/1280; x < 640*w/1280; ++x)
                        if (pixels[y*w+x] != 0xff0b172b) last_event = true;
                assert(last_event);
                if (argc > 1) dump(j ? (en ? "issue-en" : "issue-ru") :
                                   (en ? "log-en" : "log-ru"), pixels, w, h);
            }
            m.logging = LOG_ACTIVE;
            vidaa_draw(&m, pixels, w, h);
            quality_screens(&m, pixels, w, h, argc > 1);
            m.page = HOME;
            m.notice = NO_STORE;
            m.video = (VideoStatus){0};
            m.storage_code = 13;
            vidaa_draw(&m, pixels, w, h);
        }
        free(pixels);
    }
    puts("720p and 1080p layouts, EN/RU, keyboards, QR modules, quiet zones and transparent play surface passed");
}
