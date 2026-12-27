/* vidaa/pad.h - evdev input for the TV remote and exclusive capture of one controller. */
#ifndef HOTARU_PAD_H
#define HOTARU_PAD_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    VIDAA_NONE, VIDAA_UP, VIDAA_DOWN, VIDAA_LEFT, VIDAA_RIGHT, VIDAA_OK, VIDAA_BACK, VIDAA_HOME,
    VIDAA_0, VIDAA_1, VIDAA_2, VIDAA_3, VIDAA_4, VIDAA_5, VIDAA_6, VIDAA_7, VIDAA_8, VIDAA_9
} VidaaKey;

typedef struct {
    uint32_t buttons;
    int16_t lx, ly, rx, ry;
    uint8_t l2, r2;
} VidaaPad;

/* Poll on the UI thread. Always fills state, neutral when disconnected.
 * While streaming only the TV remote can request Back or Home. */
VidaaKey pad_poll(bool streaming, VidaaPad *state);
void pad_close(void);
void pad_capture_status(unsigned *grabbed, unsigned *failed);

#endif
