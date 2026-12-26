// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "kernels.h"
#include <math.h>

namespace mame {

float half(const uint8_t *p) {
  const uint32_t x = p[0] | p[1] << 8, e = x >> 10 & 31, f = x & 1023, s = x >> 15 << 31;
  union { uint32_t u; float f; } v;
  if (!e) { v.f = (float)f * (1.0f / 16777216.0f); v.u |= s; return v.f; }  // subnormal: f * 2^-24
  v.u = s | (e + 112) << 23 | f << 13;  // like upstream, 31 is an ordinary exponent
  return v.f;
}

namespace {
inline int32_t bits_of(float x) { union { float f; int32_t i; } v; v.f = x; return v.i; }
inline float float_of(int32_t x) { union { int32_t i; float f; } v; v.i = x; return v.f; }
/// Rounds to the nearest integer. |x| <= 32767.
inline int32_t nearest(float x) {
#if defined(__XTENSA__)
  int32_t r; __asm__("round.s %0, %1, 0" : "=a"(r) : "f"(x)); return r;
#elif defined(__riscv_flen)
  int32_t r; __asm__("fcvt.w.s %0, %1, rne" : "=r"(r) : "f"(x)); return r;
#else
  return bits_of(x + 12582912.0f) - 0x4b400000;  // 1.5 * 2^23 leaves the integer in the low bits
#endif
}
}  // namespace

MAME_HOT float quantize(const float *x, int16_t *q, int n) {
  // Without the sign, floats compare like integers.
  int32_t m = 0;
  const int32_t *b = (const int32_t *)(const void *)x;
  int i = 0;
  for (; i + 4 <= n; i += 4) {
    const int32_t p0 = b[i] & 0x7fffffff, p1 = b[i + 1] & 0x7fffffff, p2 = b[i + 2] & 0x7fffffff, p3 = b[i + 3] & 0x7fffffff;
    m = p0 > m ? p0 : m; m = p1 > m ? p1 : m; m = p2 > m ? p2 : m; m = p3 > m ? p3 : m;
  }
  for (; i < n; i++) { const int32_t p = b[i] & 0x7fffffff; m = p > m ? p : m; }
  const float top = float_of(m);
  if (!(top > 1e-30f) || m >= 0x7f800000) { memset(q, 0, n * sizeof *q); return 0; }
  const float inv = 32767.0f / top;
  for (i = 0; i + 4 <= n; i += 4) {
    const float y0 = x[i] * inv, y1 = x[i + 1] * inv, y2 = x[i + 2] * inv, y3 = x[i + 3] * inv;
    const int32_t r0 = nearest(y0), r1 = nearest(y1), r2 = nearest(y2), r3 = nearest(y3);
    q[i] = (int16_t)r0; q[i + 1] = (int16_t)r1; q[i + 2] = (int16_t)r2; q[i + 3] = (int16_t)r3;
  }
  for (; i < n; i++) q[i] = (int16_t)nearest(x[i] * inv);
  return top / 32767.0f;
}

MAME_HOT void dot8_c(const int16_t *a, const int16_t *w, int k, int32_t *out) {
  int32_t s[kLanes] = {0};
  for (int i = 0; i < k; i++, w += kLanes) {
    const int32_t x = a[i];
    for (int j = 0; j < kLanes; j++) s[j] += x * w[j];
  }
  for (int j = 0; j < kLanes; j++) out[j] = s[j];
}

#if MAME_SIMD && CONFIG_IDF_TARGET_ESP32S3
extern "C" void mame_dot8_s3(const int16_t *a, const int16_t *w, int k, void *lanes);
MAME_HOT void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) {
  uint32_t v[16] __attribute__((aligned(16)));
  mame_dot8_s3(a, w, k, v);
  // The sums fit in 32 bits, so the top 8 of each lane are only its sign.
  for (const uint32_t *p = v; p < v + 16; p += 8, out += 4) {
    out[0] = (int32_t)p[0];
    out[1] = (int32_t)(p[1] >> 8 | p[2] << 24);
    out[2] = (int32_t)(p[2] >> 16 | p[3] << 16);
    out[3] = (int32_t)(p[3] >> 24 | p[4] << 8);
  }
}
#elif MAME_SIMD
extern "C" void mame_dot8_p4(const int16_t *a, const int16_t *w, int k, void *lanes);
MAME_HOT void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) {
  int32_t v[16] __attribute__((aligned(16)));
  mame_dot8_p4(a, w, k, v);
  for (int j = 0; j < kLanes; j++) out[j] = v[2 * j];
}
#else
void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) { dot8_c(a, w, k, out); }
#endif

namespace {
#if MAME_SIMD && CONFIG_IDF_TARGET_ESP32S3
extern "C" void mame_unpack4_s3(const uint8_t *p, int stride, int groups, int16_t *out);
#define unpack4 mame_unpack4_s3
#elif MAME_SIMD
extern "C" void mame_unpack4_p4(const uint8_t *p, int stride, int groups, int16_t *out);
#define unpack4 mame_unpack4_p4
#endif

/// Two unpacked weights per nibble pair (4 bit) or per nibble (2 bit).
struct Tables {
  uint32_t four[256], two[16];
  Tables() {
    for (int i = 0; i < 256; i++) four[i] = (uint16_t)(2 * (i & 15) - 15) | (uint32_t)(uint16_t)(2 * (i >> 4) - 15) << 16;
    for (int i = 0; i < 16; i++) two[i] = (uint16_t)(2 * (i & 3) - 3) | (uint32_t)(uint16_t)(2 * (i >> 2) - 3) << 16;
  }
};
const Tables &tables() { static const Tables t; return t; }

/// Columns [c, c + 8) of w. Columns past the end become 0.
MAME_HOT void unpack(const Packed &w, int c, Tile &tile, const Tables &t) {
  const int left = w.cols - c, cols = left < kLanes ? left : kLanes;
  const uint32_t row_bits = (uint32_t)w.cols * w.bits, first = (uint32_t)c * w.bits;
  uint32_t *o = (uint32_t *)tile.w;
  if (w.bits == 4 && !(row_bits & 7) && cols == kLanes) {
    const uint8_t *p = w.q + (first >> 3);
#if MAME_SIMD
    if (!(w.rows & 3) && !(row_bits & 31)) return unpack4(p, (int)(row_bits >> 3), w.rows >> 2, tile.w[0]);
#endif
    for (int r = 0; r < w.rows; r++, p += row_bits >> 3, o += 4) { o[0] = t.four[p[0]]; o[1] = t.four[p[1]]; o[2] = t.four[p[2]]; o[3] = t.four[p[3]]; }
    return;
  }
  if (w.bits == 2 && !(row_bits & 7) && cols == kLanes) {
    const uint8_t *p = w.q + (first >> 3);
    for (int r = 0; r < w.rows; r++, p += row_bits >> 3, o += 4) { const uint32_t a = p[0], b = p[1]; o[0] = t.two[a & 15]; o[1] = t.two[a >> 4]; o[2] = t.two[b & 15]; o[3] = t.two[b >> 4]; }
    return;
  }
  const int mask = (1 << w.bits) - 1;
  for (int r = 0; r < w.rows; r++) {
    uint32_t bit = r * row_bits + first;
    int16_t *v = tile.w[r];
    for (int j = 0; j < kLanes; j++, bit += w.bits) v[j] = j < cols ? (int16_t)(2 * (w.q[bit >> 3] >> (bit & 7) & mask) - mask) : 0;
  }
}
}  // namespace

MAME_HOT void multiply(const int16_t *a, const float *a_scale, int n, const Packed &w, Tile &tile,
                       float *out, int stride, bool add, bool relu) {
  int32_t acc[kLanes] __attribute__((aligned(16)));
  const Tables &t = tables();
  for (int c = 0; c < w.cols; c += kLanes) {
    unpack(w, c, tile, t);
    const int cols = w.cols - c < kLanes ? w.cols - c : kLanes;
    float s[kLanes];
    for (int j = 0; j < cols; j++) s[j] = half_at(w.scale, c + j) * 0.5f;
    for (int i = 0; i < n; i++) {
      dot8(a + i * w.rows, tile.w[0], w.rows, acc);
      float *o = out + i * stride + c;
      const float as = a_scale[i];
      if (cols == kLanes && relu) {
        for (int j = 0; j < kLanes; j += 4) {
          // Negative sums become 0 before they are floats.
          const int32_t *p = acc + j; const float *m = s + j; float *y = o + j;
          const float a0 = (float)(p[0] & ~(p[0] >> 31)) * as, a1 = (float)(p[1] & ~(p[1] >> 31)) * as, a2 = (float)(p[2] & ~(p[2] >> 31)) * as, a3 = (float)(p[3] & ~(p[3] >> 31)) * as;
          y[0] = a0 * m[0]; y[1] = a1 * m[1]; y[2] = a2 * m[2]; y[3] = a3 * m[3];
        }
      } else if (cols == kLanes && add) {
        for (int j = 0; j < kLanes; j += 4) {
          const int32_t *p = acc + j; const float *m = s + j; float *y = o + j;
          const float a0 = (float)p[0] * as, a1 = (float)p[1] * as, a2 = (float)p[2] * as, a3 = (float)p[3] * as;
          y[0] += a0 * m[0]; y[1] += a1 * m[1]; y[2] += a2 * m[2]; y[3] += a3 * m[3];
        }
      } else if (relu) for (int j = 0; j < cols; j++) { const float v = (float)acc[j] * (as * s[j]); o[j] = v > 0 ? v : 0; }
      else if (add) for (int j = 0; j < cols; j++) o[j] += (float)acc[j] * (as * s[j]);
      else for (int j = 0; j < cols; j++) o[j] = (float)acc[j] * (as * s[j]);
    }
  }
}

const char *kernel_name() {
#if MAME_SIMD && CONFIG_IDF_TARGET_ESP32S3
  return "int16 PIE (ESP32-S3)";
#elif MAME_SIMD
  return "int16 PIE (ESP32-P4)";
#else
  return "int16 C";
#endif
}

MAME_HOT void normalize(const float *x, float *out, int d, const float *g, const float *b) {
  float s = 0;
  float s1 = 0, s2 = 0, s3 = 0;  // d is a multiple of 8
  for (int j = 0; j < d; j += 4) { s += x[j] * x[j]; s1 += x[j + 1] * x[j + 1]; s2 += x[j + 2] * x[j + 2]; s3 += x[j + 3] * x[j + 3]; }
  s += s1 + s2 + s3;
  s = 1.0f / sqrtf(s / (float)d + 1.2e-7f);
  if (g) for (int j = 0; j < d; j += 4) {
    const float y0 = x[j] * s, y1 = x[j + 1] * s, y2 = x[j + 2] * s, y3 = x[j + 3] * s;
    out[j] = y0 * g[j] + b[j]; out[j + 1] = y1 * g[j + 1] + b[j + 1]; out[j + 2] = y2 * g[j + 2] + b[j + 2]; out[j + 3] = y3 * g[j + 3] + b[j + 3];
  }
  else for (int j = 0; j < d; j++) out[j] = x[j] * s;
}
}  // namespace mame
