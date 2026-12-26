// SPDX-License-Identifier: Apache-2.0
// English spelling to phonemes, and English words to katakana.
#pragma once
#include "cnn.h"
#include "tensors.h"
#include "text.h"
#include "voice.h"

namespace mame {
class English {
 public:
  English(Heap &h) : heap_(h), labels_{Vec<uint16_t>(h), Vec<uint16_t>(h)}, marks_{Vec<Mark>(h), Vec<Mark>(h)} {}
  bool load(const void *data, size_t size);
  /// Whether upstream would read this sentence with English phonemes.
  static bool is_english(View normalized);
  /// One English sentence -> input of the acoustic model. False if nothing can be read.
  bool symbols(Scratch &s, View normalized, Sequence &out);
  /// Replaces the English words in a Japanese sentence with katakana.
  bool mix(Scratch &s, View normalized, Str &out);

 private:
  struct Mark { uint32_t rest; uint16_t pos; char word[46]; };  // state before every 32nd exception
  static constexpr int kStep = 32, kLongest = 45;
  struct Exceptions { const uint8_t *prefix, *rest, *count, *pos, *label; uint32_t n, rest_size, pos_size; };
  bool exception(int kana, const char *word, const uint8_t **pos, const uint8_t **label, int *n) const;
  /// Classes per letter of a lower-case word of at most kLongest letters.
  int classify(Scratch &s, const char *word, int kana, uint8_t *out);
  void read_kana(Scratch &s, const char *word, int n, Str &out);
  void mix_word(Scratch &s, const char16_t *w, int n, Str &out);
  bool phones(Scratch &s, const char16_t *w, int n, Sequence &out);
  bool phonemes(const char *text, size_t n, Sequence &out, bool weak = false, bool secondary = false);

  Heap &heap_;
  CnnSpec spec_;
  Packed emb_, o_[2];
  const uint8_t *bias_[2] = {};
  const char *text_ = nullptr;
  Vec<uint16_t> labels_[2];  // where each class name starts in the header
  Vec<Mark> marks_[2];
  Exceptions x_[2] = {};
};

/// Katakana names of the letters, UTF-8.
void put_letter_name(Str &o, int letter);
}  // namespace mame
