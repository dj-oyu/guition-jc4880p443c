// SPDX-License-Identifier: Apache-2.0
// Matrix kernels. The packed weights never leave flash: eight columns at a time
// are unpacked to int16 in internal RAM, multiplied, and forgotten.
//
// A stored code q stands for (q - (2^bits - 1) / 2) * scale = (2q - (2^bits - 1)) * scale / 2,
// so the integer weight 2q - (2^bits - 1) is exact. Only the activations are
// rounded, to int16 with one scale per row.
#pragma once
#include "port.h"

namespace mame {

/// Bit-packed tensor [rows, cols] in the model file, low bits first.
struct Packed {
  const uint8_t *q = nullptr;      // codes
  const uint8_t *scale = nullptr;  // float16, one per column (by_column) or per row
  uint16_t rows = 0, cols = 0;
  uint8_t bits = 4;
};

float half(const uint8_t *p);  // little-endian float16, any alignment
inline float half_at(const uint8_t *p, size_t i) { return half(p + 2 * i); }

constexpr int kMaxInner = 352;                  // longest shared dimension of a product
constexpr int kLanes = 8;

/// Internal RAM for one tile of unpacked weights.
struct alignas(16) Tile { int16_t w[kMaxInner][kLanes]; };

/// x[0..n) = q * scale. Returns the scale.
float quantize(const float *x, int16_t *q, int n);

/// out[n][cols] = a[n][rows] * w * a_scale. add=true adds to out. With a bias
/// (float16) and relu=true, negative results become 0. stride: floats per row of out.
void multiply(const int16_t *a, const float *a_scale, int n, const Packed &w, Tile &tile,
              float *out, int stride, bool add, bool relu);

/// One row by eight unpacked columns. k is a multiple of 8, a and w 16-byte aligned.
void dot8_c(const int16_t *a, const int16_t *w, int k, int32_t *out);
#if defined(ESP_PLATFORM) && !defined(MAME_TTS_NO_SIMD) && (CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4)
#define MAME_SIMD 1
#endif
/// The kernel in use: the same results as dot8_c().
void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out);
const char *kernel_name();

/// Row-wise x / sqrt(mean(x^2) + 1.2e-7) * g + b. g and b are float16 rows, or null.
void normalize(const float *x, float *out, int d, const float *g, const float *b);

}  // namespace mame
