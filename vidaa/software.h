/* CPU video fallback for televisions without a usable MI plane. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool software_open(void);
/* Video worker. -1 invalid packet, 0 accepted with no picture, 1 new picture. */
int software_decode(const uint8_t *bytes, size_t length);
/* UI thread. The newest picture replaces any one still waiting for a flip. */
bool software_pending(void);
bool software_draw(void *argb, int pitch, int width, int height);
/* Called on the UI thread after joining the worker. */
void software_close(void);
