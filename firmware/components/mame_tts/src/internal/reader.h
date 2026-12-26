// SPDX-License-Identifier: Apache-2.0
// Text -> sentences -> input of the acoustic model.
#pragma once
#include "english.h"
#include "yomi.h"

namespace mame {

struct Mora { uint8_t p[2]; uint8_t n; uint8_t mark; uint8_t stop; bool stretched; uint16_t letter; uint32_t from, end; };  // kana [from, end)

/// Splits a text and reads one piece at a time, so that the first one is ready early.
class Reader {
 public:
  Reader(Heap &h, Scratch &s) : heap_(h), scratch_(s), yomi_(h), english_(h), text_(h), stack_(h), reading_(h), moras_(h), accents_(h), words_(h), word_text_(h), word_kana_(h) {}
  bool load_japanese(const void *d, size_t n) { return has_japanese_ = yomi_.load(d, n); }
  bool load_english(const void *d, size_t n) { return has_english_ = english_.load(d, n); }

  void set_english_as_kana(bool on) { as_kana_ = on; }
  bool start(const char *utf8, size_t n);
  /// The next piece. False at the end, or if memory ran out.
  bool next(Sequence &out);
  bool english() const { return is_english_; }
  View piece() const { return View(text_).sub(from_, to_); }

  /// Kana notation to one sentence (see mame_tts_speak_kana). at moves past it. 1: read, 0: end, -1: not kana.
  int next_kana(View v, int &at, Sequence &out);
  /// Upstream's kana() for a whole text.
  bool kana(const char *utf8, size_t n, Str &out);
  /// The last Japanese sentence, in the notation next_kana() reads.
  void notation(Str &out) const;

  bool add_word(const char *surface, const char *kana);
  void clear_words() { words_.clear(); word_text_.clear(); word_kana_.clear(); }

 private:
  struct Piece { int from, to; uint8_t stop; };
  bool replace_words(Str &t);
  bool read(View normalized, Str *mark = nullptr);
  void split_moras(const Phrase &p, uint32_t phrase, bool stretch);
  bool encode(uint8_t stop, bool stretch, Sequence &out);
  int middle(const Piece &p) const;

  Heap &heap_; Scratch &scratch_;
  Yomi yomi_; English english_;
  bool has_japanese_ = false, has_english_ = false, is_english_ = false, as_kana_ = false;
  Str text_;
  int at_ = 0, from_ = 0, to_ = 0;
  Vec<Piece> stack_;
  Reading reading_;
  Vec<Mora> moras_;
  struct Accent { uint32_t from, to; int accent; bool pause; };  // moras [from, to)
  Vec<Accent> accents_;
  uint8_t stop_ = 0;
  Vec<UserWord> words_; Str word_text_; Vec<uint8_t> word_kana_;
};
}  // namespace mame
