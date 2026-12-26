/* vidaa/display.h - fullscreen UI, transparent during streaming. */
#pragma once
#include "lanpad.h"
bool display_open(void);
bool display_present(const Model *model);
void display_close(void);
