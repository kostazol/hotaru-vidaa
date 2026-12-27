/* Synthetic Annex B packets. No decoder or private stream samples required. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "annexb.h"
#include <assert.h>
#include <stdio.h>

/* AVC High, 120 x 68 macroblocks, 4 bottom crop units, BT.709. */
static const uint8_t high[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x2a, 0xac, 0xd9, 0x40, 0x78,
    0x02, 0x27, 0xe5, 0xc0, 0x5a, 0x80, 0x80, 0x80, 0xa0, 0x00, 0x00, 0x7d,
    0x20, 0x00, 0x3a, 0x98, 0x10, 0x80
};

/* Main 10, two sublayers, 1920x1088 with cropping, two short-term reference
 * sets (one predicted), BT.2020 primaries and SMPTE ST 2084 transfer. */
static const uint8_t main10[] = {
    0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x05, 0x02, 0x20, 0x00, 0x00, 0x03,
    0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x7b, 0x50, 0x00,
    0x5d, 0x5d, 0xa0, 0x03, 0xc0, 0x80, 0x11, 0x07, 0xca, 0xd9, 0x45, 0xe4,
    0x93, 0x66, 0xbd, 0xde, 0x02, 0xd4, 0x24, 0x40, 0x24, 0x10, 0x00, 0x00,
    0x3e, 0x90, 0x00, 0x1d, 0x4c, 0x00, 0x80
};

/* Main, 1280x720, no VUI. */
static const uint8_t main8[] = {
    0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
    0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x7b, 0xa0, 0x02,
    0x80, 0x80, 0x2d, 0x16, 0x51, 0x79, 0x24, 0xd9, 0xaf, 0x76, 0x40
};

static void parameter_sets(void) {
    AnnexBInfo a = annexb_analyze(high, sizeof high, false);
    assert(a.header && a.sps && !a.picture && !a.idr);
    assert(a.stream == ANNEXB_AVC && a.profile == 100);
    assert(a.width == 1920 && a.height == 1080);
    assert(a.vui && !a.pq && !a.bt2020);
    a = annexb_analyze(main10, sizeof main10, true);
    assert(a.header && a.sps && !a.picture && !a.idr);
    assert(a.stream == ANNEXB_MAIN10 && a.profile == 2);
    assert(a.width == 1920 && a.height == 1080);
    assert(a.vui && a.pq && a.bt2020 && !a.sei137 && !a.sei144);
    a = annexb_analyze(main8, sizeof main8, true);
    assert(a.stream == ANNEXB_HEVC && a.profile == 1 && a.width == 1280 && a.height == 720);
    assert(!a.vui && !a.pq && !a.bt2020);
    assert(annexb_analyze(high, sizeof high, true).stream == ANNEXB_AVC);
    assert(annexb_analyze(main8, sizeof main8, false).stream == ANNEXB_HEVC);
    a = annexb_analyze(main10, 8, true);
    assert(a.stream == ANNEXB_MAIN10 && !a.vui && !a.width && !a.height);
    const uint8_t both[] = {0,0,1,0x40,1,12,0,0,0,1,0x42,1,1,2,0,0,1,0x44,1};
    a = annexb_analyze(both, sizeof both, true);
    assert(a.header && a.sps && !a.picture && a.stream == ANNEXB_MAIN10);
    a = annexb_probe(both, sizeof both, true);
    assert(a.header && a.sps && !a.picture && a.stream == ANNEXB_MAIN10);
    a = annexb_probe(main10, sizeof main10, true);
    assert(a.profile == 2 && !a.vui && !a.width && !a.height);
    assert(annexb_probe(high, sizeof high, true).stream == ANNEXB_AVC);
    assert(annexb_probe(main8, sizeof main8, false).stream == ANNEXB_HEVC);
}

static void pictures(void) {
    uint8_t avc[] = {0,0,1,0x68,0x80,0,0,0,1,0x65,0x88};
    AnnexBInfo a = annexb_analyze(avc, sizeof avc, false);
    assert(a.header && !a.sps && a.picture && a.idr);
    const uint8_t early[] = {0,0,1,0x65,0x88,0,0,1,0x67,0x64};
    a = annexb_probe(early, sizeof early, false);
    assert(a.picture && a.idr && !a.sps);
    assert(annexb_analyze(early, sizeof early, false).sps);
    avc[9] = 0x41;
    a = annexb_analyze(avc, sizeof avc, false);
    assert(a.picture && !a.idr);
    uint8_t hevc[] = {0,0,1,0x44,1,0,0,0,1,0x26,1,0x80};
    a = annexb_analyze(hevc, sizeof hevc, true);
    assert(a.header && !a.sps && a.picture && a.idr);
    hevc[9] = 0x28;
    assert(annexb_analyze(hevc, sizeof hevc, true).idr);
    hevc[9] = 0x2a; /* CRA, not an IDR. */
    a = annexb_analyze(hevc, sizeof hevc, true);
    assert(a.picture && !a.idr);
    hevc[10] = 0;
    assert(!annexb_analyze(hevc, sizeof hevc, true).picture);
    hevc[10] = 9;
    assert(!annexb_analyze(hevc, sizeof hevc, true).picture);
    assert(!annexb_analyze(hevc, 10, true).picture);
}

static void metadata(void) {
    /* Extended unrelated payload, mastering display, IDR, suffix content light. */
    const uint8_t sei[] = {
        0,0,1,0x4e,1,255,1,1,7,137,24,
        0,0,3,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,0x80,
        0,0,1,0x26,1,0x80,
        0,0,1,0x50,1,144,4,0,0,3,0,1,0x80
    };
    AnnexBInfo a = annexb_analyze(sei, sizeof sei, true);
    assert(a.picture && a.idr && a.sei137 && a.sei144 && !a.header && !a.vui);
    a = annexb_probe(sei, sizeof sei, true);
    assert(a.picture && a.idr && !a.sei137 && !a.sei144);
    a = annexb_analyze(sei, 37, true);
    assert(a.sei137 && !a.sei144 && !a.picture);
    a = annexb_analyze(sei + 43, sizeof sei - 43, true);
    assert(a.sei144 && !a.sei137 && !a.picture);
    assert(!annexb_analyze(sei, 35, true).sei137);
    assert(!annexb_analyze(sei, sizeof sei - 2, true).sei144);
    uint8_t avc[] = {0,0,1,6,144,4,3,232,0,200,0x80};
    assert(annexb_analyze(avc, sizeof avc, false).sei144);
    avc[5] = 3;
    assert(!annexb_analyze(avc, sizeof avc, false).sei144);
}

static void malformed(void) {
    assert(!annexb_analyze(NULL, 4, true).header);
    const uint8_t invalid[] = {0,0,1,0x80,0,0,1,0,0,1,0xff,0xff,0xff};
    AnnexBInfo a = annexb_analyze(invalid, sizeof invalid, false);
    assert(!a.picture && !a.header);
    /* Exercise every truncated boundary, then mutate every payload byte. */
    uint8_t buf[sizeof main10];
    for (size_t n = 0; n <= sizeof main10; ++n) {
        memcpy(buf, main10, n);
        a = annexb_analyze(buf, n, true);
        assert(!a.picture && (!a.width || (a.width == 1920 && a.height == 1080)));
        for (size_t i = 6; i < n; ++i) {
            buf[i] ^= 0xff;
            a = annexb_analyze(buf, n, true);
            assert((a.width == 0) == (a.height == 0));
            buf[i] ^= 0xff;
        }
    }
}

int main(void) {
    parameter_sets();
    pictures();
    metadata();
    malformed();
    puts("VIDAA Annex B checks passed");
    return 0;
}
