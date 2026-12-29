/* E-EDID 1.x, CTA-861 revision 3+ data block collections.
 * 0 unknown, 1 PQ with static metadata Type 1, 2 other static HDR capabilities.
 * The caller must identify the internal panel before using this result. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline unsigned panel_edid_hdr(const uint8_t *bytes, size_t size) {
    static const uint8_t header[] = {0, 255, 255, 255, 255, 255, 255, 0};
    if (!bytes || size < 128 || memcmp(bytes, header, sizeof header) ||
        bytes[18] != 1 || size != (1u + bytes[126]) * 128u) return 0;

    unsigned result = 0;
    for (size_t offset = 0; offset < size; offset += 128) {
        const uint8_t *block = bytes + offset;
        unsigned sum = 0;
        for (unsigned i = 0; i < 128; ++i) sum += block[i];
        if (!sum || (sum & 255)) return 0;
        if (!offset || block[0] != 2 || block[1] < 3) continue;

        unsigned end = block[2]; /* Start of detailed timings, excluding checksum. */
        if (!end) continue;
        if (end < 4 || end > 127) return 0;
        for (unsigned pos = 4; pos < end; ) {
            unsigned tag = block[pos] >> 5, length = block[pos] & 31;
            const uint8_t *data = block + pos + 1;
            pos += 1 + length;
            if (pos > end) return 0;
            if (tag != 7) continue;
            if (!length) return 0;
            /* An extension count override could indicate an incomplete read. */
            if (data[0] == 0x78 && (length != 2 || data[1] != bytes[126])) return 0;
            if (data[0] != 6) continue;
            if (length < 3) return 0;
            if ((data[1] & 4) && (data[2] & 1)) result = 1;
            else if (!result) result = 2;
        }
    }
    return result;
}
