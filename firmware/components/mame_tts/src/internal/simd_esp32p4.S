// SPDX-License-Identifier: Apache-2.0
// void mame_dot8_p4(const int16_t *a, const int16_t *w, int k, void *lanes)
// lanes[j] = sum over i < k of a[i] * w[i][j], stored as the raw 512-bit QACC.
// a, w and lanes are 16-byte aligned, k is a multiple of 8.
// Reads up to 16 bytes past a and 32 bytes past w.
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4 && !defined(MAME_TTS_NO_SIMD)
  .section .text.mame_dot8, "ax"  // Guition: upstream has .iram1
  .align 4
  .global mame_dot8_p4
  .type mame_dot8_p4, @function
mame_dot8_p4:
  esp.zero.qacc
  slli t0, a2, 1
  add t0, a0, t0               // end of a
  esp.vld.128.ip q0, a0, 16
  esp.vld.128.ip q1, a1, 16
  esp.vld.128.ip q2, a1, 16
1:
  esp.vsmulas.s16.qacc.ld.incp q3, a1, q1, q0, 0
  esp.vsmulas.s16.qacc.ld.incp q4, a1, q2, q0, 1
  esp.vsmulas.s16.qacc.ld.incp q1, a1, q3, q0, 2
  esp.vsmulas.s16.qacc.ld.incp q2, a1, q4, q0, 3
  esp.vsmulas.s16.qacc.ld.incp q3, a1, q1, q0, 4
  esp.vsmulas.s16.qacc.ld.incp q4, a1, q2, q0, 5
  esp.vsmulas.s16.qacc.ld.incp q1, a1, q3, q0, 6
  esp.vsmulas.s16.qacc.ld.incp q2, a1, q4, q0, 7
  esp.vld.128.ip q0, a0, 16
  bleu a0, t0, 1b
  esp.st.qacc.l.l.128.ip a3, 16
  esp.st.qacc.l.h.128.ip a3, 16
  esp.st.qacc.h.l.128.ip a3, 16
  esp.st.qacc.h.h.128.ip a3, 16
  ret
  .size mame_dot8_p4, . - mame_dot8_p4

// void mame_unpack4_p4(const uint8_t *p, int stride, int groups, int16_t *out)
// Four rows per group: 8 codes of 4 bits at p, the next row stride bytes later.
// out = 2 * code - 15, 16-byte aligned. groups is not 0.
  .align 4
  .global mame_unpack4_p4
  .type mame_unpack4_p4, @function
mame_unpack4_p4:
  // The vector instructions take addresses and words in a0 to a5 only.
  addi sp, sp, -16
  li a4, 15
  sw a4, 0(sp)
  mv a5, sp
  esp.vldbc.8.ip q7, a5, 0     // 15 in every byte
  esp.zero.q q6
  li a4, 4
  esp.movx.w.sar a4
1:
  .irp lane, 0, 1, 2, 3
  lw a4, 0(a0)
  add a0, a0, a1
  esp.movi.32.q q0, a4, \lane
  .endr
  esp.andq q1, q0, q7          // even columns
  esp.vsr.u32 q0, q0
  esp.andq q2, q0, q7          // odd columns
  esp.vzip.8 q1, q2
  esp.vadd.s8 q1, q1, q1
  esp.vadd.s8 q2, q2, q2
  esp.vsub.s8 q1, q1, q7
  esp.vsub.s8 q2, q2, q7
  esp.vcmp.lt.s8 q3, q1, q6    // sign bytes
  esp.vcmp.lt.s8 q4, q2, q6
  esp.vzip.8 q1, q3
  esp.vzip.8 q2, q4
  esp.vst.128.ip q1, a3, 16
  esp.vst.128.ip q3, a3, 16
  esp.vst.128.ip q2, a3, 16
  esp.vst.128.ip q4, a3, 16
  addi a2, a2, -1
  bnez a2, 1b
  addi sp, sp, 16
  ret
  .size mame_unpack4_p4, . - mame_unpack4_p4
#endif
#endif
