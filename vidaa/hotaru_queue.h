/* vidaa/hotaru_queue.h - asynchronous delivery of one session's encoded video and audio. */
#ifndef VIDAA_HOTARU_QUEUE_H
#define VIDAA_HOTARU_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VidaaMediaQueue VidaaMediaQueue;
typedef enum { VIDAA_AUDIO_FRAME, VIDAA_AUDIO_HEADER } VidaaAudioType;
typedef void (*VidaaVideoConsumer)(const uint8_t *data, size_t size, uint32_t arrival_ms,
                                   unsigned epoch, uint16_t frame);
typedef void (*VidaaAudioConsumer)(VidaaAudioType type, uint8_t *data, size_t size, uint32_t arrival_ms);

/* Each consumer runs on its own worker, in submission order, and borrows the bytes only during the call.
 * Both timestamps are captured on submission. Audio headers share the FIFO with their Opus packets. */
VidaaMediaQueue *hotaru_queue_start(VidaaVideoConsumer video, VidaaAudioConsumer audio);

/* Copies from the receive thread. Returns false on overflow or invalid input, without waiting for playback. */
bool hotaru_queue_video(VidaaMediaQueue *queue, const uint8_t *data, size_t size,
                        unsigned epoch, uint16_t frame);
bool hotaru_queue_audio(VidaaMediaQueue *queue, VidaaAudioType type, const void *data, size_t size);
void hotaru_queue_stats(VidaaMediaQueue *queue, unsigned *dropped, unsigned *depth_max);
void hotaru_queue_audio_stats(VidaaMediaQueue *queue, unsigned *dropped, unsigned *depth_max);

/* Call after the receive thread has stopped. Discards pending buffers and joins the workers before returning. */
void hotaru_queue_stop(VidaaMediaQueue *queue);

#endif
