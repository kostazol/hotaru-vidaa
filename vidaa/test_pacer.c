/* Timing at the input of the decoder, independent of decoding or panel timing. */
#include <assert.h>
#include <stdio.h>
#include "vidaa_pacer.h"

/* Quantise timestamps like the feeder. Combine 2-3 batches per second with
 * slow path drift that reverses direction every 30 s. Check every interval,
 * since a normal average frame rate can hide a pause followed by a rush. */
static void check_stream(unsigned fps, unsigned scale, unsigned cap, bool automatic) {
    VidaaPacer p = {0};
    double period = 1000.0 / fps;
    unsigned half = fps * 30, spacing = fps * 2 / 5;
    unsigned rx = 0, hold = 0, previous = 0;
    for (unsigned i = 0; i < fps * 300; ++i) {
        unsigned phase = (i + half) % (2 * half);
        unsigned distance = phase > half ? 2 * half - phase : phase;
        double drift = distance * period * 0.0025;
        unsigned source = (unsigned)((double)i * scale / fps + drift) + (i * 3 % 4);
        if (i % spacing == 8) hold = rx + 86 + (i / spacing * 7) % 25;
        rx = source > hold ? source : hold;
        double due = vidaa_pacer_schedule(&p, rx, period, cap, automatic);
        assert(due >= rx && due <= rx + cap + period);
        unsigned output = (unsigned)due;
        if (i) {
            assert(output > previous);
            assert(output - previous >= period - 2 && output - previous <= period + 3);
        }
        previous = output;
    }
    assert(!p.outages && !p.forced);
}

static void check_recovery(unsigned fps, unsigned cap) {
    VidaaPacer base = {0};
    double period = 1000.0 / fps;
    unsigned frames = fps * 40;
    for (unsigned i = 0; i < frames; ++i)
        vidaa_pacer_schedule(&base, i * period + 1, period, cap, false);

    /* A slight miss must only cost the missing time. */
    VidaaPacer late = base;
    double arrival = base.next + period + 8;
    assert(vidaa_pacer_schedule(&late, arrival, period, cap, false) == arrival);
    assert(late.restarts == 1 && !late.outages);

    /* Same 236 ms hold with and without queued pictures. In the first
     * case the tail must still get distinct deadlines. In the second the
     * audio estimate must follow the empty buffer and refill smoothly. */
    for (unsigned batch = 0; batch <= 1; ++batch) {
        VidaaPacer p = base;
        double resume = frames * period + 1 + 236;
        for (unsigned i = 0; i < fps * 12; ++i) {
            double rx = resume + i * period - (batch ? 236 : 0);
            if (rx < resume) rx = resume;
            double previous = p.next;
            double due = vidaa_pacer_schedule(&p, rx, period, cap, false);
            if (!i) assert(due == resume);
            else {
                assert(due - previous > period * 0.35 && due - previous < period * 1.03);
                assert(due >= rx && due <= rx + cap + period);
            }
            if (i == 1 && !batch) assert(p.delay < 1);
        }
        assert(p.restarts == 1 && !p.outages && !p.forced);
        assert(p.delay >= cap * 0.84 && p.delay <= cap + 1);
    }
}

static void check_switch(void) {
    VidaaPacer p = {0};
    assert(vidaa_pacer_schedule(&p, 1, 1000.0 / 60, 0, false) == 1 && !p.started);
    for (unsigned i = 0; i < 600; ++i) {
        if (i == 90) vidaa_pacer_retarget(&p, 150, false);
        double previous = p.next;
        double due = vidaa_pacer_schedule(&p, 1 + i * 1000 / 60, 1000.0 / 60, i < 90 ? 100 : 150, false);
        if (i) assert(due - previous > 16 && due - previous <= 17.01);
    }
    assert(p.delay > 148 && p.delay < 152);
}

/* Two consecutive network holds with only one picture between them. The
 * second hold is not a return to the source cadence. Both contribute to
 * the number of pictures that still have to fit in the short buffer. */
static void check_stacked_holds(void) {
    VidaaPacer p = {0};
    double period = 1000.0 / 60;
    for (unsigned i = 0; i < 60; ++i)
        vidaa_pacer_schedule(&p, i * period + 1, period, 60, false);
    assert(vidaa_pacer_schedule(&p, 1081, period, 60, false) == 1081);
    assert(vidaa_pacer_schedule(&p, 1246, period, 60, false) == 1246);
    for (unsigned i = 62; i * period + 1 < 1246; ++i) {
        double previous = p.next;
        double due = vidaa_pacer_schedule(&p, 1246, period, 60, false);
        assert(due - previous > 3 && due <= 1246 + 60 + period);
    }
    assert(p.restarts == 2 && !p.forced);
}

/* A single large burst used to cost about five minutes of extra reserve.
 * Feed the tracker independently of playback: each half-second has the
 * same 90 ms phase spread, except for a single burst or recurring peaks. */
static void check_auto_decay(unsigned fps) {
    const double period = 1000.0 / fps;
    for (unsigned mode = 0; mode < 3; ++mode) {
        VidaaPacer p = {0};
        bool automatic = mode != 2;
        vidaa_pacer_retarget(&p, 200, automatic);
        for (unsigned i = 0; i < fps * 200; ++i) {
            unsigned block = i / (fps / 2);
            unsigned pos = i % (fps / 2);
            bool spike = block == 42 || (mode == 1 && block > 42 && (block - 42) % 140 == 0);
            double time = (i + 1) * period;
            double wait = (spike ? 190.0 : 90.0) - pos * period;
            vidaa_pacer_track(&p, time + (wait > 0 ? wait : 0), period, 200, automatic);
            if (i < fps * 19) assert(p.reserve == (automatic ? 150 : 200));
            if (i == fps * 22) assert(p.reserve == 200);
            if (i >= fps * 22) {
                assert(p.reserve >= 119.99 && p.reserve <= 200);
                if (mode == 1) assert(p.reserve >= 185);
            }
            if (mode == 0 && i == fps * 101) assert(p.reserve == 185);
            if (mode == 0 && i == fps * 141) assert(p.reserve == 175);
            if (mode == 0 && i == fps * 181) assert(p.reserve <= 131);
        }
        if (mode == 0) assert(p.reserve < 131);
        if (mode == 2) assert(p.reserve == 170);
    }
}

int main(void) {
    const unsigned caps[] = {100, 120, 150, 200};
    for (unsigned fps = 30; fps <= 60; fps += 30) {
        check_auto_decay(fps);
        for (unsigned scale = 1000; scale <= 1001; ++scale) {
            check_stream(fps, scale, 200, true);
            for (unsigned i = 0; i < sizeof caps / sizeof *caps; ++i)
                check_stream(fps, scale, caps[i], false);
        }
        for (unsigned i = 0; i < sizeof caps / sizeof *caps; ++i)
            check_recovery(fps, caps[i]);
    }
    check_switch();
    check_stacked_holds();
    puts("VIDAA pacing: drift, bursts, recovery and live switch OK");
    return 0;
}
