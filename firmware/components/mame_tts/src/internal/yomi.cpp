// SPDX-License-Identifier: Apache-2.0
// Ported from src/mame-yomi.js of mame-tts (Copyright 2026 shunmoridev, Apache-2.0).
// Each regular expression there is a loop here, in the same order.
#include "optimize.h"
#include "yomi.h"
#include <algorithm>
#include <math.h>
#include "json.h"

namespace mame {
namespace {
constexpr int kChunk = 16, kStep = 16;

// ---- Constant readings ----
template <size_t N> struct Codes {
  uint8_t v[N] = {};
  constexpr Codes(const char16_t (&s)[N]) { for (size_t i = 0; i + 1 < N; i++) v[i] = s[i] == u'ー' ? kLong : (uint8_t)(s[i] - 0x30a0); }
};
#define KANA(text) ([]() -> Kana { static constexpr Codes<sizeof(text) / sizeof(char16_t)> c(text); return c.v; }())

Kana letter_name(int i) {
  switch (i) {
    case 0: return KANA(u"エー"); case 1: return KANA(u"ビー"); case 2: return KANA(u"シー"); case 3: return KANA(u"ディー"); case 4: return KANA(u"イー"); case 5: return KANA(u"エフ");
    case 6: return KANA(u"ジー"); case 7: return KANA(u"エイチ"); case 8: return KANA(u"アイ"); case 9: return KANA(u"ジェー"); case 10: return KANA(u"ケー"); case 11: return KANA(u"エル");
    case 12: return KANA(u"エム"); case 13: return KANA(u"エヌ"); case 14: return KANA(u"オー"); case 15: return KANA(u"ピー"); case 16: return KANA(u"キュー"); case 17: return KANA(u"アール");
    case 18: return KANA(u"エス"); case 19: return KANA(u"ティー"); case 20: return KANA(u"ユー"); case 21: return KANA(u"ブイ"); case 22: return KANA(u"ダブリュー"); case 23: return KANA(u"エックス");
    case 24: return KANA(u"ワイ"); default: return KANA(u"ゼット");
  }
}
Kana single(uint8_t k) {
  struct Table { uint8_t v[92][2]; constexpr Table() : v() { for (int i = 0; i < 92; i++) { v[i][0] = (uint8_t)i; v[i][1] = 0; } } };
  static constexpr Table t;
  return t.v[k];
}
int length(Kana k) { return (int)strlen((const char *)k); }
bool same(Kana a, Kana b) { return !strcmp((const char *)a, (const char *)b); }

/// The letter c.toUpperCase() starts with, 0..25, or -1.
int letter_of(char16_t c) {
  if (is_alpha(c)) return lower(c) - 'a';
  switch (c) { case 0x131: return 8; case 0x17f: case 0xdf: return 18; case 0x1f0: return 9; case 0x1e96: return 7; case 0x1e97: return 19; case 0x1e98: return 22; case 0x1e99: return 24; }
  return -1;
}

// ---- Numbers to kanji ----
constexpr char16_t kDigits[] = u"零一二三四五六七八九";
void put_each(Str &o, View m) { for (int i = 0; i < m.n; i++) if (is_digit(m[i])) o.push(kDigits[m[i] - '0']); }
void put_four(Str &o, int n) {
  static const struct { int u; char16_t k; } kUnits[] = {{1000, u'千'}, {100, u'百'}, {10, u'十'}, {1, 0}};
  for (const auto &x : kUnits) { const int d = n / x.u; n %= x.u; if (!d) continue; if (d != 1 || !x.k) o.push(kDigits[d]); if (x.k) o.push(x.k); }
}
/// Digits, maybe with commas.
void put_number(Str &o, View m) {
  uint64_t n = 0; int len = 0; char16_t first = 0;
  for (int i = 0; i < m.n; i++) if (is_digit(m[i])) { if (!len++) first = m[i]; n = len > 16 ? 0 : n * 10 + (m[i] - '0'); }
  if (len > 16 || (len > 1 && first == '0')) return put_each(o, m);
  if (!n) { o.push(u'零'); return; }
  int part[4]; for (int &p : part) { p = (int)(n % 10000); n /= 10000; }
  static const char16_t kBig[] = {0, u'万', u'億', u'兆'};
  for (int k = 3; k >= 0; k--) if (part[k]) { if (k && part[k] == 1000) put(o, u"一千"); else put_four(o, part[k]); if (k) o.push(kBig[k]); }
}

int skip_spaces(View v, int i) { while (v[i] == ' ') i++; return i; }
bool minus_sign(char16_t c) { return c == '-' || c == u'−'; }

/// norm(): numbers and signs become kanji and kana. t is spare room.
void prepare(View in, Str &s, Str &t) {
  auto next = [&] { s.swap(t); t.clear(); };
  nfkc(in.s, in.n, t);
  { const View v(t);
    for (int i = 0; i < v.n; i++) {
      const uint32_t c = v.code(i);
      s.push(c == kPoint || c == kArabic ? u' ' : c == 0x20bb7 ? u'吉' : c == u'髙' ? u'高' : c == u'﨑' ? u'崎' : (char16_t)v[i]);
      if (c == 0x20bb7) i++;
    } t.clear(); }
  { const View v(s);  // 1/3
    for (int i = 0; i < v.n;) {
      if (v[i] >= '1' && v[i] <= '9' && (v[i + 1] == '/' || v[i + 1] == u'⁄') && !is_digit(v[i - 1]) && !one_of(v[i - 1], u"./⁄-")) {
        const int b = i + 2, e = v[b] == '1' && v[b + 1] == '0' ? b + 2 : v[b] >= '2' && v[b] <= '9' ? b + 1 : 0;
        if (e && !is_digit(v[e]) && !one_of(v[e], u"/⁄-") && !(v[e] == '.' && is_digit(v[e + 1])) && v[skip_spaces(v, e)] != '(' && !v.has(e, u"から") && !v.has(e, u"まで") && !v.has(e, u"発売") && v[e] != u'締') {
          if (e - b == 2 || v[i] < v[b]) { t.append(v.s + b, e - b); put(t, u"分の"); t.push(v[i]); } else t.append(v.s + i, e - i);
          i = e; continue;
        }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);  // = between numbers
    for (int i = 0; i < v.n;) {
      if (is_digit(v[i - 1])) {
        int j = skip_spaces(v, i);
        if (v[j] == '=') { j = skip_spaces(v, j + 1); const bool minus = minus_sign(v[j]); if (is_digit(v[j + minus])) { put(t, u"イコール"); if (minus) put(t, u"マイナス"); i = j + minus; continue; } }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (is_digit(v[i - 1])) {
        const int j = skip_spaces(v, i), k = skip_spaces(v, j + 1);
        if (one_of(v[j], u"+×÷") && is_digit(v[k])) { put(t, v[j] == '+' ? u"プラス" : v[j] == u'×' ? u"カケル" : u"ワル"); i = k; continue; }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (is_digit(v[i - 1])) {
        const int j = skip_spaces(v, i), k = skip_spaces(v, j + 1); int e = k;
        while (is_digit(v[e]) || v[e] == '.') e++;
        if (minus_sign(v[j]) && e > k && v.has(e, u"イコール")) { put(t, u"マイナス"); i = k; continue; }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);  // negative numbers, but not ranges or things like COVID-19
    auto minus = [&](int i) { if (!minus_sign(v[i]) || !is_digit(v[i + 1])) return false; int e = i + 1; while (is_digit(v[e])) e++; return !(v[e] == '-' && is_digit(v[e + 1])); };
    for (int i = 0; i < v.n;) {
      if (!i && minus(0)) { put(t, u"マイナス"); i = 1; }
      else if ((is_space(v[i]) || one_of(v[i], u"(「『【〈《、。,:=〜~") || (v[i] >= 0x3041 && v[i] <= 0x3096)) && minus(i + 1)) { t.push(v[i]); put(t, u"マイナス"); i += 2; }
      else t.push(v[i++]);
    } next(); }
  { const View v(s);  // Fahrenheit
    for (int i = 0; i < v.n;) {
      const int n = v.has(i, u"マイナス") && is_digit(v[i + 4]) ? i + 4 : i;
      if (is_digit(v[n])) {
        int e = n; while (is_digit(v[e]) || v[e] == '.' || v[e] == ',') e++;
        int j = skip_spaces(v, e);
        if (v[j] == u'°') { j = skip_spaces(v, j + 1); if (v[j] == 'F' && !is_alpha(v[j + 1])) { put(t, u"華氏"); t.append(v.s + i, j + 1 - i); i = j + 1; continue; } }
        // The rest of this number cannot match either.
        t.append(v.s + i, e - i); i = e; continue;
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (v[i] == u'°') {
        const int j = skip_spaces(v, i + 1); int b = i - 1; while (v[b] == ' ') b--;
        if ((v[j] == 'C' || v[j] == 'F') && !is_alpha(v[j + 1])) { t.push(u'度'); i = j + 1; continue; }
        if (is_digit(v[b])) { t.push(u'度'); i++; continue; }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);  // spaces between a digit and something else; what stays keeps numbers apart
    for (int i = 0; i < v.n;) {
      if (v[i] != ' ') { t.push(v[i++]); continue; }
      const int j = skip_spaces(v, i), n = j - i; const bool before = i > 0, digit = is_digit(v[i - 1]), after = j < v.n, next_digit = is_digit(v[j]);
      int keep = n;
      if (digit) { if (after && !next_digit) keep = 0; else if (n >= 2) keep = next_digit ? 0 : 1; }
      else if (next_digit) keep = before ? 0 : 1;
      while (keep--) t.push(u' ');
      i = j;
    } next(); }
  { const View v(s);  // telephone numbers
    for (int i = 0; i < v.n;) {
      if (v[i] == '0' && !is_digit(v[i - 1])) {
        int e = i; while (is_digit(v[e])) e++;
        const int first = e;
        while (v[e] == '-' && is_digit(v[e + 1])) { e++; while (is_digit(v[e])) e++; }
        if (e > first) { put_each(t, v.sub(i, e)); i = e; continue; }
      }
      t.push(v[i++]);
    } next(); }
  for (size_t i = 1; i + 1 < s.size(); i++) if (s[i] == '.' && is_digit(s[i - 1]) && is_digit(s[i + 1])) s[i] = kPoint;
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (!is_digit(v[i])) { t.push(v[i++]); continue; }
      int e = i; while (is_digit(v[e])) e++;
      if (e - i <= 3) {  // 1,234,567
        int good = e;
        for (int k = e; v[k] == ',' && is_digit(v[k + 1]) && is_digit(v[k + 2]) && is_digit(v[k + 3]);) { k += 4; if (!is_digit(v[k])) good = k; else break; }
        e = good;
      }
      const View m = v.sub(i, e);
      if (v[i - 1] == kPoint) put_each(t, m); else put_number(t, m);
      if (v[e] == u'分') t.push(kArabic);
      i = e;
    } next(); }
  for (const char16_t c : s) if (c == kPoint) t.push(u'点'); else if (c != ' ' && c != 0x3000) t.push(c);
  next();
  for (size_t i = 1; i < s.size(); i++) if (s[i] == u'々' && is_kanji(s[i - 1])) s[i] = s[i - 1];
}

// ---- Dates and times ----
bool numeral(char16_t c) { return one_of(c, u"一二三四五六七八九"); }
bool numeral_or_ten(char16_t c) { return numeral(c) || c == u'十'; }
Kana number_kana(char16_t c) {
  switch (c) {
    case u'一': return KANA(u"イチ"); case u'二': return KANA(u"ニ"); case u'三': return KANA(u"サン"); case u'四': return KANA(u"ヨン"); case u'五': return KANA(u"ゴ");
    case u'六': return KANA(u"ロク"); case u'七': return KANA(u"ナナ"); case u'八': return KANA(u"ハチ"); case u'九': return KANA(u"キュウ"); case u'十': return KANA(u"ジュウ");
  }
  return nullptr;
}
Kana day_kana(char16_t c) {
  switch (c) {
    case u'二': return KANA(u"フツ"); case u'三': return KANA(u"ミッ"); case u'四': return KANA(u"ヨッ"); case u'五': return KANA(u"イツ"); case u'六': return KANA(u"ムイ");
    case u'七': return KANA(u"ナノ"); case u'八': return KANA(u"ヨウ"); case u'九': return KANA(u"ココノ"); case u'十': return KANA(u"トオ");
  }
  return nullptr;
}
Kana minute_kana(char16_t c) {
  switch (c) { case u'一': return KANA(u"イッ"); case u'六': return KANA(u"ロッ"); case u'八': return KANA(u"ハッ"); case u'十': return KANA(u"ジュッ"); case u'百': return KANA(u"ヒャッ"); }
  return nullptr;
}

/// calendar(): v holds the letters, with a box for each one outside the BMP.
void calendar(View v, Vec<Letter> &out, const Vec<uint16_t> &arabic) {
  auto set = [&](int i, Kana r, int fall) { if (!r) return; Letter &e = out[i]; if (same(e.r, r)) return; e.r = r; e.fall = (uint8_t)fall; if (!number_kana(e.c)) e.head = 0; };
  auto plain = [&](int i, int n) { for (int k = 0; k < n; k++) set(i + k, number_kana(v[i + k]), 0); };
  for (int i = 0; i < v.n; i++) {
    if (v[i] == u'入' && v[i - 1] == u'新' && v.has(i + 1, u"社員")) out[i].r = KANA(u"ニュウ");
    if (v[i] == u'会' && v.has(i - 2, u"飲み") && !one_of(v[i + 1], u"うっわいえお")) out[i].r = KANA(u"カイ");
    if (v[i] == u'橋' && v.has(i - 2, u"歩道")) out[i].r = KANA(u"キョウ");
  }
  for (int i = 0; i < v.n;) {  // days of the month
    if (one_of(v[i - 1], u"〇零一二三四五六七八九十百千万点第")) { i++; continue; }
    int day = -1, ten = 0, one = 0;  // position, and lengths of the two groups
    const int t = v[i] == u'十' ? 1 : (v[i] == u'二' || v[i] == u'三') && v[i + 1] == u'十' ? 2 : 0;
    for (int g = t ? 1 : 0; g >= 0 && day < 0; g--) {
      const int a = g ? t : 0;
      for (int b = numeral(v[i + a]) ? 1 : 0; b >= 0 && day < 0; b--) {
        const int d = i + a + b;
        if (v[d] == u'日' && v[d + 1] != u'本' && !(v[d + 1] == u'月' && v[d + 2] != u'曜')) { day = d; ten = a; one = b; }
      }
    }
    if (day < 0) { i++; continue; }
    const int from = i; const char16_t unit = one ? v[from + ten] : 0;
    i = day + 1;
    if (v[day + 1] == u'間' && !(v[day + 2] == u'に' && (v[day + 3] == u'合' || v[day + 3] == u'あ'))) set(day + 1, KANA(u"カン"), 0);
    if (day == from || (day == from + 1 && v[from] == u'一')) continue;
    if (day == from + 2 && v[from] == u'二' && v[from + 1] == u'十') { set(from, KANA(u"ハツ"), 0); set(from + 1, KANA(u""), 0); set(day, KANA(u"カ"), 0); continue; }
    if (unit == u'四' || !ten || (day == from + 1 && v[from] == u'十')) { plain(from, day - from - 1); set(day - 1, day_kana(v[day - 1]), 0); set(day, KANA(u"カ"), 0); continue; }
    plain(from, day - from);
    if (unit == u'七') set(day - 1, KANA(u"シチ"), 2);
    if (unit == u'九') set(day - 1, KANA(u"ク"), 1);
    set(day, KANA(u"ニチ"), 0);
  }
  for (int i = 0; i < v.n;) {  // digits read one by one
    int e = i; while (numeral(v[e]) || v[e] == u'零' || v[e] == u'〇') e++;
    if (e - i >= 4) for (int k = i; k < e; k++) if (one_of(v[k], u"一四七九")) set(k, number_kana(v[k]), 0);
    i = std::max(e, i + 1);
  }
  for (int i = 0; i < v.n; i++) if (v[i] == u'五' && v[i - 1] != u'十' && v[i + 1] == u'月') { int e = i + 2; while (numeral_or_ten(v[e])) e++; if (e > i + 2 && v[e] == u'日') set(i, KANA(u"ゴ"), 1); }
  for (int i = 0; i < v.n; i++) {
    const char16_t p = v[i - 1];
    if (v[i] != u'時' || !(one_of(p, u"二三四五六七八九十") || (p == u'一' && v[i - 2] == u'十'))) continue;
    if (same(out[i].r, KANA(u"トキ"))) set(i, KANA(u"ジ"), 1);
    if (p == u'七') set(i - 1, KANA(u"シチ"), 2);
    if (p == u'九') set(i - 1, KANA(u"ク"), 1);
    if (p == u'四') set(i - 1, KANA(u"ヨ"), 1);
  }
  for (int i = 0; i < v.n; i++) if (v[i] == u'日' && numeral(v[i - 1]) && v[i - 2] == u'点') { plain(i - 1, 1); set(i, KANA(u"ニチ"), 0); }
  for (int i = 0; i < v.n;) {  // minutes
    if (one_of(v[i - 1], u"〇零一二三四五六七八九十百千万")) { i++; continue; }
    int at = i;
    for (const char16_t u : {u'千', u'百', u'十'}) { if (v[at] == u) at++; else if (numeral(v[at]) && v[at + 1] == u) at += 2; }
    if (numeral(v[at])) at++;
    if (v[at] != u'分') { i++; continue; }
    const int from = i, n = at - from; i = at + 1;
    if (!n) continue;
    const char16_t last = v[at - 1]; const View after = v.sub(at + 1, v.n);
    const bool clock = v[from - 1] == u'時';
    if (!clock) {
      if (after[0] == u'の' && (numeral_or_ten(after[1]) || one_of(after[1], u"百千万"))) { plain(from, n); set(at, KANA(u"ブン"), 0); continue; }
      if ((n == 1 && numeral(last) && one_of(v[from - 1], u"割寸腹村")) || (n == 1 && v[from - 1] == u'度') || (last == u'五' && at >= 3 && v.has(at - 3, u"五分") && from >= at - 3 + 2)) { plain(from, n); set(at, KANA(u"ブ"), 0); continue; }
      const bool pair = after.has(0, u"五分"), pair_time = pair && one_of(after[2], u"間後前");
      if (n == 1 && last == u'五' && pair && !pair_time) { set(at, KANA(u"ブ"), 0); continue; }
      if (one_of(after[0], u"割咲刈粥丈袖目裂母類野岐散析担布位冊隊厘通") || (after[0] == u'子' && after[1] != u'供') || after.has(0, u"音符") || after.has(0, u"休符") || after.has(0, u"どおり") || (pair && !pair_time)) continue;
      bool counted = false; for (const uint16_t a : arabic) counted |= a == at;
      if (!counted) {
        int e = 1; while (numeral_or_ten(after[e])) e++;
        const bool idiom = (after[0] == u'の' && one_of(after[1], u"計魂星理")) || (after[0] == u'し' && after[1] != u'か') || after.has(0, u"する") || after.has(0, u"すれ") || after.has(0, u"され") || (numeral_or_ten(after[0]) && after[e] != u'秒');
        const bool ten = one_of(after[0], u"間後前毎") || after.has(0, u"以内") || after.has(0, u"ごと") || (after.has(0, u"おき") && after[2] != u'を') || after.has(0, u"遅れ");
        const bool round = (n == 1 && one_of(last, u"一五十")) || (n == 2 && v[from] == u'五' && last == u'十');
        const View b = v.sub(std::max(0, from - 3), from);
        const bool about = b.ends(b.n, u"あと") || b.ends(b.n, u"約") || b.ends(b.n, u"数") || b.ends(b.n, u"わずか");
        if (idiom || (round && !ten && !about && ((n == 1 && last == u'十') || b.n || after.n))) continue;
      }
    }
    plain(from, n - 1);
    const Kana f = minute_kana(last);
    set(at - 1, f ? f : number_kana(last), last == u'七' ? 2 : 1);
    set(at, one_of(last, u"二五七九") ? KANA(u"フン") : KANA(u"プン"), 0);
    if (after[0] == u'間') set(at + 1, KANA(u"カン"), 0);
  }
}

inline uint64_t mix(uint64_t h) { h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; return h ^ h >> 32; }
inline int bits_at(const uint8_t *p, uint32_t i, int bits) { const uint32_t b = i * bits; return p[b >> 3] >> (b & 7) & ((1 << bits) - 1); }
}  // namespace

bool Yomi::section(const char *name, Section &s) const {
  for (size_t i = 0; i < size_;) {
    const size_t n = data_[i];
    if (size_ - i < n + 5) return false;
    const uint8_t *p = data_ + i + 1 + n;
    const uint32_t len = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    if (len > size_ - i - n - 5) return false;
    if (strlen(name) == n && !memcmp(data_ + i + 1, name, n)) { s.p = p + 4; s.n = len; return true; }
    i += n + 5 + len;
  }
  return false;
}

bool Yomi::load(const void *data, size_t size) {
  data_ = (const uint8_t *)data; size_ = size;
  Section hdr;
  if (!data || !section("hdr", hdr) || !section("cp", cp_) || !section("nc", nc_) || !section("rs", rs_) || !section("ri", ri_) || !section("rh", rh_) || !section("bias", bias_) || !section("mem", mem_)) return false;
  const Json h((const char *)hdr.p, (const char *)hdr.p + hdr.n);
  struct Shape { int rows = 0, cols = 0; double base = 0, step = 0; bool powers = false; };
  auto shape = [&](const char *name, Shape &s) {
    Json j = h.at(name);
    if (!j.eat('[') || !j.eat('[')) return false;
    s.rows = j.integer(1, 65535); s.cols = 1;
    while (j.eat(',')) s.cols *= j.integer(1, 4096);
    if (!j.eat(']')) return false;
    if (j.eat(',')) { s.base = j.number(); j.eat(','); s.step = j.number(); s.powers = true; }
    return j.ok();
  };
  auto packed = [&](const char *name, int bits, bool by_column, Packed &p, Shape &s) {
    char scale[12]; Section a, b;
    strcpy(scale, name); strcat(scale, "s");
    if (!shape(name, s) || !section(name, a) || !section(scale, b)) return false;
    const size_t count = (size_t)s.rows * s.cols, scales = by_column ? s.cols : s.rows;
    if (a.n < (count * bits + 7) / 8 || b.n < (s.powers ? (scales + 1) / 2 : scales * 2)) return false;
    p.q = a.p; p.scale = b.p; p.rows = (uint16_t)s.rows; p.cols = (uint16_t)s.cols; p.bits = (uint8_t)bits;
    return true;
  };
  Shape emb, pe, up, out, acc, x;
  if (!packed("emb", 2, false, emb_, emb) || !packed("pe", 2, false, pe_, pe) || !packed("up", 2, true, up_, up) || !packed("out", 2, true, out_, out) || !packed("acc", 2, true, acc_, acc)) return false;
  if (!emb.powers || !pe.powers || up.powers || out.powers || acc.powers) return false;
  for (int i = 0; i < 16; i++) { emb_scale_[i] = (float)(exp2(emb.base + emb.step * i) / 2); pe_scale_[i] = (float)(exp2(pe.base + pe.step * i) / 2); }
  const int d = up.cols; Json loops = h.at("loops");
  spec_.d = d; spec_.blocks = 2; spec_.loops = loops.integer(1, 8); spec_.dilated = false;
  if (!loops.ok() || emb.cols != up.rows || d % 8 || up.rows % 8 || out.rows != d || acc.rows != d || acc.cols != 9 || pe.cols != out.cols || out.cols > 64) return false;
  for (int b = 0; b < 2; b++) {
    char name[8] = "dw.0"; name[3] = (char)('0' + b);
    if (!packed(name, 4, false, spec_.dw[b], x) || x.rows != d || x.cols != 7) return false;
    strcpy(name, "w1.0"); name[3] = (char)('0' + b);
    if (!packed(name, 2, true, spec_.w1[b], x) || x.rows != d || x.cols % 8 || x.cols > kMaxInner) return false;
    spec_.hidden = x.cols; name[1] = '2';
    if (!packed(name, 2, true, spec_.w2[b], x) || x.rows != spec_.hidden || x.cols != d) return false;
  }
  Section g, b;
  if (!shape("g", x) || x.powers || !section("g", g) || !section("b", b) || g.n < (size_t)spec_.layers() * d * 2 || b.n < (size_t)spec_.layers() * d * 2) return false;
  spec_.g = g.p; spec_.b = b.p;
  Json ab = h.at("ab"), mem = h.at("mem"), th = h.at("th");
  ab.eat('['); for (float &v : accent_bias_) { v = (float)ab.number(); ab.eat(','); }
  mem.eat('['); uint32_t m[5]; for (uint32_t &v : m) { v = mem.integer(0, 1 << 24); mem.eat(','); }
  threshold_ = (float)th.number();
  if (!ab.ok() || !mem.ok() || !th.ok()) return false;
  seed_ = m[0]; segment_ = m[1]; count_ = m[2]; slots_ = m[3]; print_ = m[4];
  if (print_ != 12 || !segment_ || segment_ & (segment_ - 1) || mem_.n < slots_ * 2 || (uint64_t)(count_ + 3) * segment_ > slots_) return false;

  // Characters: gaps as base-128 varints, and how many readings each one has.
  uint32_t at = 0, gap = 0; int shift = 0; uint32_t id = 4, r = 0, score = 0;
  chars_ = 0;
  if (cp_.n > 65535 || !marks_.exact((nc_.n + kStep - 1) / kStep)) return false;
  for (uint32_t i = 0; i < cp_.n; i++) {
    gap |= (uint32_t)(cp_.p[i] & 127) << shift; shift += 7;
    if (cp_.p[i] & 128) { if (shift > 21) return false; continue; }
    at += gap;
    if (at > 0xffff || chars_ >= nc_.n || !gap) return false;
    gap = 0; shift = 0;
    if (chars_ % kStep == 0) marks_[chars_ / kStep] = {(uint16_t)at, (uint16_t)(i + 1), (uint16_t)id, (uint16_t)r, (uint16_t)score};
    const int f = nc_.p[chars_++], count = f & 15;
    if (!count) return false;
    if (f & 16) id++;
    r += count; score += count - 1;
  }
  if (!chars_ || shift) return false;
  marks_.exact((chars_ + kStep - 1) / kStep);
  if (id > emb_.rows || r > ri_.n || r > rh_.n || r > 65535 || score > pe_.rows || bias_.n < (score * 6 + 7) / 8) return false;
  reading_count_ = 0;
  if (!rs_.n || rs_.n > 65535) return false;
  for (uint32_t i = 0, start = 0; i <= rs_.n; i++) {
    if (i < rs_.n && rs_.p[i]) { if (rs_.p[i] > kLong) return false; continue; }
    if (i == rs_.n && i == start) break;
    if (i == rs_.n) return false;  // the last reading must be terminated, it is used in place
    if (reading_count_++ % kStep == 0) readings_.push((uint16_t)start);
    start = i + 1;
  }
  for (uint32_t i = 0; i < r; i++) if ((uint32_t)(ri_.p[i] | rh_.p[i] << 8) > reading_count_) return false;
  return !heap_.failed;
}

bool Yomi::find(char16_t c, Char &o) const {
  const Mark *m = std::upper_bound(marks_.begin(), marks_.end(), (uint16_t)c, [](uint16_t x, const Mark &y) { return x < y.c; });
  if (m == marks_.begin()) return false;
  m--;
  uint32_t i = (uint32_t)(m - marks_.begin()) * kStep, id = m->id, at = m->c;
  const uint8_t *p = cp_.p + m->at;
  o.reading = m->reading; o.score = m->score;
  for (; at < c; i++) {
    if (i + 1 >= chars_) return false;
    const int f = nc_.p[i]; id += f >> 4 & 1; o.reading += f & 15; o.score += (f & 15) - 1;
    uint32_t gap = 0; int shift = 0;
    do { gap |= (uint32_t)(*p & 127) << shift; shift += 7; } while (*p++ & 128);
    at += gap;
  }
  if (at != c) return false;
  o.id = nc_.p[i] & 16 ? (int)id : 0; o.n = nc_.p[i] & 15;
  return true;
}

Kana Yomi::reading(uint32_t index) const {
  const uint32_t i = ri_.p[index] | rh_.p[index] << 8;
  if (i >= reading_count_) return KANA(u"");
  const uint8_t *p = rs_.p + readings_[i / kStep];
  for (uint32_t k = i % kStep; k; k--) p += strlen((const char *)p) + 1;
  return p;
}

/// Looks the context up in the table of exceptions, the longest first.
int Yomi::recall(const Vec<uint16_t> &x, int p) const {
  static const int8_t kContext[][2] = {{0, 1}, {1, 0}, {1, 1}, {0, 2}, {2, 0}, {1, 2}, {2, 1}, {0, 3}, {3, 0}, {2, 2}, {1, 3}, {3, 1}};
  constexpr uint64_t M = 0x9E3779B97F4A7C15ull;
  auto slot = [&](uint32_t i) { return (uint32_t)(mem_.p[2 * i] | mem_.p[2 * i + 1] << 8); };
  for (int t = 11; t >= 0; t--) {
    const int a = kContext[t][0], b = kContext[t][1];
    if (p < a || p + b >= (int)x.size()) continue;
    uint64_t h = (uint64_t)t + 1;
    for (int o = -a; o <= b; o++) h = mix((h + x[p + o] + 1) * M);
    h = mix(h + seed_ * M);
    const uint32_t st = (uint32_t)((h >> 32) * (count_ * segment_) >> 32);
    const uint64_t g = mix(h ^ M);
    uint32_t r = slot(st);
    for (uint32_t k = 1; k < 4; k++) r ^= slot((st + k * segment_) ^ (uint32_t)(g >> 16 * (k - 1) & (segment_ - 1)));
    if (r >> 4 == (uint32_t)(mix(g + M) >> 20 & 0xfff)) return r & 15;
  }
  return -1;
}

bool Yomi::read(Scratch &s, View text, Reading &out, const Vec<UserWord> *words, const Vec<uint8_t> *word_kana) {
  out.clear();
  Str a(heap_), b(heap_);
  Vec<uint16_t> arabic(heap_), x(heap_);
  prepare(text, a, b);
  b.clear();  // from here: one unit per letter
  x.push(0);
  const int user = words ? (int)words->size() : 0;
  const View v(a);
  bool gap = false;
  for (int i = 0; i < v.n; i++) {
    const uint32_t c = v.code(i);
    if (c > 0xffff) i++;
    if (c == kArabic) { arabic.push((uint16_t)out.letters.size()); gap = false; continue; }
    const int word = c >= kWord && c < (uint32_t)kWord + user ? (int)c - kWord : -1;
    if (word < 0 && !is_letter_or_number(c) && c != '_' && c != u'ー' && c != u'々' && c != '%') {
      if (gap) continue;  // a run of marks is one pause
      gap = true;
      Char e;
      out.letters.push({u'、', 0, 0, find(u'、', e) ? reading(e.reading) : KANA(u"")}); x.push(1); b.push(u'、');
      continue;
    }
    gap = false;
    Letter l{c < 0x10000 ? (char16_t)c : (char16_t)0, 0, 0, KANA(u"")};
    Char e; const bool known = c < 0x10000 && word < 0 && find((char16_t)c, e);
    const int letter = c < 0x10000 ? letter_of((char16_t)c) : -1;
    if (word >= 0) { l.r = word_kana->data() + (*words)[word].kana; }
    else if (letter >= 0) l.r = letter_name(letter);
    else if (known) l.r = reading(e.reading);
    else if (c < 0x10000) l.r = single(kana_code(c >= 0x3041 && c <= 0x3096 ? (char16_t)(c + 96) : (char16_t)c));
    out.letters.push(l);
    x.push(word >= 0 ? 2 : known && e.id ? (uint16_t)e.id : is_kanji(c) ? 2 : 3);
    b.push(c < 0x10000 ? (char16_t)c : u'□');
  }
  const int n = (int)out.letters.size();
  if (heap_.failed) return false;
  if (!n) return true;
  if (n > 65000) return false;
  x.push(0);

  const int rows = n + 2, d = spec_.d, de = emb_.cols, dout = out_.cols;
  Vec<float> h(heap_, Mem::Fast);
  if (!s.fit(spec_, kChunk) || !cnn_.init(spec_, kChunk, rows) || !h.exact((size_t)kChunk * d)) return false;
  int done = 0;
  auto settled = [&](int m) {  // rows out of the network: choose readings and accents
    for (int i = 0; i < m; i++, done++) {
      if (!done || done > n) continue;
      Letter &l = out.letters[done - 1];
      const float scale = quantize(&h[(size_t)i * d], s.q.data(), d);
      float z[64], ac[9 + 7];
      Char e;
      const int word = l.c >= kWord && l.c < kWord + user ? l.c - kWord : -1;
      if (word < 0 && l.c && letter_of(l.c) < 0 && find(l.c, e) && e.n > 1) {
        multiply(s.q.data(), &scale, 1, out_, s.tile[0], z, dout, false, false);
        float score[16]; score[0] = 0;
        for (int k = 1; k < e.n; k++) {
          const uint32_t row = e.score + k - 1, base = row * dout;
          float sum = 0;
          for (int j = 0; j < dout; j++) sum += (float)(2 * bits_at(pe_.q, base + j, 2) - 3) * z[j];
          const uint32_t bit = row * 6, at = bit >> 3;
          const int bias = (bias_.p[at] | (at + 1 < bias_.n ? bias_.p[at + 1] << 8 : 0)) >> (bit & 7) & 63;
          score[k] = sum * pe_scale_[bits_at(pe_.scale, row, 4)] + (float)bias / 4 - 10;
        }
        int a1 = 0, b1 = -1;
        for (int k = 1; k < e.n; k++) if (score[k] > score[a1]) { b1 = a1; a1 = k; } else if (b1 < 0 || score[k] > score[b1]) b1 = k;
        if (score[a1] - score[b1] <= threshold_) { const int r = recall(x, done); if (r >= 0 && r < e.n) a1 = r; }
        l.r = reading(e.reading + a1);
      }
      multiply(s.q.data(), &scale, 1, acc_, s.tile[0], ac, 9, false, false);
      auto top = [&](int from, int to) { int best = from; for (int k = from + 1; k < to; k++) if (ac[k] + accent_bias_[k] > ac[best] + accent_bias_[best]) best = k; return best - from; };
      l.head = (uint8_t)top(0, 2); l.fall = (uint8_t)top(2, 9);
      if (word >= 0 && (*words)[word].has_accent) l.fall = (*words)[word].fall;
    }
  };
  for (int fed = 0; fed < rows;) {
    const int m = std::min(kChunk, rows - fed);
    int16_t row[64] __attribute__((aligned(16)));
    float line[64];
    if (de > 64) return false;
    // embedding -> d
    for (int i = 0; i < m; i++) {
      const uint32_t id = x[fed + i]; const float scale = emb_scale_[bits_at(emb_.scale, id, 4)];
      for (int j = 0; j < de; j++) line[j] = (float)(2 * bits_at(emb_.q, id * de + j, 2) - 3) * scale;
      s.scale[i] = quantize(line, row, de);
      memcpy(s.q.data() + (size_t)i * de, row, de * sizeof(int16_t));
    }
    multiply(s.q.data(), s.scale, m, up_, s.tile[0], h.data(), d, false, false);
    for (int i = 0; i < m; i++) normalize(&h[(size_t)i * d], &h[(size_t)i * d], d, nullptr, nullptr);
    fed += m;
    settled(cnn_.push(s, h.data(), m, h.data()));
  }
  while (const int m = cnn_.finish(s, h.data())) settled(m);
  calendar(View(b), out.letters, arabic);
  phrases(out);
  return !heap_.failed;
}

void Yomi::phrases(Reading &r) const {
  bool gap = false;
  for (uint32_t i = 0; i < r.letters.size(); i++) {
    const Letter &e = r.letters[i];
    if (e.c == u'、') { gap = !r.phrases.empty(); continue; }
    const int len = length(e.r);
    if (!len) continue;
    if (r.phrases.empty() || gap || e.head) { const uint32_t at = (uint32_t)r.kana.size(); if (!r.phrases.push({at, at, -1, gap})) return; }
    gap = false;
    Phrase &p = r.phrases.back();
    if (e.fall && p.fall < 0) {
      int k = std::min((int)e.fall, len);
      if (k < len && one_of(kana_char(e.r[k]), u"ァィゥェォャュョヮ")) k++;
      p.fall = (int)(p.to - p.from) + k;
    }
    r.kana.append(e.r, len);
    for (int k = 0; k < len; k++) r.source.push((uint16_t)i);
    p.to = (uint32_t)r.kana.size();
  }
}

void Yomi::mark(const Reading &r, Str &o) {
  for (size_t i = 0; i < r.phrases.size(); i++) {
    const Phrase &p = r.phrases[i];
    if (i) o.push(p.pause ? u'_' : u'/');
    for (uint32_t k = p.from; k <= p.to; k++) { if ((int)(k - p.from) == p.fall) o.push(u'\''); if (k < p.to) o.push(kana_char(r.kana[k])); }
  }
}
}  // namespace mame
