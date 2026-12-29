/* vidaa/hotaru_queue.c - translate the two media tracks to Hotaru's bounded copy queues. */
#include "hotaru_queue.h"
#include "../src/media/feeder.h"

#include <stdlib.h>

/* At 60 fps a 200 ms delay occupies 12 slots. Keep room for a burst and
 * retain the old 48 MiB video payload ceiling (plus feeder's 25% headroom).
 * A libchiaki frame of 512 LAN MTU-sized units fits well below 2 MiB.
 * Allow 20 audio blocks of 10 ms for the same delay and 20 more for a burst. */
enum { VIDEO_SLOTS = 24, AUDIO_SLOTS = 40, MAX_VIDEO_BYTES = 2 * 1024 * 1024, MAX_AUDIO_BYTES = 65536 };

struct VidaaMediaQueue {
    feeder_t *video, *audio;
    VidaaVideoConsumer on_video;
    VidaaAudioConsumer on_audio;
    /* A single video producer stages one tag beyond the maximum number
     * of queued and executing callbacks. feeder_push publishes it under
     * the feeder lock. A refused push never reuses a tag held by a worker. */
    struct { unsigned epoch; uint16_t frame; } tags[VIDEO_SLOTS + 1];
    unsigned next_tag;
};

/* An integer status code with zero for success would silently invert the video callback's result. */
_Static_assert(_Generic(&feeder_push, bool (*)(feeder_t *, int, const void *, size_t): 1, default: 0),
               "Review feeder_push ownership and return semantics after the Hotaru update");

static void deliver_video(int tag, uint8_t *data, size_t size, uint32_t pushed_ms, void *user) {
    VidaaMediaQueue *queue = user;
    queue->on_video(data, size, pushed_ms, queue->tags[tag].epoch, queue->tags[tag].frame);
}

static void deliver_audio(int tag, uint8_t *data, size_t size, uint32_t pushed_ms, void *user) {
    VidaaMediaQueue *queue = user;
    queue->on_audio((VidaaAudioType)tag, data, size, pushed_ms);
}

VidaaMediaQueue *hotaru_queue_start(VidaaVideoConsumer video, VidaaAudioConsumer audio) {
    if (!video || !audio) return NULL;
    VidaaMediaQueue *queue = calloc(1, sizeof *queue);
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

bool hotaru_queue_video(VidaaMediaQueue *queue, const uint8_t *data, size_t size,
                        unsigned epoch, uint16_t frame) {
    if (!queue || !data || !size || size > MAX_VIDEO_BYTES) return false;
    unsigned tag = queue->next_tag;
    queue->tags[tag].epoch = epoch;
    queue->tags[tag].frame = frame;
    if (!feeder_push(queue->video, (int)tag, data, size)) return false;
    queue->next_tag = (tag + 1) % (VIDEO_SLOTS + 1);
    return true;
}

bool hotaru_queue_audio(VidaaMediaQueue *queue, VidaaAudioType type, const void *data, size_t size) {
    if (!queue || (!data && size) || (type != VIDAA_AUDIO_FRAME && type != VIDAA_AUDIO_HEADER)) return false;
    return size <= MAX_AUDIO_BYTES && feeder_push(queue->audio, type, data, size);
}

void hotaru_queue_stop(VidaaMediaQueue *queue) {
    if (!queue) return;
    if (queue->video) feeder_stop(queue->video);
    if (queue->audio) feeder_stop(queue->audio);
    free(queue);
}

void hotaru_queue_stats(VidaaMediaQueue *queue, unsigned *dropped, unsigned *depth_max) {
    feeder_stats_t stats = {0};
    if (queue) feeder_stats(queue->video, &stats, false);
    *dropped = stats.dropped;
    *depth_max = stats.depth_max;
}

void hotaru_queue_audio_stats(VidaaMediaQueue *queue, unsigned *dropped, unsigned *depth_max) {
    feeder_stats_t stats = {0};
    if (queue) feeder_stats(queue->audio, &stats, false);
    *dropped = stats.dropped;
    *depth_max = stats.depth_max;
}
