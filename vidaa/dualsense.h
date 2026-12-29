/* Only the grabbed controller's output is used. Identities stay local. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t bus, vendor, product;
    char unique[80], physical[80];
} DualSenseIdentity;
typedef struct { uint8_t left[11], right[11]; } TriggerEffects;
typedef struct {
    bool set_rgb, set_player;
    uint8_t red, green, blue, player;
} DualSenseLed;
typedef struct {
    bool triggers, hd;
    unsigned effects_received, effects, haptics_received, haptic_reports, errors, dropped;
} DualSenseStatus;

#define DUALSENSE_SLOTS 4

void dualsense_attach(const DualSenseIdentity *identity);
void dualsense_detach(void);
void dualsense_play(bool active, bool haptics);
void dualsense_reset(void);
void dualsense_trigger(const TriggerEffects *effects);
void dualsense_lightbar(uint8_t red, uint8_t green, uint8_t blue);
void dualsense_player_leds(uint8_t player);
void dualsense_samples(const uint8_t *pcm, size_t bytes);
DualSenseStatus dualsense_status(void);
void dualsense_attach_slot(unsigned slot, const DualSenseIdentity *identity);
void dualsense_detach_slot(unsigned slot);
void dualsense_play_slot(unsigned slot, bool active, bool haptics);
void dualsense_reset_slot(unsigned slot);
void dualsense_trigger_slot(unsigned slot, const TriggerEffects *effects);
void dualsense_lightbar_slot(unsigned slot, uint8_t red, uint8_t green, uint8_t blue);
void dualsense_player_leds_slot(unsigned slot, uint8_t player);
void dualsense_samples_slot(unsigned slot, const uint8_t *pcm, size_t bytes);
DualSenseStatus dualsense_status_slot(unsigned slot);
size_t dualsense_output_report(uint8_t out[78], bool bluetooth, unsigned seq,
                               const TriggerEffects *effects, const DualSenseLed *led);
size_t dualsense_trigger_report(uint8_t out[78], bool bluetooth, unsigned seq, const TriggerEffects *effects);
void dualsense_haptic_report(uint8_t out[142], unsigned seq, unsigned packet, const int16_t pcm[64]);
bool dualsense_same_identity(const DualSenseIdentity *a, const DualSenseIdentity *b);
unsigned dualsense_output_bytes(const uint8_t *desc, size_t size, unsigned id);
