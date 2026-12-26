/* vidaa/hotaru_queue.c - translate the two media tracks to Hotaru's bounded copy queues. */
#include "hotaru_queue.h"
#include "../src/media/feeder.h"

#include <stdlib.h>

enum { VIDEO_SLOTS = 6, AUDIO_SLOTS = 10, MAX_VIDEO_BYTES = 4 * 1024 * 1024, MAX_AUDIO_BYTES = 65536 };

struct LpMediaQueue {
    feeder_t *video, *audio;
    LpVideoConsumer on_video;
    LpAudioConsumer on_audio;
};

/* An integer status code with zero for success would silently invert the video callback's result. */
_Static_assert(_Generic(&feeder_push, bool (*)(feeder_t *, int, const void *, size_t): 1, default: 0),
               "Review feeder_push ownership and return semantics after the Hotaru update");

static void deliver_video(int tag, uint8_t *data, size_t size, uint32_t pushed_ms, void *user) {
    (void)tag;
    LpMediaQueue *queue = user;
    queue->on_video(data, size, pushed_ms);
}

static void deliver_audio(int tag, uint8_t *data, size_t size, uint32_t pushed_ms, void *user) {
    (void)pushed_ms;
    LpMediaQueue *queue = user;
    queue->on_audio((LpAudioType)tag, data, size);
}

LpMediaQueue *hotaru_queue_start(LpVideoConsumer video, LpAudioConsumer audio) {
    if (!video || !audio) return NULL;
    LpMediaQueue *queue = calloc(1, sizeof *queue);
    if (!queue) return NULL;
    queue->on_video = video;
    queue->on_audio = audio;
    queue->video = feeder_start("video", VIDEO_SLOTS, deliver_video, queue);
    if (queue->video) queue->audio = feeder_start("audio", AUDIO_SLOTS, deliver_audio, queue);
    if (!queue->audio) {
        hotaru_queue_stop(queue);
        return NULL;
    }
    return queue;
}

bool hotaru_queue_video(LpMediaQueue *queue, const uint8_t *data, size_t size) {
    return queue && data && size && size <= MAX_VIDEO_BYTES && feeder_push(queue->video, 0, data, size);
}

bool hotaru_queue_audio(LpMediaQueue *queue, LpAudioType type, const void *data, size_t size) {
    if (!queue || (!data && size) || (type != LP_AUDIO_FRAME && type != LP_AUDIO_HEADER)) return false;
    return size <= MAX_AUDIO_BYTES && feeder_push(queue->audio, type, data, size);
}

void hotaru_queue_stop(LpMediaQueue *queue) {
    if (!queue) return;
    if (queue->video) feeder_stop(queue->video);
    if (queue->audio) feeder_stop(queue->audio);
    free(queue);
}
