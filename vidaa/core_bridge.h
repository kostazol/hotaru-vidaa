/* C boundary shared by the TV runtime and the newer C++23 protocol library. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
#include "remote.h"

typedef struct {
    uint32_t channels, rate, frames;
    bool raw_pcm;
} CoreAudioFormat;

typedef struct {
    void (*paired)(const Pair *, void *);
    void (*event)(Result, int, void *);
    bool (*video)(const uint8_t *, size_t, int32_t, bool, void *);
    void (*gap)(void *);
    void (*format)(CoreAudioFormat, void *);
    bool (*audio)(const uint8_t *, size_t, void *);
    void (*haptics)(const uint8_t *, size_t, void *);
    void (*rumble)(uint8_t, uint8_t, void *);
    void (*triggers)(const TriggerEffects *, void *);
    void (*blocked)(bool, void *);
} CoreCallbacks;

typedef struct {
    uint64_t video_units, keyframes;
    bool available, connecting;
} CoreStats;

bool core_init(void);
bool core_pair_start(const Pair *, uint32_t, const CoreCallbacks *, void *);
bool core_wake(const Pair *);
Result core_start(const Pair *, unsigned height, unsigned fps, unsigned mbps,
                  unsigned codec, const CoreCallbacks *, void *);
void core_input(const VidaaPad *);
void core_pin(const char *);
bool core_request_idr(void);
bool core_rest(void);
bool core_connecting(void);
CoreStats core_stats(void);
void core_stop(void);
#ifdef __cplusplus
}
#endif
