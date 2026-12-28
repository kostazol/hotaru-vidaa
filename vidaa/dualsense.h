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
    bool triggers, hd;
    unsigned effects_received, effects, haptics_received, haptic_reports, errors, dropped;
} DualSenseStatus;

void dualsense_attach(const DualSenseIdentity *identity);
void dualsense_detach(void);
void dualsense_play(bool active, bool haptics);
void dualsense_reset(void);
void dualsense_trigger(const TriggerEffects *effects);
void dualsense_samples(const uint8_t *pcm, size_t bytes);
DualSenseStatus dualsense_status(void);
size_t dualsense_trigger_report(uint8_t out[78], bool bluetooth, unsigned seq, const TriggerEffects *effects);
void dualsense_haptic_report(uint8_t out[142], unsigned seq, unsigned packet, const int16_t pcm[64]);
bool dualsense_same_identity(const DualSenseIdentity *a, const DualSenseIdentity *b);
unsigned dualsense_output_bytes(const uint8_t *desc, size_t size, unsigned id);
