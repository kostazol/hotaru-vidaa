/* vidaa/display.h - fullscreen UI, transparent during streaming. */
#pragma once
#include "hotaru.h"
bool display_open(void);
bool display_present(const Model *model);
void display_input(Model *model, VidaaKey key);
void display_reset_input(void);
void display_close(void);
