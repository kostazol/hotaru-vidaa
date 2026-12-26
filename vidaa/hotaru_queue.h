/* vidaa/hotaru_queue.h - asynchronous delivery of one session's encoded video and audio. */
#ifndef LANPAD_HOTARU_QUEUE_H
#define LANPAD_HOTARU_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct LpMediaQueue LpMediaQueue;
typedef enum { LP_AUDIO_FRAME, LP_AUDIO_HEADER } LpAudioType;
typedef void (*LpVideoConsumer)(const uint8_t *data, size_t size, uint32_t arrival_ms);
typedef void (*LpAudioConsumer)(LpAudioType type, uint8_t *data, size_t size);

/* Each consumer runs on its own worker, in submission order, and borrows the bytes only during the call.
 * The video timestamp is captured on submission. Audio headers share the FIFO with their Opus packets. */
LpMediaQueue *hotaru_queue_start(LpVideoConsumer video, LpAudioConsumer audio);

/* Copies from the receive thread. Returns false on overflow or invalid input, without waiting for playback. */
bool hotaru_queue_video(LpMediaQueue *queue, const uint8_t *data, size_t size);
bool hotaru_queue_audio(LpMediaQueue *queue, LpAudioType type, const void *data, size_t size);

/* Call after the receive thread has stopped. Discards pending buffers and joins the workers before returning. */
void hotaru_queue_stop(LpMediaQueue *queue);

#endif
