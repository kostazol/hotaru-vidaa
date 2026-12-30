/* Offline checks against the documented report layouts independently
 * calculated with zlib CRC32. No device opens, pairing or HID writes. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <assert.h>
#include <stdio.h>
#include "dualsense.c"

static void check_trigger_levels(void) {
    const TriggerEffects one = {.left = {0x21, 1, 2}, .right = {5}};
    const TriggerEffects two = {.left = {5}, .right = {0x21, 3, 4}};
    dualsense_reset_slot(0);
    dualsense_reset_slot(1);
    dualsense_trigger_slot(0, &one);
    dualsense_trigger_slot(1, &two);
    DualSenseSlot *a = &g_ds[0], *b = &g_ds[1];
    unsigned ra = a->revision, rb = b->revision;
    dualsense_trigger_slot(0, &one);
    assert(a->revision == ra && b->revision == rb);
    dualsense_trigger_intensity(DS_LEVEL_OFF);
    assert(a->revision == ra + 1 && b->revision == rb + 1);
    uint8_t buf[78];
    dualsense_output_report(buf, true, 0, &a->effect, a->status.trigger_level, NULL);
    assert(buf[13] == 5 && buf[24] == 5);
    TriggerEffects update = one;
    update.left[1] = 9;
    dualsense_trigger_slot(0, &update);
    assert(a->revision == ra + 1 && b->revision == rb + 1);
    dualsense_trigger_intensity(DS_LEVEL_MEDIUM);
    dualsense_trigger_intensity(DS_LEVEL_MEDIUM);
    assert(a->revision == ra + 2 && b->revision == rb + 2);
    dualsense_output_report(buf, false, 0, &a->effect, a->status.trigger_level, NULL);
    assert(buf[11] == 5 && buf[22] == 0x21 && buf[23] == 9 && buf[37] == 0x60);
    dualsense_detach_slot(1);
    dualsense_trigger_intensity(DS_LEVEL_WEAK);
    /* A returning controller receives its own latest effect. A different
     * player joining this seat starts clear at the current intensity. */
    dualsense_output_report(buf, true, 0, &b->effect, b->status.trigger_level, NULL);
    assert(buf[13] == 0x21 && buf[14] == 3 && buf[24] == 5 && buf[39] == 0x90);
    dualsense_reset_slot(1);
    assert(!memcmp(&b->effect, &clear_effects, sizeof clear_effects));
    assert(b->status.trigger_level == DS_LEVEL_WEAK);
    assert(!memcmp(&a->effect, &update, sizeof update));
    int channel[2];
    assert(pipe(channel) == 0);
    Output out = {.fd = channel[1], .bt = true, .seq = 1};
    assert(prepare_wave(&out, a->status.trigger_level));
    assert(read(channel[0], buf, sizeof buf) == 78);
    assert(buf[3] == 0 && buf[4] == 0x60 && buf[39] == 0x90);
    assert(!memcmp(buf + 74, (uint8_t[]){0x7c,0xea,0xcb,0xc0}, 4));
    close_output(&out);
    assert(read(channel[0], buf, sizeof buf) == 78);
    assert(buf[13] == 5 && buf[24] == 5);
    close(channel[0]);
    dualsense_trigger_intensity(DS_LEVEL_STRONG);
}

int main(void) {
    DualSenseIdentity a = {.bus=BUS_BLUETOOTH,.vendor=0x054c,.product=0x0ce6,.unique="AA:BB:CC:00:11:22"};
    DualSenseIdentity b = a;
    assert(dualsense_same_identity(&a, &b));
    strcpy(b.unique, "aa:bb:cc:00:11:22");
    assert(dualsense_same_identity(&a, &b));
    b.unique[0] = 'f';
    assert(!dualsense_same_identity(&a, &b));
    b = a; b.bus = BUS_USB;
    assert(!dualsense_same_identity(&a, &b));
    const uint8_t desc[] = {0x85,0x31,0x75,8,0x95,77,0x91,2,0x85,0x32,0x75,8,0x95,141,0x91,2};
    assert(dualsense_output_bytes(desc, sizeof desc, 0x31) == 78);
    assert(dualsense_output_bytes(desc, sizeof desc, 0x32) == 142);
    assert(!dualsense_output_bytes(desc, sizeof desc, 0x02));
    assert(!dualsense_output_bytes(desc, sizeof desc - 1, 0x32));
    TriggerEffects e = {.left={1,0,110},.right={6,15,63,128}};
    uint8_t report[78];
    assert(dualsense_output_report(report, true, 7, &e, DS_LEVEL_STRONG, NULL) == 78);
    assert(report[0] == 0x31 && report[1] == 0x70 && report[2] == 0x10 && report[3] == 0x0c);
    assert(report[4] == 0x40 && report[39] == 0x00);
    assert(!memcmp(report+13, e.right, 11) && !memcmp(report+24, e.left, 11));
    assert(!memcmp(report+74, (uint8_t[]){0x07,0x6f,0x7e,0xf5}, 4));
    assert(dualsense_output_report(report, false, 0, &e, DS_LEVEL_MEDIUM, NULL) == 63);
    assert(report[0] == 2 && report[1] == 12 && !memcmp(report+11,e.right,11) && !memcmp(report+22,e.left,11));
    assert(report[2] == 0x40 && report[37] == 0x60);
    for (unsigned i = 48; i < 63; ++i) assert(!report[i]);
    DualSenseLed led = {.set_rgb = true, .set_player = true, .red = 0x10, .green = 0x40, .blue = 0xff, .player = 2};
    assert(dualsense_output_report(report, true, 7, &e, DS_LEVEL_WEAK, &led) == 78);
    assert(report[4] == 0x54 && report[39] == 0x90 && report[41] == 0x02 && report[44] == 0x02);
    assert(!memcmp(report+74, (uint8_t[]){0xf8,0xe4,0x33,0x1d}, 4));
    assert(report[46] == 0x0a && report[47] == 0x10 && report[48] == 0x40 && report[49] == 0xff);
    assert(dualsense_output_report(report, false, 0, &e, DS_LEVEL_OFF, &led) == 63);
    assert(report[2] == 0x54 && report[11] == 5 && report[22] == 5 && report[39] == 0x02 && report[42] == 0x02);
    assert(report[44] == 0x0a && report[45] == 0x10 && report[46] == 0x40 && report[47] == 0xff);
    assert(player_led_mask(1) == 0x04 && player_led_mask(2) == 0x0a &&
           player_led_mask(3) == 0x15 && player_led_mask(4) == 0x1b && !player_led_mask(0));
    int16_t pcm[64] = {-32768,32767,-1,0};
    uint8_t wave[142];
    dualsense_haptic_report(wave, 7, 11, pcm);
    assert(!memcmp(wave + 13, (uint8_t[]){0x80,0x7f,0xff,0}, 4));
    assert(!memcmp(wave + 138, (uint8_t[]){0x41,0xb1,0xcf,0x41}, 4));
    dualsense_reset_slot(0);
    dualsense_trigger_slot(0, &e);
    assert(g_ds[0].status.effects_received == 1 && g_ds[0].revision);
    unsigned rev = g_ds[0].revision;
    dualsense_lightbar_slot(0, 16, 64, 255);
    assert(g_ds[0].led.set_rgb && g_ds[0].led.blue == 255 && g_ds[0].revision == rev + 1);
    dualsense_lightbar_slot(0, 16, 64, 255);
    assert(g_ds[0].revision == rev + 1);
    dualsense_player_leds_slot(0, 1);
    assert(g_ds[0].led.set_player && g_ds[0].led.player == 1 && g_ds[0].revision == rev + 2);
    g_ds[0].status.hd = true;
    dualsense_play_slot(0, true, true);
    /* A recorded 100-111 ms Wi-Fi burst (~10 blocks, 320 frames) must stay
     * below the trim threshold, so no part of it is discarded. */
    for (unsigned i = 0; i < 10; ++i) dualsense_samples_slot(0, (const uint8_t *)pcm, sizeof pcm);
    assert(g_ds[0].count == 320 && g_ds[0].count <= HIGH_WATER && !g_ds[0].status.dropped);
    for (unsigned i = 0; i < 10; ++i) dualsense_samples_slot(0, (const uint8_t *)pcm, sizeof pcm);
    assert(g_ds[0].count == RING && g_ds[0].status.haptics_received == 20 && g_ds[0].status.dropped == 640-RING);
    /* Multi-slot isolation: slot 1 state never leaks into slot 0. */
    dualsense_reset_slot(1);
    dualsense_lightbar_slot(1, 255, 0, 0);
    dualsense_player_leds_slot(1, 2);
    dualsense_trigger_slot(1, &e);
    assert(g_ds[1].led.red == 255 && g_ds[1].led.player == 2 && g_ds[1].status.effects_received == 1);
    assert(g_ds[0].led.blue == 255 && g_ds[0].led.player == 1 && g_ds[0].status.effects_received == 1);
    dualsense_detach_slot(1);
    assert(!g_ds[1].attached && !g_ds[1].status.hd);
    dualsense_play_slot(0, false, false);
    assert(!g_ds[0].count && !g_ds[0].active);
    dualsense_samples_slot(0, (const uint8_t *)pcm, sizeof pcm);
    assert(!g_ds[0].count);
    dualsense_detach_slot(0);
    assert(!g_ds[0].status.hd && !g_ds[0].status.triggers);
    check_trigger_levels();
    puts("PASS: DualSense identity, descriptor gate, USB/BT trigger levels and replay, BT CRC, haptic queue and release");
    return 0;
}
