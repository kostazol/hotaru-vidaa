/* vidaa/pad.h - evdev input for the TV remote and up to four controllers. */
#ifndef HOTARU_PAD_H
#define HOTARU_PAD_H

#include <stdbool.h>
#include <stdint.h>
#include "dualsense.h"

typedef enum {
    VIDAA_NONE, VIDAA_UP, VIDAA_DOWN, VIDAA_LEFT, VIDAA_RIGHT, VIDAA_OK, VIDAA_BACK, VIDAA_HOME,
    VIDAA_0, VIDAA_1, VIDAA_2, VIDAA_3, VIDAA_4, VIDAA_5, VIDAA_6, VIDAA_7, VIDAA_8, VIDAA_9,
    VIDAA_L1, VIDAA_R1
} VidaaKey;

enum { VIDAA_PAD_TOUCH = 16384u };

typedef struct {
    uint32_t buttons;
    int16_t lx, ly, rx, ry;
    uint8_t l2, r2;
    bool touch_down, motion;
    uint16_t touch_x, touch_y;
    uint32_t motion_seq, motion_ts; /* microseconds, wraps at 32 bits */
    float gyro_x, gyro_y, gyro_z; /* radians/s */
    float accel_x, accel_y, accel_z; /* g */
} VidaaPad;

typedef struct {
    bool connected, touch, motion, rumble;
    uint32_t scan_us, gap_ms; /* latest input scan, peak poll interval during play */
    DualSenseStatus ds;
} PadStatus;

#define VIDAA_MAX_PADS 4
typedef struct {
    uint32_t serial; /* Changes at attachment, zero for an empty slot. */
    int percent; /* 0..100, or -1 if unavailable */
    bool charging;
} PadBattery;

/* Poll on the UI thread. Always fills state, neutral when disconnected.
 * The remote and the Share + Options chord can request the stream menu. */
typedef enum { PAD_UI, PAD_PLAY, PAD_OVERLAY } PadMode;
VidaaKey pad_poll(PadMode mode, VidaaPad *state);
PadStatus pad_status(void);
/* UI thread, cached by pad_poll. No I/O or output worker locks. */
void pad_batteries(PadBattery out[VIDAA_MAX_PADS]);
void pad_rumble(uint8_t left, uint8_t right);
unsigned pad_slot_count(void);
unsigned pad_slot_mask(void);
bool pad_slot_poll(unsigned slot, VidaaPad *state);
bool pad_slot_is_dualsense(unsigned slot);
PadStatus pad_slot_status(unsigned slot);
void pad_slot_rumble(unsigned slot, uint8_t left, uint8_t right);
void pad_close(void);
void pad_capture_status(unsigned *grabbed, unsigned *failed);

#endif
