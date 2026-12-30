#pragma once
#include "pad.h"

/* Bit positions in Core ControllerButton. Triggers have dedicated pressure fields. */
enum {
    CROSS = 1u, CIRCLE = 2u, SQUARE = 4u, TRIANGLE = 8u,
    LEFT = 16u, RIGHT = 32u, UP = 64u, DOWN = 128u,
    L1 = 256u, R1 = 512u, L3 = 1024u, R3 = 2048u,
    OPTIONS = 4096u, SHARE = 8192u, TOUCH = VIDAA_PAD_TOUCH, PS = 32768u,
    L2 = 65536u, R2 = 131072u
};
