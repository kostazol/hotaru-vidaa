/* Keep the saved indices stable, including explicit H.264 and 60 ms selections. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { STREAM_AVC, STREAM_HEVC, STREAM_HDR, STREAM_CODEC_COUNT };
/* Keep the final byte for HT04-HT07 compatibility. Core owns the UDP buffer. */
typedef struct { uint8_t resolution, fps, bitrate, smoothing, codec, stock_buffer; } VideoQuality;
/* Keep the original HT02 indexes on disk, step through the menu in Mbps order. */
static const uint8_t quality_rates[] = {10,15,20,2,4,6,8,12,25,30,40,50};
enum { QUALITY_AUTO = 6, AUTO_DELAY_COMMAND = 201 };
static const uint8_t quality_delays[] = {60,120,0,150,200,100,200};
static inline VideoQuality quality_default(void) {
    VideoQuality quality = {0, 0, 0, QUALITY_AUTO, STREAM_HEVC, 0};
    return quality;
}
static inline bool quality_valid(VideoQuality q) {
    return q.resolution < 4 && q.fps < 2 && q.bitrate < sizeof quality_rates &&
           q.smoothing < sizeof quality_delays && q.codec < STREAM_CODEC_COUNT && q.stock_buffer < 2;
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
    return quality_delays[q.smoothing];
}
static inline unsigned quality_delay_command(VideoQuality q) {
    return q.smoothing == QUALITY_AUTO ? AUTO_DELAY_COMMAND : quality_delay(q);
}
static inline uint8_t quality_step_delay(unsigned index, int direction) {
    static const uint8_t order[] = {2,0,5,1,3,4,QUALITY_AUTO};
    for (unsigned i = 0; i < sizeof order; ++i)
        if (order[i] == index)
            return order[(i + (direction < 0 ? sizeof order - 1 : 1)) % sizeof order];
    return 0;
}
/* Hotaru's three LAN profiles. Do not silently change the codec, pacing or
 * UDP buffer when comparing bitrates on the same display. */
static inline unsigned quality_preset(VideoQuality q) {
    if (q.fps || q.resolution > 1) return 0;
    if (!q.resolution) return q.bitrate == 6 ? 1 : 0;
    return q.bitrate == 1 ? 2 : q.bitrate == 9 ? 3 : 0;
}
static inline void quality_set_preset(VideoQuality *q, unsigned preset) {
    static const uint8_t bitrate[] = {0,6,1,9};
    if (!preset || preset >= sizeof bitrate) return;
    q->fps = 0;
    q->resolution = preset != 1;
    q->bitrate = bitrate[preset];
}
