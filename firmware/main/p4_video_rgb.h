#pragma once

#include <stdint.h>

/* I420 (BT.601, limited range) to RGB565. Width and height are even. */
void p4_video_rgb(uint16_t *out, const uint8_t *i420, unsigned width, unsigned height);
