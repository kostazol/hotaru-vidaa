/* A startup observation only. Neither the requested codec nor SPS describes the panel. */
#pragma once
#include <stdint.h>

enum { PANEL_HDR_UNKNOWN, PANEL_HDR10_ADVERTISED, PANEL_OTHER_HDR };
enum {
    HDR_DRM = 1, HDR_PANEL = 2, HDR_DATA = 4,
    /* Reserved for older HDRCAP reports. New probes leave these bits clear. */
    HDR_CATALOG = 8, HDR_KEY = 16, HDR_DV_KEY = 32,
    HDR_MULTIPLE = 64, HDR_DENIED = 128
};
typedef struct { uint8_t state, flags; } PanelHdr;

PanelHdr panel_probe(void);
