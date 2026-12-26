// SPDX-License-Identifier: Apache-2.0
// void mame_dot8_s3(const int16_t *a, const int16_t *w, int k, void *lanes)
// lanes[j] = sum over i < k of a[i] * w[i][j], for 8 lanes of 40 bits each,
// as two groups of four: 20 bytes at lanes and 20 bytes at lanes + 32. a, w and lanes
// are 16-byte aligned, k is a multiple of 8.
// Reads up to 16 bytes past a and 32 bytes past w.
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3 && !defined(MAME_TTS_NO_SIMD)
  .section .iram1.mame_dot8, "ax"
  .align 4
  .global mame_dot8_s3
  .type mame_dot8_s3, @function
mame_dot8_s3:
  entry a1, 16
  srli a4, a4, 3
  ee.zero.qacc
  ee.vld.128.ip q0, a2, 16
  ee.vld.128.ip q1, a3, 16
  ee.vld.128.ip q2, a3, 16
  // Each step multiplies one row and loads the row after the next one.
  loopnez a4, .Lend
  ee.vsmulas.s16.qacc.ld.incp q3, a3, q1, q0, 0
  ee.vsmulas.s16.qacc.ld.incp q4, a3, q2, q0, 1
  ee.vsmulas.s16.qacc.ld.incp q1, a3, q3, q0, 2
  ee.vsmulas.s16.qacc.ld.incp q2, a3, q4, q0, 3
  ee.vsmulas.s16.qacc.ld.incp q3, a3, q1, q0, 4
  ee.vsmulas.s16.qacc.ld.incp q4, a3, q2, q0, 5
  ee.vsmulas.s16.qacc.ld.incp q1, a3, q3, q0, 6
  ee.vsmulas.s16.qacc.ld.incp q2, a3, q4, q0, 7
  ee.vld.128.ip q0, a2, 16
.Lend:
  ee.st.qacc_l.l.128.ip a5, 16
  ee.st.qacc_l.h.32.ip a5, 16
  ee.st.qacc_h.l.128.ip a5, 16
  ee.st.qacc_h.h.32.ip a5, 0
  retw.n
  .size mame_dot8_s3, . - mame_dot8_s3

// void mame_unpack4_s3(const uint8_t *p, int stride, int groups, int16_t *out)
// Four rows per group: 8 codes of 4 bits at p, the next row stride bytes later.
// out = 2 * code - 15, 16-byte aligned. stride is a multiple of 4, p need not be.
// Reads up to 4 bytes past the last code.
  .align 4
  .global mame_unpack4_s3
  .type mame_unpack4_s3, @function
mame_unpack4_s3:
  entry a1, 32
  movi.n a8, 15
  s32i.n a8, a1, 0
  ee.vldbc.8 q7, a1            // 15 in every byte
  ee.zero.q q6
  movi.n a9, -4
  and a9, a2, a9               // the aligned word that holds p
  loopnez a4, .Lunpacked
  ssa8l a2
  .irp lane, 0, 1, 2, 3
  l32i.n a10, a9, 0
  l32i.n a11, a9, 4
  add.n a9, a9, a3
  src a10, a11, a10
  ee.movi.32.q q0, a10, \lane
  .endr
  ssai 4
  ee.andq q1, q0, q7           // even columns
  ee.vsr.32 q0, q0
  ee.andq q2, q0, q7           // odd columns
  ee.vzip.8 q1, q2
  ee.vadds.s8 q1, q1, q1
  ee.vadds.s8 q2, q2, q2
  ee.vsubs.s8 q1, q1, q7
  ee.vsubs.s8 q2, q2, q7
  ee.vcmp.lt.s8 q3, q1, q6     // sign bytes
  ee.vcmp.lt.s8 q4, q2, q6
  ee.vzip.8 q1, q3
  ee.vzip.8 q2, q4
  ee.vst.128.ip q1, a5, 16
  ee.vst.128.ip q3, a5, 16
  ee.vst.128.ip q2, a5, 16
  ee.vst.128.ip q4, a5, 16
.Lunpacked:
  retw.n
  .size mame_unpack4_s3, . - mame_unpack4_s3
#endif
#endif
