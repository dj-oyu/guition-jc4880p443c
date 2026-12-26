// SPDX-License-Identifier: Apache-2.0
// Single precision exp, sin and cos with a relative error of a few 1e-7.
// Phases are counted in turns as uint32, so they wrap without losing precision.
#pragma once
#include <stdint.h>

namespace mame {

/// Bits of a float, and back.
inline int32_t to_bits(float x) { union { float f; int32_t i; } v; v.f = x; return v.i; }
inline float from_bits(int32_t x) { union { int32_t i; float f; } v; v.i = x; return v.f; }

// The polynomials are split into pieces that do not wait for each other.

inline float fast_exp(float x) {  // |x| < 80
  const float k = x * 1.44269504f + 12582912.0f;  // the integer is in the low bits
  const int32_t n = to_bits(k); const float whole = k - 12582912.0f;
  const float r = (x - whole * 0.693359375f) + whole * 2.12194440e-4f, z = r * r;
  const float a = 1.0f + r, b = 0.5f + r * 0.166666667f, c = 0.0416666667f + r * 0.00833333333f;
  return from_bits(to_bits(a + z * (b + z * c)) + (int32_t)((uint32_t)n << 23));
}

inline float sin_poly(float x) { const float z = x * x, y = x * z; return x + y * (-0.166666546f + z * (0.00833216087f - z * 0.000195152959f)); }
inline float cos_poly(float x) { const float z = x * x, y = z * z; return (1.0f - 0.5f * z) + y * ((0.0416666456f - z * 0.00138873163f) + y * 0.0000244331571f); }

constexpr float kTurn = 1.46291797e-9f;  // 2 pi / 2^32

inline float sin_turns(uint32_t p) {
  const uint32_t q = (p + 0x20000000u) >> 30;
  const float x = (float)(int32_t)(p - (q << 30)) * kTurn;
  const float v = q & 1 ? cos_poly(x) : sin_poly(x);
  return q & 2 ? -v : v;
}
inline float cos_turns(uint32_t p) { return sin_turns(p + 0x40000000u); }

inline void sincos_fast(float t, float &s, float &c) {  // |t| < 1e4
  const float k = t * 0.636619772f + 12582912.0f;
  const int32_t q = to_bits(k); const float whole = k - 12582912.0f;
  const float x = ((t - whole * 1.5703125f) - whole * 4.837512969970703e-4f) - whole * 7.549789948768648e-8f;
  const float a = sin_poly(x), b = cos_poly(x);
  // Quarter turns: swap, then set the signs.
  const float u = q & 1 ? b : a, v = q & 1 ? a : b;
  s = q & 2 ? -u : u; c = (q + 1) & 2 ? -v : v;
}
}  // namespace mame
