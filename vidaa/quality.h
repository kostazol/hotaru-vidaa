/* Saved selections use zero for the default (720p60, 10 Mbps, 60 ms smoothing). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct { uint8_t resolution, fps, bitrate, smoothing; } VideoQuality;
static inline bool quality_valid(VideoQuality q) {
    return q.resolution < 4 && q.fps < 2 && q.bitrate < 7 && q.smoothing < 3;
}
static inline unsigned quality_height(VideoQuality q) {
    static const unsigned values[] = {720,1080,360,540};
    return values[q.resolution];
}
static inline unsigned quality_fps(VideoQuality q) { return q.fps ? 30 : 60; }
static inline unsigned quality_mbps(VideoQuality q) {
    static const unsigned values[] = {10,15,20,2,4,6,8};
    return values[q.bitrate];
}
static inline unsigned quality_delay(VideoQuality q) {
    static const unsigned values[] = {60,120,0};
    return values[q.smoothing];
}
