/* Synthetic built-in panel and external monitor. */
#define _GNU_SOURCE
#include "panel.c"
#include <assert.h>
#include <stdlib.h>
#include <sys/stat.h>

_Static_assert(HDR_CATALOG == 8 && HDR_KEY == 16 && HDR_DV_KEY == 32 &&
               HDR_MULTIPLE == 64 && HDR_DENIED == 128, "Keep HDRCAP flags compatible");

static void put(const char *file, const void *bytes, size_t count) {
    FILE *f = fopen(file, "wb");
    assert(f && fwrite(bytes, 1, count, f) == count && !fclose(f));
}

int main(void) {
    char tmp[] = "/tmp/panel-hdr.XXXXXX";
    assert(mkdtemp(tmp) && !chdir(tmp));
    PanelHdr result = panel_read("no-drm");
    assert(!result.state && !result.flags);
    result = panel_read(".");
    assert(!result.state && result.flags == 1);
    assert(!mkdir("card0-HDMI-A-1", 0700));
    uint8_t bytes[256] = {0,255,255,255,255,255,255,0,[18]=1,[126]=1,
                          [128]=2,3,8,0,0xe3,6,4,1};
    for (unsigned i = 0; i < 127; ++i) {
        bytes[127] -= bytes[i];
        bytes[255] -= bytes[128+i];
    }
    put("card0-HDMI-A-1/edid", bytes, sizeof bytes);
    put("card0-HDMI-A-1/status", "connected\n", 10);
    result = panel_read(".");
    assert(!result.state && result.flags == HDR_DRM);
    assert(!mkdir("card1-eDP-1", 0700));
    put("card1-eDP-1/status", "disconnected\n", 13);
    put("card1-eDP-1/edid", bytes, sizeof bytes);
    assert(!panel_read(".").state);
    put("card1-eDP-1/status", "connected\n", 10);
    result = panel_read(".");
    assert(result.state == 1 && result.flags == 7);
    assert(!mkdir("card1-LVDS-2", 0700));
    put("card1-LVDS-2/status", "connected\n", 10);
    result = panel_read(".");
    assert(!result.state && (result.flags & HDR_MULTIPLE));
    assert(!(result.flags & (HDR_CATALOG | HDR_KEY | HDR_DV_KEY)));
    assert(!unlink("card1-LVDS-2/status") && !rmdir("card1-LVDS-2"));
    bytes[134] = 8; /* HLG only */
    bytes[255] -= 4;
    put("card1-eDP-1/edid", bytes, sizeof bytes);
    result = panel_read(".");
    assert(result.state == 2 && result.flags == 7);
    put("card1-eDP-1/edid", bytes, 200);
    result = panel_read(".");
    assert(!result.state && result.flags == 7);
    assert(!unlink("card0-HDMI-A-1/edid") && !unlink("card0-HDMI-A-1/status"));
    assert(!unlink("card1-eDP-1/edid") && !unlink("card1-eDP-1/status"));
    assert(!rmdir("card0-HDMI-A-1") && !rmdir("card1-eDP-1"));
    assert(!chdir("/") && !rmdir(tmp));
    puts("PASS: internal panel HDR probe, missing data, external HDMI and HDRCAP flags");
}
