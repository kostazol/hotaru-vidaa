/* Saved selections use zero for the default (720p60, 10 Mbps, 60 ms smoothing). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { STREAM_AVC, STREAM_HEVC, STREAM_HDR, STREAM_CODEC_COUNT };
typedef struct { uint8_t resolution, fps, bitrate, smoothing, codec; } VideoQuality;
/* Keep the original HT02 indexes on disk, step through the menu in Mbps order. */
static const uint8_t quality_rates[] = {10,15,20,2,4,6,8,12,25,30,40,50};
static inline bool quality_valid(VideoQuality q) {
    return q.resolution < 4 && q.fps < 2 && q.bitrate < sizeof quality_rates &&
           q.smoothing < 3 && q.codec < STREAM_CODEC_COUNT;
}
static inline const char *quality_codec_name(unsigned codec) {
    static const char *const names[] = {"H.264", "H.265", "H.265 HDR"};
    return codec < STREAM_CODEC_COUNT ? names[codec] : "-";
}
static inline uint8_t quality_step_bitrate(unsigned index, int direction) {
    static const uint8_t order[] = {3,4,5,6,0,7,1,2,8,9,10,11};
    for (unsigned i = 0; i < sizeof order; ++i)
        if (order[i] == index)
            return order[(i + (direction < 0 ? sizeof order - 1 : 1)) % sizeof order];
    return 0;
}
static inline unsigned quality_height(VideoQuality q) {
    static const unsigned values[] = {720,1080,360,540};
    return values[q.resolution];
}
static inline unsigned quality_fps(VideoQuality q) { return q.fps ? 30 : 60; }
static inline unsigned quality_mbps(VideoQuality q) {
    return quality_rates[q.bitrate];
}
static inline unsigned quality_delay(VideoQuality q) {
    static const unsigned values[] = {60,120,0};
    return values[q.smoothing];
}
