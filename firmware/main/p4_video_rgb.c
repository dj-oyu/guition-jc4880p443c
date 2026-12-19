#include "p4_video_rgb.h"

static inline unsigned level(int value) /* 10 fraction bits to 0..255 */
{
    value >>= 10;
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned)value;
}

static inline uint16_t pixel(int y, int r, int g, int b)
{
    y = (y - 16) * 1192 + 512;
    return (uint16_t)((level(y + r) & 0xf8) << 8 | (level(y + g) & 0xfc) << 3 | level(y + b) >> 3);
}

void p4_video_rgb(uint16_t *out, const uint8_t *i420, unsigned width, unsigned height)
{
    const uint8_t *u = i420 + width * height, *v = u + width * height / 4;
    for (unsigned row = 0; row < height; row += 2, i420 += 2 * width, out += 2 * width) {
        const uint8_t *const below = i420 + width;
        uint16_t *const out_below = out + width;
        for (unsigned x = 0; x < width; x += 2) {
            const int cb = *u++ - 128, cr = *v++ - 128;
            const int r = 1634 * cr, g = -401 * cb - 832 * cr, b = 2066 * cb;
            out[x] = pixel(i420[x], r, g, b);
            out[x + 1] = pixel(i420[x + 1], r, g, b);
            out_below[x] = pixel(below[x], r, g, b);
            out_below[x + 1] = pixel(below[x + 1], r, g, b);
        }
    }
}
