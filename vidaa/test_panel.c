/* Synthetic built-in panel, external monitor and VIDAA service catalogue. */
#define _GNU_SOURCE
#include "panel.c"
#include <assert.h>
#include <sys/stat.h>

static void put(const char *file, const void *bytes, size_t count) {
    FILE *f = fopen(file, "wb");
    assert(f && fwrite(bytes, 1, count, f) == count && !fclose(f));
}

int main(void) {
    char tmp[] = "/tmp/panel-hdr.XXXXXX";
    assert(mkdtemp(tmp) && !chdir(tmp));
    PanelHdr result = panel_read("no-drm", "no-catalogue");
    assert(!result.state && !result.flags);
    const char keys[] = "{\"supportHDR\":{},\"supportHdrAndDolbyVision\":{}}";
    put("catalogue", keys, sizeof keys - 1);
    result = panel_read(".", "catalogue");
    assert(!result.state && result.flags == (HDR_DRM | HDR_CATALOG | HDR_KEY | HDR_DV_KEY));
    assert(!mkdir("card0-HDMI-A-1", 0700));
    uint8_t bytes[256] = {0,255,255,255,255,255,255,0,[18]=1,[126]=1,
                          [128]=2,3,8,0,0xe3,6,4,1};
    for (unsigned i = 0; i < 127; ++i) {
        bytes[127] -= bytes[i];
        bytes[255] -= bytes[128+i];
    }
    put("card0-HDMI-A-1/edid", bytes, sizeof bytes);
    put("card0-HDMI-A-1/status", "connected\n", 10);
    result = panel_read(".", "missing");
    assert(!result.state && result.flags == HDR_DRM);
    assert(!mkdir("card1-eDP-1", 0700));
    put("card1-eDP-1/status", "disconnected\n", 13);
    put("card1-eDP-1/edid", bytes, sizeof bytes);
    assert(!panel_read(".", "missing").state);
    put("card1-eDP-1/status", "connected\n", 10);
    result = panel_read(".", "missing");
    assert(result.state == 1 && result.flags == 7);
    assert(!mkdir("card1-LVDS-2", 0700));
    put("card1-LVDS-2/status", "connected\n", 10);
    result = panel_read(".", "missing");
    assert(!result.state && (result.flags & HDR_MULTIPLE));
    assert(!unlink("card1-LVDS-2/status") && !rmdir("card1-LVDS-2"));
    bytes[134] = 8; /* HLG only */
    bytes[255] -= 4;
    put("card1-eDP-1/edid", bytes, sizeof bytes);
    assert(panel_read(".", "catalogue").state == 2);
    put("card1-eDP-1/edid", bytes, 200);
    assert(!panel_read(".", "catalogue").state);
    assert(!unlink("card0-HDMI-A-1/edid") && !unlink("card0-HDMI-A-1/status"));
    assert(!unlink("card1-eDP-1/edid") && !unlink("card1-eDP-1/status"));
    assert(!rmdir("card0-HDMI-A-1") && !rmdir("card1-eDP-1") && !unlink("catalogue"));
    assert(!chdir("/") && !rmdir(tmp));
    puts("PASS: internal panel HDR probe, missing data, external HDMI and catalogue isolation");
}
