/* vidaa/main.c - native TV lifecycle and a read-only discovery probe. */
#define _DEFAULT_SOURCE
#include "hotaru.h"
#include "display.h"
#include "lifecycle.h"
#include "software.h"
#include "version.h"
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
    }
    diagnostic_record(&m, "storage");
    if (!lifecycle_register(VIDAA_REGISTER)) return 10;
    if (!display_open()) return 11;
    bool started = false, focus = true;
    while (!g_stop && !lifecycle_destroyed() && !m.quit) {
        if (lifecycle_focused()) {
            if (!focus) {
                diagnostic_record(&m, "foreground");
                display_reset_input();
                m.redraw = true;
            }
            focus = true;
            VidaaPad pad;
            bool playing = m.page == PLAYING;
            VidaaKey key = pad_poll(playing, &pad);
            pad_capture_status(&m.pad_grabbed, &m.pad_failed);
            if (playing) remote_pad(&pad);
            display_input(&m, key);
        } else if (focus) {
            diagnostic_record(&m, "sleep");
            focus = false;
            vidaa_suspend(&m);
            display_reset_input();
            remote_pad(&(VidaaPad){0});
            pad_close();
        }
        if (m.quit) break;
        vidaa_tick(&m);
        diagnostic_tick(&m);
        if (m.page == PLAYING && m.video.software && software_pending()) m.redraw = true;
        if (m.redraw && focus) {
            if (!display_present(&m)) {
                if (m.page != PLAYING) return 12;
                vidaa_key(&m, VIDAA_BACK);
                m.notice = NO_VIDEO;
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
    vidaa_suspend(&m);
    if (m.logging == LOG_ACTIVE) {
        diagnostic_record(&m, "exit");
        /* Bound the final flush even when the laptop went to sleep. */
        for (int i = 0; i < 10; ++i) {
            lanlog_tick(vidaa_time());
            usleep(10000);
        }
    }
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
    display_close();
    lifecycle_stop();
    fflush(NULL);
    _exit(code);
}
