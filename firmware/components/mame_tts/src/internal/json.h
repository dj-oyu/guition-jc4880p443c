// SPDX-License-Identifier: Apache-2.0
// Just enough JSON to read the model headers in place.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mame {
class Json {
 public:
  Json(const char *p, const char *end) : p_(p), end_(end) {}
  bool ok() const { return p_ && !bad_; }
  /// The value of a key of this object.
  Json at(const char *key) const {
    Json j = *this;
    if (!j.eat('{')) return Json(nullptr, nullptr);
    while (j.ok() && !j.peek('}')) {
      const char *s; size_t n;
      if (!j.string(s, n) || !j.eat(':')) break;
      if (n == strlen(key) && !memcmp(s, key, n)) { j.space(); return j; }
      j.skip(); j.eat(',');
    }
    return Json(nullptr, nullptr);
  }
  bool eat(char c) { space(); if (p_ && p_ < end_ && *p_ == c) { p_++; return true; } if (c != ',') bad_ = true; return false; }
  bool peek(char c) { space(); return !p_ || p_ >= end_ || *p_ == c; }
  bool string(const char *&s, size_t &n) {
    if (!eat('"')) return false;
    s = p_;
    while (p_ < end_ && *p_ != '"') p_ += *p_ == '\\' && p_ + 1 < end_ ? 2 : 1;
    if (p_ >= end_) { bad_ = true; return false; }
    n = p_++ - s;
    return true;
  }
  double number() {
    space();
    if (!p_) { bad_ = true; return 0; }
    double v = 0, sign = 1; bool any = false;
    if (p_ < end_ && *p_ == '-') { sign = -1; p_++; }
    while (p_ < end_ && *p_ >= '0' && *p_ <= '9') { v = v * 10 + (*p_++ - '0'); any = true; }
    if (p_ < end_ && *p_ == '.') { double u = .1; for (p_++; p_ < end_ && *p_ >= '0' && *p_ <= '9'; u /= 10) v += (*p_++ - '0') * u; }
    if (p_ < end_ && (*p_ == 'e' || *p_ == 'E')) {
      int e = 0; bool neg = false; p_++;
      if (p_ < end_ && (*p_ == '-' || *p_ == '+')) neg = *p_++ == '-';
      while (p_ < end_ && *p_ >= '0' && *p_ <= '9' && e < 400) e = e * 10 + (*p_++ - '0');
      while (e--) v = neg ? v / 10 : v * 10;
    }
    if (!any) bad_ = true;
    return v * sign;
  }
  int integer(int lo, int hi) { const double v = number(); if (!(v >= lo && v <= hi)) { bad_ = true; return lo; } return (int)v; }
  void skip() {
    space();
    if (!p_ || p_ >= end_) { bad_ = true; return; }
    const char *s; size_t n; int depth = 0;
    do {
      space();
      if (p_ >= end_) { bad_ = true; return; }
      const char c = *p_;
      if (c == '"') { if (!string(s, n)) return; }
      else { if (c == '{' || c == '[') depth++; if (c == '}' || c == ']') depth--; p_++; }
      if (!depth && c != '"' && c != '}' && c != ']') while (p_ < end_ && *p_ != ',' && *p_ != '}' && *p_ != ']') p_++;
    } while (depth > 0);
  }
  const char *here() const { return p_; }

 private:
  void space() { while (p_ && p_ < end_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) p_++; }
  const char *p_, *end_;
  bool bad_ = false;
};
}  // namespace mame
