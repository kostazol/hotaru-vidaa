/* vidaa/pad.h - Nonexclusive evdev input for the TV menu and one remote-play controller. */
#ifndef LANPAD_PAD_H
#define LANPAD_PAD_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LP_NONE, LP_UP, LP_DOWN, LP_LEFT, LP_RIGHT, LP_OK, LP_BACK, LP_HOME,
    LP_0, LP_1, LP_2, LP_3, LP_4, LP_5, LP_6, LP_7, LP_8, LP_9
} LpKey;

typedef struct {
    uint32_t buttons;
    int16_t lx, ly, rx, ry;
    uint8_t l2, r2;
} LpPad;

/* Poll on the UI thread. Always fills state, neutral when disconnected.
 * While streaming only the TV remote can request Back or Home. */
LpKey pad_poll(bool streaming, LpPad *state);
void pad_close(void);

#endif
