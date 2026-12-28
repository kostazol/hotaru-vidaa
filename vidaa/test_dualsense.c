/* Offline checks against the documented report layouts independently
 * calculated with zlib CRC32. No device opens, pairing or HID writes. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <assert.h>
#include <stdio.h>
#include "dualsense.c"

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
    assert(dualsense_trigger_report(report, true, 7, &e) == 78);
    assert(report[0] == 0x31 && report[1] == 0x70 && report[2] == 0x10 && report[3] == 0x0c);
    assert(!memcmp(report+13, e.right, 11) && !memcmp(report+24, e.left, 11));
    assert(!memcmp(report+74, (uint8_t[]){0x18,0x30,0x3f,0xc0}, 4));
    assert(dualsense_trigger_report(report, false, 0, &e) == 63);
    assert(report[0] == 2 && report[1] == 12 && !memcmp(report+11,e.right,11) && !memcmp(report+22,e.left,11));
    int16_t pcm[64] = {-32768,32767,-1,0};
    uint8_t wave[142];
    dualsense_haptic_report(wave, 7, 11, pcm);
    assert(!memcmp(wave + 13, (uint8_t[]){0x80,0x7f,0xff,0}, 4));
    assert(!memcmp(wave + 138, (uint8_t[]){0x41,0xb1,0xcf,0x41}, 4));
    dualsense_reset();
    dualsense_trigger(&e);
    assert(ds.status.effects_received == 1 && ds.revision);
    ds.status.hd = true;
    dualsense_play(true, true);
    for (unsigned i = 0; i < 10; ++i) dualsense_samples((const uint8_t *)pcm, sizeof pcm);
    assert(ds.count == RING && ds.status.haptics_received == 10 && ds.status.dropped == 320-RING);
    dualsense_play(false, false);
    assert(!ds.count && !ds.active);
    dualsense_samples((const uint8_t *)pcm, sizeof pcm);
    assert(!ds.count);
    dualsense_detach();
    assert(!ds.status.hd && !ds.status.triggers);
    puts("PASS: DualSense identity, descriptor gate, USB/BT triggers, BT CRC, haptic queue and release");
    return 0;
}
