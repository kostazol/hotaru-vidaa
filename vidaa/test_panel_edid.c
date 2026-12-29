#include "panel_edid.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void checksum(uint8_t *block) {
    unsigned sum = 0;
    for (unsigned i = 0; i < 127; ++i) sum += block[i];
    block[127] = (uint8_t)(0u - sum);
}

int main(void) {
    uint8_t bytes[384] = {0, 255, 255, 255, 255, 255, 255, 0, [18] = 1, 4};
    uint8_t *cta = bytes + 128, *last = bytes + 256;
    checksum(bytes);
    assert(!panel_edid_hdr(NULL, 256) && !panel_edid_hdr(bytes, 128));
    bytes[126] = 1;
    checksum(bytes);
    memcpy(cta, (uint8_t[]){2, 3, 10, 0, 0x41, 16, 0xe3, 6, 4, 1}, 10);
    checksum(cta);
    for (size_t n = 0; n <= sizeof bytes; ++n)
        assert(panel_edid_hdr(bytes, n) == (n == 256));
    for (size_t i = 0; i < 256; ++i) {
        bytes[i] ^= 1;
        assert(!panel_edid_hdr(bytes, 256));
        bytes[i] ^= 1;
    }
    bytes[3] = 0;
    checksum(bytes);
    assert(!panel_edid_hdr(bytes, 256));
    bytes[3] = 255;
    bytes[18] = 2;
    checksum(bytes);
    assert(!panel_edid_hdr(bytes, 256));
    bytes[18] = 1;
    checksum(bytes);

    /* HLG alone, PQ without Type 1, and PQ with additional advertised bits. */
    cta[8] = 8;
    checksum(cta);
    assert(panel_edid_hdr(bytes, 256) == 2);
    cta[8] = 4;
    cta[9] = 2;
    checksum(cta);
    assert(panel_edid_hdr(bytes, 256) == 2);
    cta[8] = 13;
    cta[9] = 1;
    cta[2] = 13;
    cta[6] = 0xe6;
    checksum(cta);
    assert(panel_edid_hdr(bytes, 256) == 1);
    cta[7] = 7; /* A different extended tag. */
    checksum(cta);
    assert(!panel_edid_hdr(bytes, 256));
    cta[7] = 6;
    cta[1] = 2;
    checksum(cta);
    assert(!panel_edid_hdr(bytes, 256));
    cta[1] = 3;
    for (unsigned end = 0; end < 256; ++end) {
        cta[2] = (uint8_t)end;
        checksum(cta);
        assert(panel_edid_hdr(bytes, 256) == (end >= 13 && end <= 127));
    }

    /* Require both bits in the same data block. Validate all blocks even
     * after a match, including unrelated extensions and trailing data. */
    bytes[126] = 2;
    checksum(bytes);
    cta[2] = 13;
    cta[9] = 0;
    checksum(cta);
    memcpy(last, (uint8_t[]){2, 3, 8, 0, 0xe3, 6, 8, 1}, 8);
    checksum(last);
    assert(panel_edid_hdr(bytes, sizeof bytes) == 2);
    last[6] = 4;
    checksum(last);
    assert(panel_edid_hdr(bytes, sizeof bytes) == 1);
    cta[9] = 1;
    checksum(cta);
    last[6] = 8;
    checksum(last);
    assert(panel_edid_hdr(bytes, sizeof bytes) == 1);
    last[0] = 0x70;
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    checksum(last);
    assert(panel_edid_hdr(bytes, sizeof bytes) == 1);
    memset(last, 0, 128);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    memcpy(last, (uint8_t[]){2, 3, 8, 0, 0xe3, 6, 4, 1}, 8);
    last[2] = 9;
    last[8] = 0x41; /* Truncated data block after valid HDR. */
    checksum(last);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    last[2] = 7;
    last[4] = 0xe2; /* Both metadata bytes are mandatory. */
    checksum(last);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    last[2] = 128; /* Invalid offset cannot hide behind an earlier match. */
    checksum(last);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    last[2] = 5;
    last[4] = 0xe0;
    checksum(last);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    /* A larger HF-EEODB extension count signals missing bytes. */
    memcpy(cta, (uint8_t[]){2, 3, 11, 0, 0xe2, 0x78, 3, 0xe3, 6, 4, 1}, 11);
    checksum(cta);
    memcpy(last, (uint8_t[]){2, 3, 4, 0}, 4);
    checksum(last);
    assert(!panel_edid_hdr(bytes, sizeof bytes));
    cta[6] = 2;
    checksum(cta);
    assert(panel_edid_hdr(bytes, sizeof bytes) == 1);
    puts("PASS: panel EDID, CTA static HDR, PQ and Type 1");
    return 0;
}
