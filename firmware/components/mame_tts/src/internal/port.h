// SPDX-License-Identifier: Apache-2.0
// Memory, clock and small containers. No exceptions: a failed allocation sets a
// flag on the Heap, and every public call checks it before returning.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#include "sdkconfig.h"
#define MAME_HOT  // Guition: upstream has IRAM_ATTR
#else
#define MAME_HOT
#endif

namespace mame {

enum class Mem : uint8_t {
  Fast,   // inner loops: internal RAM first
  Large,  // everything else: PSRAM first when there is one
};

/// Counts what one engine has allocated.
struct Heap {
  size_t now = 0, peak = 0, limit = 0;
  bool failed = false;
  bool prefer_internal = false;  // ignore PSRAM even if the board has it
  void *get(size_t bytes, Mem kind);  // 16-byte aligned, zeroed
  void put(void *p);
};

int64_t now_us();

/// Growable array of plain values.
template <class T> class Vec {
 public:
  explicit Vec(Heap &h, Mem kind = Mem::Large) : heap_(&h), kind_(kind) {}
  Vec(const Vec &) = delete;
  Vec &operator=(const Vec &) = delete;
  Vec(Vec &&o) : heap_(o.heap_), kind_(o.kind_), p_(o.p_), n_(o.n_), cap_(o.cap_) { o.p_ = nullptr; o.n_ = o.cap_ = 0; }
  Vec &operator=(Vec &&o) {
    if (this != &o) { free(); heap_ = o.heap_; kind_ = o.kind_; p_ = o.p_; n_ = o.n_; cap_ = o.cap_; o.p_ = nullptr; o.n_ = o.cap_ = 0; }
    return *this;
  }
  ~Vec() { free(); }
  void free() { if (p_) heap_->put(p_); p_ = nullptr; n_ = cap_ = 0; }
  bool reserve(size_t want) {
    if (want <= cap_) return true;
    size_t cap = cap_ ? cap_ * 2 : 8;
    if (cap < want) cap = want;
    return grow(cap);
  }
  /// No spare room: for buffers whose size is known.
  bool exact(size_t n) { if (n > cap_ && !grow(n)) return false; n_ = n; return true; }
  bool resize(size_t n) { if (!reserve(n)) return false; if (n > n_) memset((void *)(p_ + n_), 0, (n - n_) * sizeof(T)); n_ = n; return true; }
  bool push(const T &v) { T copy = v; if (!reserve(n_ + 1)) return false; p_[n_++] = copy; return true; }
  bool append(const T *v, size_t n) { if (!n) return true; if (!reserve(n_ + n)) return false; memcpy((void *)(p_ + n_), v, n * sizeof(T)); n_ += n; return true; }
  void pop() { if (n_) n_--; }
  void clear() { n_ = 0; }
  T *data() { return p_; }
  const T *data() const { return p_; }
  size_t size() const { return n_; }
  bool empty() const { return !n_; }
  T &operator[](size_t i) { return p_[i]; }
  const T &operator[](size_t i) const { return p_[i]; }
  T &back() { return p_[n_ - 1]; }
  const T &back() const { return p_[n_ - 1]; }
  T *begin() { return p_; }
  T *end() { return p_ + n_; }
  const T *begin() const { return p_; }
  const T *end() const { return p_ + n_; }
  void swap(Vec &o) { Vec t(static_cast<Vec &&>(o)); o = static_cast<Vec &&>(*this); *this = static_cast<Vec &&>(t); }
  Heap &heap() const { return *heap_; }

 private:
  bool grow(size_t cap) {
    if (cap > SIZE_MAX / sizeof(T)) { heap_->failed = true; return false; }
    T *q = (T *)heap_->get(cap * sizeof(T), kind_);
    if (!q) return false;
    if (n_) memcpy((void *)q, (const void *)p_, n_ * sizeof(T));
    if (p_) heap_->put(p_);
    p_ = q; cap_ = cap;
    return true;
  }
  Heap *heap_;
  Mem kind_;
  T *p_ = nullptr;
  size_t n_ = 0, cap_ = 0;
};

}  // namespace mame
