/* Read-only Annex B observations for one access unit or parameter-set packet.
 * No allocation, no decoder state. A missing field is unknown. A Main 10
 * profile or HDR metadata alone cannot tell us the panel's output mode. */
#ifndef HOTARU_ANNEXB_H
#define HOTARU_ANNEXB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { ANNEXB_UNKNOWN, ANNEXB_AVC, ANNEXB_HEVC, ANNEXB_MAIN10 };
typedef struct {
    bool picture, idr, header, sps, vui, pq, bt2020, sei137, sei144;
    unsigned stream, profile, width, height;
} AnnexBInfo;

/* Access the RBSP without copying or changing what goes to the decoder.
 * All counted loops below have syntax limits independent of the bitstream. */
typedef struct {
    const uint8_t *p;
    size_t left;
    unsigned zeros, byte, bits;
    bool bad;
} AnnexBits;

static inline unsigned ab_byte(AnnexBits *r) {
    if (!r->left) {
        r->bad = true;
        return 0;
    }
    unsigned b = *r->p++;
    --r->left;
    if (r->zeros >= 2 && b == 3) {
        if (!r->left || *r->p > 3) {
            r->bad = true;
            return 0;
        }
        r->zeros = 0;
        b = *r->p++;
        --r->left;
    }
    r->zeros = b ? 0 : r->zeros + 1;
    return b;
}

static inline unsigned ab_bits(AnnexBits *r, unsigned n) {
    unsigned v = 0;
    while (n-- && !r->bad) {
        if (!r->bits) {
            r->byte = ab_byte(r);
            r->bits = 8;
        }
        v = (v << 1) | ((r->byte >> --r->bits) & 1);
    }
    return v;
}

static inline unsigned ab_ue(AnnexBits *r, unsigned max) {
    unsigned k = 0;
    while (!r->bad && !ab_bits(r, 1)) {
        if (++k > 30) r->bad = true;
    }
    if (r->bad) return 0;
    unsigned v = (1u << k) - 1 + ab_bits(r, k);
    if (v > max) r->bad = true;
    return r->bad ? 0 : v;
}

/* Both codecs start their VUI with aspect, overscan and signal information. */
static inline void ab_vui(AnnexBits *r, AnnexBInfo *a) {
    if (!ab_bits(r, 1)) return;
    if (ab_bits(r, 1) && ab_bits(r, 8) == 255) ab_bits(r, 32);
    if (ab_bits(r, 1)) ab_bits(r, 1);
    unsigned primaries = 0, transfer = 0;
    if (ab_bits(r, 1)) {
        ab_bits(r, 4);
        if (ab_bits(r, 1)) {
            primaries = ab_bits(r, 8);
            transfer = ab_bits(r, 8);
            ab_bits(r, 8);
        }
    }
    if (!r->bad) {
        a->vui = true;
        a->pq = transfer == 16;
        a->bt2020 = primaries == 9;
    }
}

static inline void ab_crop(AnnexBits *r, AnnexBInfo *a, unsigned w, unsigned h,
                           unsigned chroma, unsigned fields) {
    unsigned x = 0, y = 0;
    if (ab_bits(r, 1)) {
        x = ab_ue(r, 65535);
        x += ab_ue(r, 65535);
        y = ab_ue(r, 65535);
        y += ab_ue(r, 65535);
        if (chroma == 1 || chroma == 2) x *= 2;
        if (chroma == 1) y *= 2;
        y *= fields;
    }
    if (x >= w || y >= h) r->bad = true;
    if (!r->bad) {
        a->width = w - x;
        a->height = h - y;
    }
}

static inline void ab_avc_scaling(AnnexBits *r, unsigned count) {
    for (unsigned i = 0; i < count && !r->bad; ++i) {
        if (!ab_bits(r, 1)) continue;
        unsigned next = 8;
        for (unsigned j = 0; j < (i < 6 ? 16u : 64u) && next && !r->bad; ++j) {
            unsigned code = ab_ue(r, 256);
            unsigned delta = (code & 1) ? (code + 1) / 2 : 0u - code / 2;
            next = (next + delta) & 255;
        }
    }
}

static inline void ab_avc_sps(AnnexBits *r, AnnexBInfo *a) {
    unsigned chroma = 1;
    a->profile = ab_bits(r, 8);
    ab_bits(r, 16);
    ab_ue(r, 31);
    switch (a->profile) {
        case 44: case 83: case 86: case 100: case 110: case 118: case 122:
        case 128: case 134: case 135: case 138: case 139: case 244: {
            chroma = ab_ue(r, 3);
            bool separate = chroma == 3 && ab_bits(r, 1);
            ab_ue(r, 6);
            ab_ue(r, 6);
            ab_bits(r, 1);
            if (ab_bits(r, 1)) ab_avc_scaling(r, chroma == 3 ? 12 : 8);
            if (separate) chroma = 0;
            break;
        }
        case 66: case 77: case 88: break;
        default: return;
    }
    ab_ue(r, 12);
    unsigned poc = ab_ue(r, 2);
    if (!poc) ab_ue(r, 12);
    if (poc == 1) {
        ab_bits(r, 1);
        ab_ue(r, UINT32_MAX);
        ab_ue(r, UINT32_MAX);
        unsigned count = ab_ue(r, 255);
        for (unsigned i = 0; i < count && !r->bad; ++i) ab_ue(r, UINT32_MAX);
    }
    ab_ue(r, 16);
    ab_bits(r, 1);
    unsigned w = (ab_ue(r, 4094) + 1) * 16;
    unsigned h = (ab_ue(r, 4094) + 1) * 16;
    unsigned fields = 2 - ab_bits(r, 1);
    if (fields == 2) ab_bits(r, 1);
    ab_bits(r, 1);
    ab_crop(r, a, w, h * fields, chroma, fields);
    ab_vui(r, a);
}

static inline void ab_hevc_scaling(AnnexBits *r) {
    for (unsigned size = 0; size < 4; ++size) {
        for (unsigned i = 0; i < 6 && !r->bad; i += size == 3 ? 3 : 1) {
            if (!ab_bits(r, 1)) {
                ab_ue(r, i);
                continue;
            }
            if (size > 1) ab_ue(r, 256);
            for (unsigned j = 0; j < (size ? 64u : 16u) && !r->bad; ++j) ab_ue(r, 256);
        }
    }
}

static inline void ab_hevc_refs(AnnexBits *r, unsigned poc_bits) {
    unsigned sets = ab_ue(r, 64), previous = 0;
    for (unsigned i = 0; i < sets && !r->bad; ++i) {
        unsigned count = 0;
        if (i && ab_bits(r, 1)) {
            ab_bits(r, 1);
            ab_ue(r, 32767);
            for (unsigned j = 0; j <= previous; ++j)
                if (ab_bits(r, 1) || ab_bits(r, 1)) ++count;
        } else {
            count = ab_ue(r, 16);
            count += ab_ue(r, 16);
            for (unsigned j = 0; j < count; ++j) {
                ab_ue(r, 32767);
                ab_bits(r, 1);
            }
        }
        if (count > 16) r->bad = true;
        previous = count;
    }
    if (ab_bits(r, 1)) {
        unsigned count = ab_ue(r, 32);
        for (unsigned i = 0; i < count; ++i) ab_bits(r, poc_bits + 1);
    }
}

static inline void ab_hevc_sps(AnnexBits *r, AnnexBInfo *a) {
    ab_bits(r, 4);
    unsigned layers = ab_bits(r, 3);
    ab_bits(r, 4); /* temporal nesting, general profile space and tier */
    unsigned profile = ab_bits(r, 5);
    if (r->bad || layers > 6) return;
    a->profile = profile;
    a->stream = profile == 2 ? ANNEXB_MAIN10 : ANNEXB_HEVC;
    ab_bits(r, 88); /* compatibility, constraints, level */
    unsigned flags[6];
    for (unsigned i = 0; i < layers; ++i) flags[i] = ab_bits(r, 2);
    if (layers) ab_bits(r, 2 * (8 - layers));
    for (unsigned i = 0; i < layers; ++i) {
        if (flags[i] & 2) ab_bits(r, 88);
        if (flags[i] & 1) ab_bits(r, 8);
    }
    ab_ue(r, 15);
    unsigned chroma = ab_ue(r, 3);
    if (chroma == 3 && ab_bits(r, 1)) chroma = 0;
    unsigned w = ab_ue(r, 65535);
    unsigned h = ab_ue(r, 65535);
    ab_crop(r, a, w, h, chroma, 1);
    ab_ue(r, 8);
    ab_ue(r, 8);
    unsigned poc_bits = ab_ue(r, 12) + 4;
    for (unsigned i = ab_bits(r, 1) ? 0 : layers; i <= layers; ++i) {
        ab_ue(r, 15);
        ab_ue(r, 15);
        ab_ue(r, UINT32_MAX);
    }
    for (unsigned i = 0; i < 6; ++i) ab_ue(r, 6);
    if (ab_bits(r, 1) && ab_bits(r, 1)) ab_hevc_scaling(r);
    ab_bits(r, 2);
    if (ab_bits(r, 1)) {
        ab_bits(r, 8);
        ab_ue(r, 3);
        ab_ue(r, 3);
        ab_bits(r, 1);
    }
    ab_hevc_refs(r, poc_bits);
    ab_bits(r, 2);
    ab_vui(r, a);
}

static inline unsigned ab_sei_number(AnnexBits *r) {
    unsigned sum = 0, b;
    do {
        b = ab_byte(r);
        sum += b;
        if (sum > 65535) r->bad = true;
    } while (b == 255 && !r->bad);
    return sum;
}

static inline void ab_sei(AnnexBits *r, AnnexBInfo *a) {
    while (r->left >= 2 && !r->bad) {
        unsigned type = ab_sei_number(r);
        unsigned size = ab_sei_number(r);
        if (r->bad || size > r->left) return;
        for (unsigned i = 0; i < size && !r->bad; ++i) ab_byte(r);
        if (r->bad) return;
        if (type == 137 && size == 24) a->sei137 = true;
        if (type == 144 && size == 4) a->sei144 = true;
    }
}

static inline void ab_nal(const uint8_t *p, size_t n, bool hevc, bool probe, AnnexBInfo *a) {
    if (!n || (*p & 128)) return;
    bool layer0 = n >= 2 && !(*p & 1) && p[1] >= 1 && p[1] <= 7;
    /* A mismatching parameter set still identifies the stream for diagnostics. */
    if ((*p & 31) == 7 && (*p & 0x60)) hevc = false;
    if (layer0 && (*p == 0x40 || *p == 0x42)) hevc = true;
    if (hevc && !layer0) return;
    unsigned type = hevc ? *p >> 1 : *p & 31;
    if (hevc ? type <= 31 : (type >= 1 && type <= 5)) {
        a->picture = true;
        if (hevc ? (type == 19 || type == 20) : type == 5) a->idr = true;
        return;
    }
    unsigned bytes = hevc ? 2 : 1;
    AnnexBits r = {.p = p + bytes, .left = n - bytes};
    if (hevc ? (type == 39 || type == 40) : type == 6) {
        if (!probe) ab_sei(&r, a);
    } else if (hevc ? (type >= 32 && type <= 34) : (type == 7 || type == 8)) {
        a->header = true;
        if (hevc && type == 32 && !a->stream) a->stream = ANNEXB_HEVC;
        if (type != (hevc ? 33u : 7u)) return;
        a->sps = true;
        a->stream = hevc ? ANNEXB_HEVC : ANNEXB_AVC;
        a->width = a->height = a->profile = 0;
        a->vui = a->pq = a->bt2020 = false;
        if (probe) {
            if (hevc && n >= 4) {
                a->profile = p[3] & 31;
                if (a->profile == 2) a->stream = ANNEXB_MAIN10;
            } else if (!hevc && n >= 2) a->profile = p[1];
        } else if (hevc) ab_hevc_sps(&r, a);
        else ab_avc_sps(&r, a);
    }
}

static inline AnnexBInfo ab_scan(const uint8_t *data, size_t size, bool hevc, bool probe) {
    AnnexBInfo a = {0};
    if (!data || size < 4) return a;
    const uint8_t *end = data + size, *start = NULL, *p = data + 2;
    while (p < end && (p = (const uint8_t *)memchr(p, 1, (size_t)(end - p)))) {
        if (!p[-1] && !p[-2]) {
            const uint8_t *stop = p - 2;
            if (!probe && start && start < stop) {
                if (!stop[-1]) --stop; /* four-byte start code */
                ab_nal(start, (size_t)(stop - start), hevc, false, &a);
            }
            start = p + 1;
            if (probe) {
                ab_nal(start, (size_t)(end - start), hevc, true, &a);
                if (a.picture) return a;
            }
        }
        ++p;
    }
    if (!probe && start && start < end) ab_nal(start, (size_t)(end - start), hevc, false, &a);
    return a;
}

/* Network callback: identify the stream and stop at the first VCL NAL. */
static inline AnnexBInfo annexb_probe(const uint8_t *data, size_t size, bool hevc) {
    return ab_scan(data, size, hevc, true);
}

/* Decoder worker: include dimensions, colour and SEI even after a picture. */
static inline AnnexBInfo annexb_analyze(const uint8_t *data, size_t size, bool hevc) {
    return ab_scan(data, size, hevc, false);
}

#endif
