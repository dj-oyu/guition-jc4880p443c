// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "text.h"
#include "unicode_data.inc"

namespace mame {
namespace {
template <class T, size_t N> constexpr int count_of(const T (&)[N]) { return (int)N; }

bool in_runs(const uint8_t *p, const uint8_t *end, uint32_t c) {
  uint32_t at = 0; bool on = false;
  while (p < end) {
    uint32_t n = 0; int shift = 0;
    do n |= (uint32_t)(*p & 127) << shift, shift += 7; while (*p++ & 128);
    at += n;
    if (c < at) return on;
    on = !on;
  }
  return false;
}
template <class T> int find(const T *a, int n, uint32_t c) {
  int lo = 0, hi = n;
  while (lo < hi) { const int m = (lo + hi) / 2; if (a[m] < c) lo = m + 1; else hi = m; }
  return lo < n && a[lo] == c ? lo : -1;
}
void put_code(Str &o, uint32_t c) {
  if (c < 0x10000) o.push((char16_t)c);
  else { c -= 0x10000; o.push((char16_t)(0xd800 | c >> 10)); o.push((char16_t)(0xdc00 | (c & 0x3ff))); }
}
char16_t compose(char16_t a, char16_t b) {
  int lo = 0, hi = count_of(kPairs) / 3;
  while (lo < hi) { const int m = (lo + hi) / 2; const uint16_t *p = kPairs + 3 * m; if (p[0] < a || (p[0] == a && p[1] < b)) lo = m + 1; else hi = m; }
  return lo < count_of(kPairs) / 3 && kPairs[3 * lo] == a && kPairs[3 * lo + 1] == b ? kPairs[3 * lo + 2] : 0;
}
}  // namespace

bool is_letter_or_number(uint32_t c) {
  if (c < 128) return is_alpha(c) || is_digit(c);
  if ((c >= 0x3041 && c <= 0x3096) || (c >= 0x30a1 && c <= 0x30fa) || is_kanji(c)) return true;
  return in_runs(kLetters, kLetters + sizeof kLetters, c);
}
bool is_han(uint32_t c) { return is_kanji(c) || (c >= 0x2e80 && in_runs(kHan, kHan + sizeof kHan, c)); }
bool is_space(uint32_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xa0 || c == 0x3000 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0xfeff;
}

bool from_utf8(const char *text, size_t n, Str &out) {
  const uint8_t *s = (const uint8_t *)text;
  for (size_t i = 0; i < n;) {
    uint32_t c = s[i++];
    if (c >= 0x80) {
      const int more = c >= 0xc2 && c <= 0xdf ? 1 : (c & 0xf0) == 0xe0 ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
      uint32_t lo = 0x80, hi = 0xbf;
      if (c == 0xe0) lo = 0xa0; else if (c == 0xed) hi = 0x9f; else if (c == 0xf0) lo = 0x90; else if (c == 0xf4) hi = 0x8f;
      uint32_t v = c & (0x3f >> more); int k = 0;
      while (k < more && i < n && s[i] >= lo && s[i] <= hi) { v = v << 6 | (s[i++] & 0x3f); lo = 0x80; hi = 0xbf; k++; }
      c = more && k == more ? v : 0xfffd;
    }
    put_code(out, c);
  }
  return !out.heap().failed;
}

bool to_utf8(const char16_t *s, size_t n, Vec<char> &o) {
  const View v(s, (int)n);
  for (int i = 0; i < v.n; i++) {
    const uint32_t c = v.code(i);
    if (c > 0xffff) i++;
    if (c < 0x80) o.push((char)c);
    else if (c < 0x800) { o.push((char)(0xc0 | c >> 6)); o.push((char)(0x80 | (c & 63))); }
    else if (c < 0x10000) { o.push((char)(0xe0 | c >> 12)); o.push((char)(0x80 | (c >> 6 & 63))); o.push((char)(0x80 | (c & 63))); }
    else { o.push((char)(0xf0 | c >> 18)); o.push((char)(0x80 | (c >> 12 & 63))); o.push((char)(0x80 | (c >> 6 & 63))); o.push((char)(0x80 | (c & 63))); }
  }
  return !o.heap().failed;
}
void put_utf8(Str &o, const char *s, size_t n) { from_utf8(s, n, o); }

bool nfkc(const char16_t *s, size_t n, Str &out) {
  const View v(s, (int)n);
  auto add = [&](uint32_t c) {
    if (c < 0x10000 && !out.empty() && c >= 0x300) { const char16_t x = compose(out.back(), (char16_t)c); if (x) { out.back() = x; return; } }
    put_code(out, c);
  };
  for (int i = 0; i < v.n; i++) {
    const uint32_t c = v.code(i);
    if (c > 0xffff) i++;
    if (c < 0xa0 || (c >= 0x3041 && c <= 0x3096) || is_kanji(c)) { out.push((char16_t)c); continue; }
    int lo = 0, hi = count_of(kShifts);
    while (lo < hi) { const int m = (lo + hi) / 2; if (kShifts[m].first + kShifts[m].count <= c) lo = m + 1; else hi = m; }
    if (lo < count_of(kShifts) && c >= kShifts[lo].first) { add(c + kShifts[lo].offset); continue; }
    int at = -1, end = 0;
    if (c < 0x10000) { const int k = find(kFrom, count_of(kFrom), c); if (k >= 0) { at = kFromAt[k]; end = k + 1 < count_of(kFromAt) ? kFromAt[k + 1] : kFromHighAt[0]; } }
    else { const int k = find(kFromHigh, count_of(kFromHigh), c); if (k >= 0) { at = kFromHighAt[k]; end = k + 1 < count_of(kFromHighAt) ? kFromHighAt[k + 1] : count_of(kInto); } }
    if (at < 0) add(c);
    else { const View t((const char16_t *)kInto + at, end - at); for (int k = 0; k < t.n; k++) { const uint32_t x = t.code(k); if (x > 0xffff) k++; add(x); } }
  }
  return !out.heap().failed;
}
}  // namespace mame
