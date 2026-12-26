// SPDX-License-Identifier: Apache-2.0
// UTF-16 strings (upstream's rules count in UTF-16 units) and the character
// classes its regular expressions use.
#pragma once
#include "port.h"

namespace mame {
using Str = Vec<char16_t>;

/// Private-use marks. They cannot come from the input: normalization removes them.
constexpr char16_t kPoint = 0xe000, kArabic = 0xe001, kWord = 0xe010;  // kWord + n: n-th user word

bool from_utf8(const char *s, size_t n, Str &out);
/// Appends to a UTF-8 buffer.
bool to_utf8(const char16_t *s, size_t n, Vec<char> &out);
inline void put(Str &o, const char16_t *lit) { while (*lit) o.push(*lit++); }
inline void put_ascii(Str &o, const char *s) { while (*s) o.push((char16_t)(uint8_t)*s++); }
void put_utf8(Str &o, const char *s, size_t n);

/// NFKC. Marks are composed with the character right before them.
bool nfkc(const char16_t *s, size_t n, Str &out);

bool is_letter_or_number(uint32_t c);  // \p{L} or \p{N}
bool is_han(uint32_t c);               // \p{Script=Han}
bool is_space(uint32_t c);             // \s
inline bool is_digit(uint32_t c) { return c - '0' < 10; }
inline bool is_upper(uint32_t c) { return c - 'A' < 26; }
inline bool is_lower(uint32_t c) { return c - 'a' < 26; }
inline bool is_alpha(uint32_t c) { return (c | 32) - 'a' < 26 && c < 128; }
inline bool is_word(uint32_t c) { return is_alpha(c) || is_digit(c) || c == '_'; }  // \w
inline bool is_kanji(uint32_t c) { return c >= 0x4e00 && c <= 0x9fff; }
inline bool is_kana_mark(uint32_t c) { return (c >= 0x3041 && c <= 0x30ff) || c == 0x3005; }  // [ぁ-ヿ々]
inline char16_t lower(char16_t c) { return is_upper(c) ? c + 32 : c; }
inline char16_t upper(char16_t c) { return is_lower(c) ? c - 32 : c; }
inline bool one_of(uint32_t c, const char16_t *set) { if (c) for (; *set; set++) if (*set == c) return true; return false; }

/// A position in a string. Reading outside gives 0, which no rule matches.
struct View {
  const char16_t *s = nullptr; int n = 0;
  View() {}
  View(const char16_t *p, int len) : s(p), n(len) {}
  View(const Str &v) : s(v.data()), n((int)v.size()) {}
  char16_t operator[](int i) const { return i >= 0 && i < n ? s[i] : 0; }
  uint32_t code(int i) const { const char16_t a = (*this)[i], b = (*this)[i + 1]; return (a & 0xfc00) == 0xd800 && (b & 0xfc00) == 0xdc00 ? 0x10000u + ((a & 0x3ffu) << 10) + (b & 0x3ff) : a; }
  View sub(int from, int to) const { return {s + from, to - from}; }
  /// Whether lit is at i.
  bool has(int i, const char16_t *lit) const { for (; *lit; lit++, i++) if ((*this)[i] != *lit) return false; return true; }
  bool has(int i, const char *lit) const { for (; *lit; lit++, i++) if ((*this)[i] != (uint8_t)*lit) return false; return true; }
  bool ends(int end, const char16_t *lit) const { int k = 0; while (lit[k]) k++; return end - k >= 0 && has(end - k, lit); }
};
}  // namespace mame
