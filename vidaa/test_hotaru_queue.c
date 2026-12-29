/* vidaa/test_hotaru_queue.c - exercise the real Hotaru workers with stalled media consumers. */
#define _POSIX_C_SOURCE 200809L
#include "hotaru_queue.h"
#include "runtime.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

enum { VIDEO_LIMIT = 2 * 1024 * 1024, AUDIO_LIMIT = 65536 };
enum { AUDIO_LEAD = 20, AUDIO_BURST = 20, AUDIO_TOTAL = AUDIO_LEAD + AUDIO_BURST };
static uint8_t g_packet[VIDEO_LIMIT + 1];
static atomic_uint g_time;
static pthread_t g_producer;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_changed = PTHREAD_COND_INITIALIZER;

typedef struct {
    pthread_t worker;
    bool entered, released;
    unsigned received;
} Track;
static Track g_audio, g_video;

/* The SDL compatibility layer timestamps accepted packets with this clock. */
uint32_t vidaa_time(void) { return atomic_load(&g_time); }

static void consume(Track *track, const uint8_t *data, size_t size, VidaaAudioType type, uint32_t arrival) {
    pthread_mutex_lock(&g_lock);
    if (!track->received) {
        track->worker = pthread_self();
        assert(!pthread_equal(g_producer, track->worker));
    }
    /* Finish the format header so the first stalled callback holds a real audio block. */
    if (!track->entered && (track == &g_video || track->received)) {
        track->entered = true;
        pthread_cond_broadcast(&g_changed);
    }
    assert(pthread_equal(track->worker, pthread_self()));
    while (track->entered && !track->released) pthread_cond_wait(&g_changed, &g_lock);
    unsigned index = track->received++;
    bool video = track == &g_video;
    assert(size == (index == 1 ? (video ? VIDEO_LIMIT : AUDIO_LIMIT) : 2));
    assert(data[0] == index && data[size - 1] == (video ? 0x65 : 0x55));
    assert(arrival == UINT32_MAX - 2u + index);
    if (!video) assert(type == (index == 0 ? VIDAA_AUDIO_HEADER : VIDAA_AUDIO_FRAME));
    pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_lock);
}

static void video(const uint8_t *data, size_t size, uint32_t arrival, unsigned epoch, uint16_t frame) {
    assert(epoch == (unsigned)data[0] + 65537);
    assert(frame == (uint16_t)(65530u + data[0]));
    consume(&g_video, data, size, VIDAA_AUDIO_FRAME, arrival);
}

static void audio(VidaaAudioType type, uint8_t *data, size_t size, uint32_t arrival) {
    consume(&g_audio, data, size, type, arrival);
}

static bool try_submit(VidaaMediaQueue *queue, Track *track, unsigned index) {
    bool is_video = track == &g_video;
    size_t size = index == 1 ? (is_video ? VIDEO_LIMIT : AUDIO_LIMIT) : 2;
    g_packet[0] = (uint8_t)index;
    g_packet[size - 1] = is_video ? 0x65 : 0x55;
    atomic_store(&g_time, UINT32_MAX - 2u + index);
    bool accepted = is_video ?
        hotaru_queue_video(queue, g_packet, size, index + 65537, (uint16_t)(65530u + index)) :
        hotaru_queue_audio(queue, index ? VIDAA_AUDIO_FRAME : VIDAA_AUDIO_HEADER, g_packet, size);
    /* A successful submission must own a copy even if the worker has not read it yet. */
    g_packet[0] = g_packet[size - 1] = 0xff;
    atomic_store(&g_time, 42);
    return accepted;
}

static void submit(VidaaMediaQueue *queue, Track *track, unsigned index) {
    assert(try_submit(queue, track, index));
}

static void release_and_wait(Track *track, unsigned count) {
    pthread_mutex_lock(&g_lock);
    track->released = true;
    pthread_cond_broadcast(&g_changed);
    while (track->received < count) pthread_cond_wait(&g_changed, &g_lock);
    assert(track->received == count);
    pthread_mutex_unlock(&g_lock);
}

static void check_session(void) {
    g_video = g_audio = (Track){ 0 };
    VidaaMediaQueue *queue = hotaru_queue_start(video, audio);
    assert(queue);
    assert(!hotaru_queue_video(queue, NULL, 0, 0, 0));
    assert(!hotaru_queue_video(queue, g_packet, 0, 0, 0));
    assert(!hotaru_queue_video(queue, NULL, 1, 0, 0));
    assert(!hotaru_queue_audio(queue, VIDAA_AUDIO_HEADER, NULL, 1));
    assert(!hotaru_queue_video(queue, g_packet, VIDEO_LIMIT + 1, 0, 0));
    assert(!hotaru_queue_audio(queue, VIDAA_AUDIO_FRAME, g_packet, AUDIO_LIMIT + 1));

    submit(queue, &g_video, 0);
    submit(queue, &g_audio, 0);
    submit(queue, &g_audio, 1);
    pthread_mutex_lock(&g_lock);
    while (!g_video.entered || !g_audio.entered) pthread_cond_wait(&g_changed, &g_lock);
    assert(!pthread_equal(g_video.worker, g_audio.worker));
    pthread_mutex_unlock(&g_lock);

    /* An executing callback still occupies one slot. Backpressure must never block the producer. */
    for (unsigned i = 1; i < 24; i++) submit(queue, &g_video, i);
    assert(!hotaru_queue_video(queue, g_packet, 2, 0, 0));
    /* A 200 ms lead of 10 ms blocks followed by an equally large arrival burst. */
    for (unsigned i = 2; i <= AUDIO_LEAD; ++i) submit(queue, &g_audio, i);
    unsigned accepted = 0;
    for (unsigned i = AUDIO_LEAD + 1; i <= AUDIO_TOTAL; ++i)
        accepted += try_submit(queue, &g_audio, i);
    unsigned drops, peak;
    hotaru_queue_audio_stats(queue, &drops, &peak);
    if (drops) fprintf(stderr, "Audio burst accepted %u/%u, dropped %u, peak %u\n",
                       accepted, AUDIO_BURST, drops, peak);
    assert(accepted == AUDIO_BURST && drops == 0 && peak == AUDIO_TOTAL);
    assert(!try_submit(queue, &g_audio, AUDIO_TOTAL + 1));
    release_and_wait(&g_audio, AUDIO_TOTAL + 1); /* header plus all 40 blocks */
    assert(!hotaru_queue_video(queue, g_packet, 2, 0, 0));
    hotaru_queue_stats(queue, &drops, &peak);
    assert(drops == 2 && peak == 24);
    hotaru_queue_audio_stats(queue, &drops, &peak);
    assert(drops == 1 && peak == AUDIO_TOTAL);
    release_and_wait(&g_video, 24);

    /* Both rings wrap and accept new input after a full queue refused a packet. */
    submit(queue, &g_video, 24);
    submit(queue, &g_audio, AUDIO_TOTAL + 1);
    release_and_wait(&g_audio, AUDIO_TOTAL + 2);
    release_and_wait(&g_video, 25);
    submit(queue, &g_video, 25);
    release_and_wait(&g_video, 26);
    hotaru_queue_stop(queue);
    assert(g_audio.received == AUDIO_TOTAL + 2 && g_video.received == 26);
}

int main(void) {
    alarm(20); /* fail a blocking implementation even if it stalls inside push or join */
    g_producer = pthread_self();
    assert(!hotaru_queue_start(NULL, audio));
    assert(!hotaru_queue_start(video, NULL));
    hotaru_queue_stop(NULL);
    check_session();
    check_session();
    puts("PASS: threaded media queues, ownership, FIFO, timestamps, limits, backpressure and restart");
    return 0;
}
