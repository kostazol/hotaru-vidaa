/* vidaa/media.h - single-session VIDAA video and PCM output. */
#ifndef LANPAD_MEDIA_H
#define LANPAD_MEDIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Open before starting the feeders. Video is required, ALSA is optional.
 * Both calls below borrow their input until return. Use one worker per track,
 * never the network thread. A false result means that the buffer was not accepted. */
bool media_open(void);

/* One H.264 Annex B unit, 1280x720 at 60 Hz. Arrival uses a wrapping millisecond clock. */
bool media_video(const uint8_t *data, size_t size, uint32_t arrival_ms);

/* 48 kHz interleaved little-endian stereo. One frame contains two samples. */
bool media_audio(const int16_t *samples, size_t frames);

/* Join both feeders before closing. Safe after failed open or repeated close. */
void media_close(void);

#endif
