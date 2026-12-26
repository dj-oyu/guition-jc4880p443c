// SPDX-License-Identifier: Apache-2.0
// The unmodified model files of mame-tts as constants. The linker drops the ones nobody asks for.
#include "mame_tts.h"

#define MODEL(name, bytes) \
  mame_tts_blob_t mame_tts_model_##name(void) { mame_tts_blob_t b = {name##_model, bytes}; return b; }

static const uint32_t voice_model[] __attribute__((aligned(16))) = {
#include "models/chibi-tts-looped-cnn.inc"
};
MODEL(voice, 201735)

static const uint32_t yomi_model[] __attribute__((aligned(16))) = {
#include "models/mame-yomi.inc"
};
MODEL(yomi, 252762)

static const uint32_t english_model[] __attribute__((aligned(16))) = {
#include "models/english.inc"
};
MODEL(english, 107459)
