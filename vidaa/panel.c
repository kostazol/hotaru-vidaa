/* Read cached kernel data only. Do not query HDMI inputs, change display
 * modes or invoke web JS functions as native symbols. */
#define _POSIX_C_SOURCE 200809L
/* On ARMv7 readdir can fail with EOVERFLOW on 64-bit directory cookies. */
#define _FILE_OFFSET_BITS 64
#include "panel.h"
#include "panel_edid.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void check_access(PanelHdr *cap) {
    if (errno == EACCES || errno == EPERM) cap->flags |= HDR_DENIED;
}

/* Bound the read, including for sysfs binary attributes with a reported size of zero. */
static size_t read_attr(PanelHdr *cap, int dir, const char *path, void *dst, size_t limit) {
    int fd = openat(dir, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) { check_access(cap); return 0; }
    size_t n = 0;
    while (n < limit) {
        ssize_t got = read(fd, (uint8_t *)dst + n, limit - n);
        if (got < 0) { check_access(cap); n = 0; break; }
        if (!got) break;
        n += (size_t)got;
    }
    close(fd);
    return n;
}

static bool internal_panel(const char *name) {
    if (strncmp(name, "card", 4)) return false;
    const char *type = name + 4;
    size_t digits = strspn(type, "0123456789");
    if (!digits) return false;
    type += digits;
    if (strncmp(type, "-eDP-", 5) && strncmp(type, "-DSI-", 5) &&
        strncmp(type, "-DPI-", 5) && strncmp(type, "-LVDS-", 6)) return false;
    const char *index = strchr(type+1, '-') + 1;
    return *index && !index[strspn(index, "0123456789")];
}

static PanelHdr panel_read(const char *drm, const char *catalog) {
    PanelHdr cap = {0};
    DIR *root = opendir(drm);
    if (!root) check_access(&cap);
    else {
        cap.flags |= HDR_DRM;
        for (;;) {
            errno = 0;
            struct dirent *entry = readdir(root);
            if (!entry) {
                if (errno) {
                    check_access(&cap);
                    cap.state = PANEL_HDR_UNKNOWN;
                }
                break;
            }
            if (!internal_panel(entry->d_name)) continue;
            int panel = openat(dirfd(root), entry->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (panel < 0) { check_access(&cap); continue; }
            char status[20] = {0};
            read_attr(&cap, panel, "status", status, sizeof status - 1);
            if (!strcmp(status, "connected\n") || !strcmp(status, "connected")) {
                if (cap.flags & HDR_PANEL) {
                    cap.flags |= HDR_MULTIPLE;
                    cap.state = PANEL_HDR_UNKNOWN;
                    close(panel);
                    break;
                }
                cap.flags |= HDR_PANEL;
                uint8_t edid[4097];
                size_t size = read_attr(&cap, panel, "edid", edid, sizeof edid);
                if (size) cap.flags |= HDR_DATA;
                if (size < sizeof edid) cap.state = panel_edid_hdr(edid, size);
            }
            close(panel);
        }
        closedir(root);
    }
    /* A declaration in the tvinfo catalogue is useful for diagnosing
     * firmware access, but is not a returned HDR capability value. */
    char *text = malloc(65537);
    if (text) {
        size_t n = read_attr(&cap, AT_FDCWD, catalog, text, 65536);
        text[n] = 0;
        if (n) cap.flags |= HDR_CATALOG;
        if (strstr(text, "\"supportHDR\"")) cap.flags |= HDR_KEY;
        if (strstr(text, "\"supportHdrAndDolbyVision\"")) cap.flags |= HDR_DV_KEY;
        free(text);
    }
    return cap;
}

PanelHdr panel_probe(void) {
    PanelHdr cap = panel_read("/sys/class/drm",
        "/APPS/pkgs/tv.vidaa.jsservice.basic/current/services/tvinfo/tvinfo_biz.json");
    fprintf(stderr, "HDRCAP %u %u (startup, %s)\n", (unsigned)cap.state, (unsigned)cap.flags,
            cap.state == PANEL_HDR10_ADVERTISED ? "HDR10 advertised" :
            cap.state == PANEL_OTHER_HDR ? "other HDR metadata" : "unknown");
    return cap;
}
