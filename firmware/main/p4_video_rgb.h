#pragma once

#include <stdint.h>

enum { P4_VIDEO_BIAS = 288 };

/* For each color, the bits of RGB565 at [P4_VIDEO_BIAS + luma + what the chroma adds, in steps of luma]. */
typedef struct {
    uint16_t r[2 * P4_VIDEO_BIAS + 256], g[2 * P4_VIDEO_BIAS + 256], b[2 * P4_VIDEO_BIAS + 256];
} p4_video_colors_t;

void p4_video_colors_init(p4_video_colors_t *colors);
/* Two rows of YUV 4:2:0 (BT.601, limited range) to RGB565. width is even. */
void p4_video_rows(const p4_video_colors_t *colors, uint16_t *restrict out, uint16_t *restrict out_below,
                   const uint8_t *y, const uint8_t *y_below, const uint8_t *u, const uint8_t *v, unsigned width);
