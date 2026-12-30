/* vidaa/main.c - native TV lifecycle and a read-only discovery probe. */
#define _DEFAULT_SOURCE
#include "hotaru.h"
#include "display.h"
#include "lifecycle.h"
#include "software.h"
#include "version.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop;
static void stop_requested(int sig) {
    (void)sig;
    g_stop = 1;
}

static int probe(const char *ip) {
    if (!search_begin(ip)) return 2;
    char address[16];
    uint32_t begin = vidaa_time();
    Result r;
    do {
        r = search_poll(address);
        if (r != WAIT) break;
        usleep(10000);
    } while (vidaa_time()-begin < 3200);
    search_end();
    puts(r == READY ? "PS5 ready" : r == STANDBY ? "PS5 standby" : r == IO_ERROR ? "Network error" : "No reply");
    return r == READY || r == STANDBY ? 0 : 1;
}

static int run(void) {
    Model m = {.redraw = true, .boot = vidaa_time()};
    m.storage_error = !vidaa_load(&m.settings);
    if (m.storage_error) {
        m.storage_code = vidaa_storage_error();
        m.notice = NO_STORE;
    } else if (!remote_storage_dir(vidaa_data_dir(), m.settings.paired ? &m.settings.pair : NULL)) {
        /* Keep the original record intact until the import can be retried.
         * Do not select a different profile from a partially populated store. */
        m.storage_error = true;
        m.storage_code = EIO;
        m.notice = CANNOT_SAVE;
    } else {
        m.route = m.draft_route = vidaa_load_route();
        remote_set_route(m.route);
        vidaa_load_profiles(&m);
    }
    diagnostic_record(&m, m.notice == CANNOT_SAVE ? "store failed" :
                         m.storage_error ? "store read failed" : "storage");
    static const char *const previous[] = {"", "prior focus lost", "prior foreground", "prior suspend", "prior exit"};
    DiagnosticCheckpoint checkpoint = vidaa_diag_take();
    if (checkpoint != CHECKPOINT_NONE) diagnostic_record(&m, previous[checkpoint]);
    if (!lifecycle_register(VIDAA_REGISTER)) return 10;
    if (!display_open()) return 11;
    m.panel_hdr = panel_probe();
    bool started = false, focus = true;
    unsigned suspend_generation = 0;
    uint32_t overlay_update = 0;
    while (!g_stop && !lifecycle_destroyed() && !m.quit) {
        unsigned suspend = lifecycle_suspend_generation();
        if (suspend_generation != suspend) {
            suspend_generation = suspend;
            remote_pad(NULL, true);
            pad_close();
            if (m.logging == LOG_ACTIVE) vidaa_diag_mark(CHECKPOINT_SUSPEND);
            diagnostic_record(&m, "sleep");
            vidaa_suspend(&m);
            display_reset_input();
            focus = false;
        }
        if (lifecycle_focused()) {
            if (!focus) {
                if (m.logging == LOG_ACTIVE) vidaa_diag_mark(CHECKPOINT_FOREGROUND);
                diagnostic_record(&m, "foreground");
                display_reset_input();
                vidaa_foreground(&m);
                m.redraw = true;
            }
            focus = true;
            VidaaPad pad;
            bool playing = m.page == PLAYING && !m.stream_menu;
            PadMode mode = playing ? PAD_PLAY : m.page == PLAYING ? PAD_OVERLAY : PAD_UI;
            VidaaKey key = pad_poll(mode, &pad);
            pad_capture_status(&m.pad_grabbed, &m.pad_failed);
            m.controller = pad_status();
            pad_batteries(m.batteries);
            unsigned mask = pad_slot_mask();
            if (mask != m.pad_mask && m.page != PLAYING) m.redraw = true;
            m.pad_mask = mask;
            unsigned seats = vidaa_streaming(&m) ? remote_seat_count() : 0;
            m.pad_count = seats > 1 ? seats : pad_slot_count();
            m.needs_second_account = vidaa_streaming(&m) && remote_seat_needs_account();
            display_input(&m, key);
            bool feedback = vidaa_streaming(&m) && playing && !m.stream_menu && !m.quit;
            remote_set_rumble(feedback && !m.settings.rumble_off);
            dualsense_play_slot(0, feedback, !m.settings.rumble_off);
            /* The session adapter enables output only for confirmed extra players. */
            if (!feedback) for (unsigned s = 1; s < VIDAA_MAX_PADS; ++s)
                dualsense_play_slot(s, false, false);
            if (vidaa_streaming(&m)) {
                bool active = playing && !m.stream_menu && !m.quit;
                remote_pad(active ? &pad : NULL, m.settings.touch_off);
                uint8_t left, right;
                if (remote_rumble(&left, &right) && active && !m.settings.rumble_off && !m.controller.ds.hd)
                    pad_rumble(left, right);
                if (!active || m.settings.rumble_off || m.controller.ds.hd) pad_rumble(0, 0);
                if (!active || m.settings.rumble_off)
                    for (unsigned s = 1; s < VIDAA_MAX_PADS; ++s) pad_slot_rumble(s, 0, 0);
            } else if (playing) {
                for (unsigned s = 0; s < VIDAA_MAX_PADS; ++s) pad_slot_rumble(s, 0, 0);
            }
        } else if (focus) {
            if (m.logging == LOG_ACTIVE) vidaa_diag_mark(CHECKPOINT_FOCUS);
            diagnostic_record(&m, "focus lost");
            focus = false;
            remote_set_rumble(false);
            for (unsigned s = 0; s < VIDAA_MAX_PADS; ++s) {
                dualsense_play_slot(s, false, false);
                pad_slot_rumble(s, 0, 0);
            }
            remote_pad(NULL, true);
            pad_close();
            /* A TV volume or picture-settings overlay temporarily owns input.
             * Keep the video plane, network session and opted-in journal live. */
            m.controller = pad_status();
            pad_batteries(m.batteries);
            m.pad_mask = pad_slot_mask();
            unsigned seats = vidaa_streaming(&m) ? remote_seat_count() : 0;
            m.pad_count = seats > 1 ? seats : pad_slot_count();
            m.needs_second_account = vidaa_streaming(&m) && remote_seat_needs_account();
            pad_capture_status(&m.pad_grabbed, &m.pad_failed);
            display_reset_input();
        }
        if (m.quit) break;
        if (remote_cleanup() && m.video.attempted) {
            bool failed_output = !strcmp(m.video.failure, "DirectFB");
            m.video = remote_video_status();
            if (failed_output) strcpy(m.video.failure, "DirectFB");
            diagnostic_record(&m, "decoder closed");
            if (m.page == DIAGNOSTICS) diagnostic_report(&m);
            m.redraw = true;
        }
        if (!lifecycle_suspended()) vidaa_tick(&m);
        diagnostic_tick(&m);
        if (focus && m.page == PLAYING) {
            bool show_video = !m.stream_menu && !m.display_blocked;
            if (m.stream_menu || (show_video && m.settings.stats_corner != STATS_OFF)) {
                uint32_t now = vidaa_time();
                if ((m.stream_menu && m.redraw) || now - overlay_update >= 1000) {
                    m.video = remote_video_status();
                    overlay_update = now;
                    m.redraw = true;
                }
            }
            if (show_video && m.video.software && software_pending()) m.redraw = true;
        }
        if (m.redraw && focus) {
            if (!display_present(&m)) {
                if (!vidaa_streaming(&m)) return 12;
                vidaa_stream_error(&m);
                strcpy(m.video.failure, "DirectFB");
                diagnostic_record(&m, "directfb failed");
                continue;
            }
            m.redraw = false;
            if (!started && !lifecycle_started()) return 13;
            started = true;
        }
        usleep(m.page == PLAYING ? 4000 : 12000);
    }
    if (m.logging == LOG_ACTIVE) {
        vidaa_diag_mark(CHECKPOINT_EXIT);
        diagnostic_record(&m, "exit");
        /* Bound the final flush even when the laptop went to sleep. */
        for (int i = 0; i < 10; ++i) {
            lanlog_tick(vidaa_time());
            usleep(10000);
        }
    }
    vidaa_suspend(&m);
    return 0;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop_requested);
    signal(SIGINT, stop_requested);
    if (!remote_init()) return 3;
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts(VIDAA_VERSION);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--probe")) return probe(argv[2]);
    if (argc != 1) return 2;
    int code = run();
    lanlog_stop();
    search_end();
    remote_stop();
    pad_close();
    /* Allow the output worker to clear the controller before exiting the process. */
    usleep(30000);
    /* Never wait indefinitely on a stalled driver during app destruction. */
    for (unsigned i = 0; i < 200 && remote_closing(); ++i) {
        if (remote_cleanup()) break;
        usleep(5000);
    }
    display_close();
    lifecycle_stop();
    fflush(NULL);
    _exit(code);
}
