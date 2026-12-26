// SPDX-License-Identifier: Apache-2.0
// Japanese reading and accent (mame-yomi).
#pragma once
#include "cnn.h"
#include "text.h"

namespace mame {

/// Katakana as one byte each: 1..90 is U+30A1..U+30FA, 91 is ー. Zero-terminated, like in the model.
using Kana = const uint8_t *;
constexpr uint8_t kLong = 91;
inline char16_t kana_char(uint8_t k) { return k == kLong ? u'ー' : (char16_t)(0x30a0 + k); }
inline uint8_t kana_code(char16_t c) { return c == u'ー' ? kLong : c >= 0x30a1 && c <= 0x30fa ? (uint8_t)(c - 0x30a0) : 0; }

struct Letter {
  char16_t c;       // the character; 0 for one outside the BMP
  uint8_t head;     // starts an accent phrase
  uint8_t fall;     // the pitch falls after this many kana of the reading, 0 = it does not
  Kana r;           // reading, may be empty
};
struct Phrase { uint32_t from, to; int fall; bool pause; };  // kana [from, to), fall counts from `from`

/// A sentence that has been read.
struct Reading {
  explicit Reading(Heap &h) : letters(h), kana(h), source(h), phrases(h) {}
  void clear() { letters.clear(); kana.clear(); source.clear(); phrases.clear(); }
  Vec<Letter> letters;
  Vec<uint8_t> kana;      // of all phrases
  Vec<uint16_t> source;   // for each kana, the letter it belongs to
  Vec<Phrase> phrases;
};

/// A word with a reading given by the user.
struct UserWord { uint32_t surface, surface_len, kana; uint8_t fall, has_accent; };

class Yomi {
 public:
  explicit Yomi(Heap &h) : heap_(h), cnn_(h), marks_(h), readings_(h) {}
  bool load(const void *data, size_t size);
  /// text: one sentence after English::mix(). words and word_kana: for kWord marks.
  bool read(Scratch &s, View text, Reading &out, const Vec<UserWord> *words = nullptr, const Vec<uint8_t> *word_kana = nullptr);
  /// Upstream's kana(): ' where the pitch falls, / between phrases, _ for a pause.
  static void mark(const Reading &r, Str &out);

 private:
  struct Section { const uint8_t *p = nullptr; uint32_t n = 0; };
  struct Mark { uint16_t c, at, id, reading, score; };  // every 16th character: it, where the next gap is, and the counts before it
  struct Char { int id, n; uint32_t reading, score; };
  bool section(const char *name, Section &s) const;
  bool find(char16_t c, Char &out) const;
  Kana reading(uint32_t index) const;
  int recall(const Vec<uint16_t> &x, int p) const;
  void phrases(Reading &r) const;

  Heap &heap_;
  const uint8_t *data_ = nullptr; size_t size_ = 0;
  CnnSpec spec_;
  CnnStream cnn_;
  uint32_t chars_ = 0;
  Vec<Mark> marks_;
  Vec<uint16_t> readings_;  // where every 16th reading starts
  Section cp_, nc_, rs_, ri_, rh_, bias_, mem_;
  Packed emb_, pe_, up_, out_, acc_;
  float emb_scale_[16], pe_scale_[16], accent_bias_[9];
  float threshold_ = 0;
  uint32_t seed_ = 0, segment_ = 0, count_ = 0, slots_ = 0, print_ = 0;
  uint32_t reading_count_ = 0;
};
}  // namespace mame
