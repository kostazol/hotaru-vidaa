/* vidaa/media.h - single-session VIDAA video and PCM output. */
#ifndef HOTARU_MEDIA_H
#define HOTARU_MEDIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Open before starting the feeders. Video is required, ALSA is optional. */
bool media_open(unsigned width, unsigned height, unsigned fps, bool hevc);
unsigned media_shown(void);

/* Open just PCM for software playback. Keeps the MI error from media_open(). */
bool media_open_audio(void);

/* Read before starting workers or after joining them. The diagnostic (up to 26
 * ASCII characters) and the MM_Open busy flag survive close until media_open(). */
const char *media_error(void);
bool media_busy(void);

/* Both calls below borrow their input until return. Use one worker per track,
 * never the network thread. A false result means that the buffer was not accepted. */

/* Unmodified H.264 or HEVC Annex B data including parameter sets and SEI. */
bool media_video(const uint8_t *data, size_t size, uint32_t arrival_ms);

/* 48 kHz interleaved little-endian stereo. One frame contains two samples. */
bool media_audio(const int16_t *samples, size_t frames);

/* Join both feeders before closing. Safe after failed open or repeated close. */
void media_close(void);

#endif
