// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "tensors.h"

namespace mame {
bool Tensors::open(const void *data, size_t size) {
  data_ = (const uint8_t *)data; size_ = size;
  if (!data || size < 4) return false;
  const uint32_t n = data_[0] | data_[1] << 8 | data_[2] << 16 | (uint32_t)data_[3] << 24;
  if (n > size - 4) return false;
  text_ = (const char *)data_ + 4; text_size_ = n;
  Entry e;
  return find(nullptr, e, &tail_);
}

bool Tensors::find(const char *name, Entry &e, size_t *end) const {
  Json j = header().at("t");
  if (!j.eat('[')) return false;
  uint64_t at = 4 + text_size_;
  while (j.ok() && !j.peek(']')) {
    const char *s; size_t n;
    if (!j.eat('[') || !j.string(s, n) || !j.eat(',') || !j.eat('[')) return false;
    uint64_t count = 1; e.dims = 0;
    while (j.ok() && !j.peek(']')) {
      if (e.dims == 3) return false;
      e.shape[e.dims] = j.integer(1, 65535); count *= e.shape[e.dims++]; j.eat(',');
    }
    if (count > 1u << 24 || !e.dims || !j.eat(']') || !j.eat(',')) return false;
    e.bits = j.integer(2, 16);
    if (!j.eat(',')) return false;
    e.axis = j.integer(0, e.dims - 1);
    if (!j.eat(']') || (e.bits != 2 && e.bits != 4 && e.bits != 16)) return false;
    j.eat(',');
    e.at = (size_t)at; e.count = (size_t)count; e.scales = e.bits == 16 ? 0 : e.count / e.shape[e.axis];
    at += e.bits == 16 ? count * 2 : e.scales * 2 + (count * e.bits + 7) / 8;
    if (at > size_) return false;
    if (name && strlen(name) == n && !memcmp(name, s, n)) return true;
  }
  if (end) *end = (size_t)at;
  return j.ok() && !name;
}

bool Tensors::packed(const char *name, int rows, int cols, int bits, bool by_column, Packed &out) const {
  Entry e;
  if (!find(name, e) || e.bits != bits || e.shape[0] != rows || e.count != (size_t)rows * cols) return false;
  if (e.scales != (size_t)(by_column ? cols : rows) || (e.axis == 0) != by_column) return false;
  out.scale = data_ + e.at; out.q = out.scale + e.scales * 2;
  out.rows = (uint16_t)rows; out.cols = (uint16_t)cols; out.bits = (uint8_t)bits;
  return true;
}

const uint8_t *Tensors::half(const char *name, size_t count) const {
  Entry e;
  return find(name, e) && e.bits == 16 && e.count == count ? data_ + e.at : nullptr;
}
}  // namespace mame
