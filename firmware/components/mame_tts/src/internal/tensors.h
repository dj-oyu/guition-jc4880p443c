// SPDX-License-Identifier: Apache-2.0
// Reader for the format of chibi-tts-looped-cnn.bin and english.bin: a uint32
// header length, a JSON header, then the tensors one after another.
#pragma once
#include "json.h"
#include "kernels.h"

namespace mame {
class Tensors {
 public:
  /// False if the header is broken or the file is too short for it.
  bool open(const void *data, size_t size);
  Json header() const { return Json(text_, text_ + text_size_); }
  int cfg(const char *key) const { Json j = header().at("cfg").at(key); const int v = j.integer(0, 4096); return j.ok() ? v : -1; }
  /// Quantized tensor [rows, cols]; false if missing or of another shape.
  bool packed(const char *name, int rows, int cols, int bits, bool by_column, Packed &out) const;
  const uint8_t *half(const char *name, size_t count) const;  // float16, or null
  size_t tail() const { return tail_; }                       // where the tensors end

 private:
  struct Entry { size_t at, count, scales; int shape[3], dims, bits, axis; };
  bool find(const char *name, Entry &e, size_t *end = nullptr) const;
  const uint8_t *data_ = nullptr;
  size_t size_ = 0, text_size_ = 0, tail_ = 0;
  const char *text_ = nullptr;
};
}  // namespace mame
