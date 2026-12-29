/* vidaa/media.h - single-session VIDAA video and PCM output. */
#ifndef HOTARU_MEDIA_H
#define HOTARU_MEDIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Open before starting the feeders. Video is required, ALSA is optional. */
bool media_open(unsigned width, unsigned height, unsigned fps, bool hevc);
unsigned media_shown(void);

typedef struct {
    /* First MI readiness event (zero until received), elapsed since first
     * picture submission, and successful transition to playback. */
    uint32_t ready, ready_ms, resumed;
    /* MI presentation clock readings, forward steps and last PTS gap.
     * These are driver observations, not end-to-end delay or displayed FPS. */
    uint32_t clock_samples, clock_advances, lag_ms, clock_valid;
    /* ALSA-reported queue delay. Zero samples means no usable measurement. */
    uint32_t pcm_ms, pcm_samples, pcm_peak_ms, pcm_underruns;
} MediaStats;

/* UI-safe snapshot. No driver calls, counter resets or worker synchronization. */
MediaStats media_stats(void);

/* Current ALSA delay in ms, or -1 if unavailable. Audio worker only. */
int media_pcm_delay(void);

/* Open just PCM for software playback. Keeps the MI error from media_open(). */
bool media_open_audio(void);

/* Read before starting workers or after joining them. The diagnostic (up to 26
 * ASCII characters) and the MM_Open busy flag survive close until media_open(). */
const char *media_error(void);
bool media_busy(void);

/* Both calls below borrow their input until return. Use one worker per track,
 * never the network thread. A false result means that the buffer was not accepted. */

/* Only pictures advance the scheduled presentation timeline. Standalone
 * Annex B parameter sets and SEI still get increasing packet timestamps. */
bool media_video(const uint8_t *data, size_t size, uint32_t scheduled_ms, bool picture);

/* 48 kHz interleaved little-endian stereo. One frame contains two samples. */
bool media_audio(const int16_t *samples, size_t frames);

/* Join both feeders before closing. Safe after failed open or repeated close. */
void media_close(void);

#endif
