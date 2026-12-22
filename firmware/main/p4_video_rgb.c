#include "p4_video_rgb.h"

void p4_video_colors_init(p4_video_colors_t *colors)
{
    for (int i = 0; i < 2 * P4_VIDEO_BIAS + 256; ++i) {
        const int exact = ((i - P4_VIDEO_BIAS - 16) * 1192 + 512) / 1024;
        const unsigned level = exact < 0 ? 0 : exact > 255 ? 255 : (unsigned)exact;
        colors->r[i] = (uint16_t)((level & 0xf8) << 8);
        colors->g[i] = (uint16_t)((level & 0xfc) << 3);
        colors->b[i] = (uint16_t)(level >> 3);
    }
}

void p4_video_rows(const p4_video_colors_t *colors, uint16_t *restrict out, uint16_t *restrict out_below,
                   const uint8_t *y, const uint8_t *y_below, const uint8_t *u, const uint8_t *v, unsigned width)
{
    for (unsigned x = 0; x < width; x += 2) {
        const int cb = *u++ - 128, cr = *v++ - 128;
        const uint16_t *const r = colors->r + P4_VIDEO_BIAS + ((1404 * cr + 512) >> 10);
        const uint16_t *const g = colors->g + P4_VIDEO_BIAS + ((-344 * cb - 715 * cr + 512) >> 10);
        const uint16_t *const b = colors->b + P4_VIDEO_BIAS + ((1774 * cb + 512) >> 10);
        const unsigned a0 = y[x], a1 = y[x + 1], b0 = y_below[x], b1 = y_below[x + 1];
        out[x] = r[a0] | g[a0] | b[a0];
        out[x + 1] = r[a1] | g[a1] | b[a1];
        out_below[x] = r[b0] | g[b0] | b[b0];
        out_below[x + 1] = r[b1] | g[b1] | b[b1];
    }
}
