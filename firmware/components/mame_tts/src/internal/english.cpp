// SPDX-License-Identifier: Apache-2.0
// Ported from src/english.js of mame-tts (Copyright 2026 shunmoridev, Apache-2.0).
// Each regular expression there is a loop here, in the same order.
#include "optimize.h"
#include "english.h"
#include <algorithm>
#include "english_words.inc"

namespace mame {
namespace {
constexpr int kChunk = 8;
const char kPhones[] = "AA AE AH AX AO AW AY EH ER EY IH IY OW OY UH UW B CH D DH F G HH JH K L M N NG P R S SH T TH V W Y Z ZH ";
const char kLetterKana[] = "エー|ビー|シー|ディー|イー|エフ|ジー|エイチ|アイ|ジェー|ケー|エル|エム|エヌ|オー|ピー|キュー|アール|エス|ティー|ユー|ブイ|ダブリュー|エックス|ワイ|ゼット|";
const char kFix[] = "you ユー|youtube ユーチューブ|claude クロード|nasa ナサ|anthropic アンソロピック|chatgpt チャットジーピーティー|";
const char *const kOnes[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
const char *const kTens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

/// The value of a word in "word value|word value|...".
bool look_up(const char *list, const char *word, const char *&value, size_t &n) {
  const size_t len = strlen(word);
  for (const char *p = list; *p;) {
    const char *end = strchr(p, '|');
    if (!strncmp(p, word, len) && p[len] == ' ') { value = p + len + 1; n = end - value; return true; }
    p = end + 1;
  }
  return false;
}
/// The n-th item of "a|b|...".
const char *item(const char *list, int n, size_t &len) {
  while (n--) list = strchr(list, '|') + 1;
  len = strchr(list, '|') - list;
  return list;
}

void squeeze(View v, Str &o) {
  for (int i = 0; i < v.n;) {
    int j = i + 1;
    if (is_alpha(v[i])) while (j < v.n && v[j] == v[i]) j++;
    const int keep = j - i >= 10 ? 3 : j - i;
    for (int k = 0; k < keep; k++) o.push(v[i]);
    i = j;
  }
}

void put_number(Str &o, uint64_t n) {  // words separated by spaces
  if (n < 20) return put_ascii(o, kOnes[n]);
  if (n < 100) { put_ascii(o, kTens[n / 10]); if (n % 10) { o.push(' '); put_ascii(o, kOnes[n % 10]); } return; }
  static const struct { uint64_t u; const char *name; } kUnits[] = {{1000000000, " billion"}, {1000000, " million"}, {1000, " thousand"}, {100, " hundred"}};
  for (const auto &x : kUnits) if (n >= x.u) { put_number(o, n / x.u); put_ascii(o, x.name); if (n % x.u) { o.push(' '); put_number(o, n % x.u); } return; }
}
void put_digits(Str &o, View m) {
  if (m.n < 11) { uint64_t n = 0; for (int i = 0; i < m.n; i++) n = n * 10 + (m[i] - '0'); put_number(o, n); }
  else for (int i = 0; i < m.n; i++) { if (i) o.push(' '); put_ascii(o, kOnes[m[i] - '0']); }
}
void put_year(Str &o, View y) {
  const int n = (y[0] - '0') * 1000 + (y[1] - '0') * 100 + (y[2] - '0') * 10 + y[3] - '0';
  if (n % 1000 < 10) return put_number(o, n);
  put_number(o, n / 100); o.push(' ');
  if (y[2] != '0') put_number(o, n % 100);
  else if (y[3] == '0') put_ascii(o, "hundred");
  else { put_ascii(o, "oh "); put_ascii(o, kOnes[y[3] - '0']); }
}

int digits_from(View v, int i) { int j = i; while (is_digit(v[j])) j++; return j; }
int spaces_from(View v, int i) { int j = i; while (v[j] == ' ') j++; return j; }

struct Word { uint16_t at, n; char sep; };

/// Everything words() in english.js does before it looks for words. s and t swap roles after each rule.
void expand(Str &s, Str &t) {
  auto next = [&] { s.swap(t); t.clear(); };
  // 5 km -> 5 kilometers
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (is_digit(v[i]) && !(i && (is_digit(v[i - 1]) || v[i - 1] == '.' || v[i - 1] == ','))) {
        int j = i + 1; while (is_digit(v[j]) || v[j] == '.' || v[j] == ',') j++;
        const int u = spaces_from(v, j);
        static const char *const kUnits[][2] = {{"km/h", "kilometer per hour"}, {"km", "kilometer"}, {"cm", "centimeter"}, {"mm", "millimeter"}, {"kg", "kilogram"}};
        bool done = false;
        for (const auto &x : kUnits) if (v.has(u, x[0])) {
          const int e = u + (int)strlen(x[0]);
          if (is_alpha(v[e]) || is_digit(v[e]) || v[e] == '/') continue;
          t.append(v.s + i, j - i); t.push(' ');
          const char *name = x[1], *rest = strchr(name, ' ');
          if (j - i == 1 && v[i] == '1') put_ascii(t, name);
          else { for (const char *p = name; *p && p != rest; p++) t.push(*p); t.push('s'); if (rest) put_ascii(t, rest); }
          i = e; done = true; break;
        }
        if (done) continue;
        t.append(v.s + i, j - i); i = j; continue;
      }
      t.push(v[i++]);
    } next(); }
  for (char16_t &c : s) if (c == u'’' || c == u'‘') c = '\'';
  // Mr. -> mister, p.m. -> PM
  { const View v(s);
    static const char *const kAbbr[][2] = {{"Mr.", "mister"}, {"Mrs.", "missus"}, {"Ms.", "miss"}, {"Dr.", "doctor"}, {"St.", "saint"}, {"vs.", "versus"}};
    for (int i = 0; i < v.n;) {
      bool done = false;
      if (!is_word(v[i - 1])) for (const auto &x : kAbbr) if (v.has(i, x[0])) { put_ascii(t, x[1]); i += (int)strlen(x[0]); done = true; break; }
      if (!done) t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (!is_word(v[i - 1]) && is_alpha(v[i]) && v[i + 1] == '.' && is_alpha(v[i + 2]) && v[i + 3] == '.') { t.push(upper(v[i])); t.push(upper(v[i + 2])); t.push(' '); i += 4; }
      else t.push(v[i++]);
    } next(); }
  // -5 -> minus 5
  { const View v(s);
    auto minus = [&](int i) {
      if (v[i] != '-' && v[i] != u'−') return false;
      const int d = i + 1 + (v[i + 1] == '$');
      if (!is_digit(v[d])) return false;
      const int e = digits_from(v, i + 1);
      return !(e > i + 1 && v[e] == '-' && is_digit(v[e + 1]));
    };
    for (int i = 0; i < v.n;) {
      if (!i && minus(0)) { put_ascii(t, "minus "); i = 1; }
      else if ((is_space(v[i]) || one_of(v[i], u"(\"',:=~")) && minus(i + 1)) { t.push(v[i]); put_ascii(t, "minus "); i += 2; }
      else t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n; i++) if (!(v[i] == ',' && is_digit(v[i - 1]) && is_digit(v[i + 1]) && is_digit(v[i + 2]) && is_digit(v[i + 3]))) t.push(v[i]);
    next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (v[i] == '$' && is_digit(v[i + 1])) {
        int j = digits_from(v, i + 1);
        if (v[j] == '.' && is_digit(v[j + 1])) j = digits_from(v, j + 1);
        for (const char *u : {" hundred", " thousand", " million", " billion"}) if (v.has(j, u)) { j += (int)strlen(u); break; }
        t.append(v.s + i + 1, j - i - 1); put_ascii(t, " dollars"); i = j;
      } else t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      const char16_t c = v[i];
      if (c == u'°') {
        const int j = spaces_from(v, i + 1); int b = i - 1; while (v[b] == ' ') b--;
        if ((v[j] == 'C' || v[j] == 'F') && !is_word(v[j + 1])) { put_ascii(t, v[j] == 'C' ? " degrees Celsius " : " degrees Fahrenheit "); i = j + 1; continue; }
        if (is_digit(v[b])) { put_ascii(t, " degrees "); i++; continue; }
      }
      const char *w = c == '%' ? " percent " : c == '&' ? " and " : c == '+' ? " plus " : c == '@' ? " at " : nullptr;
      if (w) put_ascii(t, w); else t.push(c);
      i++;
    } next(); }
  // Years
  { const View v(s);
    for (int i = 0; i < v.n;) {
      const bool shape = is_digit(v[i]) && is_digit(v[i + 1]) && is_digit(v[i + 2]) && is_digit(v[i + 3]) && ((v[i] == '1' && v[i + 1] != '0') || (v[i] == '2' && v[i + 1] == '0'));
      if (shape && !is_digit(v[i - 1]) && v[i - 1] != '.') {
        const int e = i + 4;
        if (!is_digit(v[e + (v[e] == '.')]) && !v.has(e, " dollars") && !v.has(e, " percent")) { t.push(' '); put_year(t, v.sub(i, e)); t.push(' '); i = e; continue; }
      }
      t.push(v[i++]);
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (!is_digit(v[i])) { t.push(v[i++]); continue; }
      const int j = digits_from(v, i);
      if (v[j] == '.' && is_digit(v[j + 1])) {
        const int e = digits_from(v, j + 1);
        t.push(' '); put_digits(t, v.sub(i, j)); put_ascii(t, " point ");
        for (int k = j + 1; k < e; k++) { if (k > j + 1) t.push(' '); put_ascii(t, kOnes[v[k] - '0']); }
        t.push(' '); i = e;
      } else { t.append(v.s + i, j - i); i = j; }
    } next(); }
  { const View v(s);
    for (int i = 0; i < v.n;) {
      if (!is_digit(v[i])) { t.push(v[i++]); continue; }
      const int j = digits_from(v, i);
      t.push(' '); put_digits(t, v.sub(i, j)); t.push(' '); i = j;
    } next(); }
}

void find_words(View v, Vec<Word> &o) {
  auto rank = [](char c) { return c == ',' ? 1 : c == '.' ? 2 : c == '!' ? 3 : c == '?' ? 4 : 0; };
  for (int i = 0; i < v.n;) {
    if (is_alpha(v[i])) {
      int j = i; while (is_alpha(v[j])) j++;
      while (v[j] == '\'' && is_alpha(v[j + 1])) { j++; while (is_alpha(v[j])) j++; }
      o.push({(uint16_t)i, (uint16_t)(j - i), 0}); i = j; continue;
    }
    if (!o.empty() && one_of(v[i], u",;:—–.?!…()")) {
      const char k = v[i] == '?' ? '?' : v[i] == '!' ? '!' : v[i] == '.' || v[i] == u'…' ? '.' : ',';
      if (rank(k) > rank(o.back().sep)) o.back().sep = k;
    }
    i++;
  }
}

bool all_upper(const char16_t *w, int n) { for (int i = 0; i < n; i++) if (is_lower(w[i])) return false; return true; }
bool has_vowel(const char16_t *w, int n) { for (int i = 0; i < n; i++) if (one_of(w[i], u"AEIOU")) return true; return false; }
/// w in lower case, without apostrophes if strip. False if it does not fit.
bool to_lower(const char16_t *w, int n, char *o, int room, bool strip = false) {
  int k = 0;
  for (int i = 0; i < n; i++) { if (strip && w[i] == '\'') continue; if (k + 1 >= room) return false; o[k++] = (char)lower(w[i]); }
  o[k] = 0;
  return true;
}
}  // namespace

void put_letter_name(Str &o, int letter) {
  if (letter < 0 || letter > 25) return;
  size_t n; const char *p = item(kLetterKana, letter, n);
  put_utf8(o, p, n);
}

bool English::load(const void *data, size_t size) {
  Tensors t;
  if (!t.open(data, size)) return false;
  const int d = t.cfg("d");
  if (!load_stack(t, "st", d, t.cfg("ex"), t.cfg("blocks"), t.cfg("loops"), 2, spec_) || !t.packed("emb", 28, d, 4, false, emb_)) return false;
  text_ = (const char *)data + 4;
  size_t at = t.tail();
  for (int k = 0; k < 2; k++) {
    Json j = t.header().at(k ? "VK" : "VC");
    Vec<uint16_t> &l = labels_[k];
    if (!j.eat('[')) return false;
    while (j.ok() && !j.peek(']')) { const char *s; size_t n; if (!j.string(s, n) || s - text_ > 65535) return false; l.push((uint16_t)(s - text_)); j.eat(','); }
    if (!j.ok() || l.size() > 256) return false;
    if (!t.packed(k ? "o2" : "o1", d, (int)l.size(), 2, true, o_[k]) || !(bias_[k] = t.half(k ? "b2" : "b1", l.size()))) return false;
  }
  Json x = t.header().at("x");
  if (!x.eat('[')) return false;
  for (int k = 0; k < 2; k++) {
    uint32_t n[5];
    if (!x.eat('[')) return false;
    for (uint32_t &v : n) { v = x.integer(0, 1 << 24); x.eat(','); }
    if (!x.eat(']')) return false;
    x.eat(',');
    if (n[0] != n[2] || n[3] != n[4] || n[3] > 65535 || (uint64_t)n[0] * 2 + n[1] + (uint64_t)n[3] * 2 > size - at) return false;
    const uint8_t *p = (const uint8_t *)data + at;
    Exceptions &e = x_[k];
    e.prefix = p; e.rest = p + n[0]; e.count = e.rest + n[1]; e.pos = e.count + n[2]; e.label = e.pos + n[3]; e.n = n[0]; e.rest_size = n[1]; e.pos_size = n[3];
    at += (size_t)n[0] * 2 + n[1] + (size_t)n[3] * 2;
    char word[46] = ""; uint32_t r = 0, pos = 0;
    for (uint32_t i = 0; i < e.n; i++) {
      const uint32_t from = r; size_t len = strlen(word);
      if (e.prefix[i] > len) return false;
      for (len = e.prefix[i]; r < e.rest_size && e.rest[r] != '\n'; r++) { if (len + 1 >= sizeof word) return false; word[len++] = (char)e.rest[r]; }
      word[len] = 0;
      if (r++ >= e.rest_size) return false;
      if (i % kStep == 0) { Mark m; m.rest = from; m.pos = (uint16_t)pos; memcpy(m.word, word, sizeof word); if (!marks_[k].push(m)) return false; }
      pos += e.count[i];
      if (pos > e.pos_size) return false;
    }
    for (uint32_t i = 0; i < e.pos_size; i++) if (e.label[i] >= labels_[k].size() || e.pos[i] >= kLongest) return false;
  }
  return !heap_.failed;
}

bool English::exception(int kana, const char *word, const uint8_t **pos, const uint8_t **label, int *count) const {
  const Exceptions &e = x_[kana]; const Vec<Mark> &marks = marks_[kana];
  int lo = 0, hi = (int)marks.size();
  while (lo < hi) { const int m = (lo + hi) / 2; if (strcmp(marks[m].word, word) <= 0) lo = m + 1; else hi = m; }
  if (!lo) return false;
  const Mark &m = marks[lo - 1];
  char w[46]; memcpy(w, m.word, sizeof w);
  uint32_t r = m.rest, p = m.pos;
  const uint32_t first = (lo - 1) * kStep;
  for (uint32_t i = first; i < e.n && i < first + kStep; i++) {
    size_t len = e.prefix[i];
    if (i == first) while (e.rest[r] != '\n') r++;  // w already holds it
    else { for (; e.rest[r] != '\n'; r++) w[len++] = (char)e.rest[r]; w[len] = 0; }
    r++;
    if (!strcmp(w, word)) { *pos = e.pos + p; *label = e.label + p; *count = e.count[i]; return true; }
    p += e.count[i];
  }
  return false;
}

int English::classify(Scratch &s, const char *word, int kana, uint8_t *out) {
  const int len = (int)strlen(word), n = len + 2, d = spec_.d, classes = (int)labels_[kana].size();
  if (!s.fit(spec_, kChunk, n)) return 0;
  Vec<float> h(heap_, Mem::Fast);
  if (!h.exact((size_t)n * d)) return 0;
  for (int i = 0; i < n; i++) {
    const char c = i && i <= len ? word[i - 1] : 0;
    const int row = !c ? 0 : c == '\'' ? 27 : c - 'a' + 1;
    const float scale = half_at(emb_.scale, row) * 0.5f;
    for (int j = 0; j < d; j++) { const size_t k = (size_t)row * d + j; h[(size_t)i * d + j] = (float)(2 * (emb_.q[k >> 1] >> (k & 1) * 4 & 15) - 15) * scale; }
    normalize(&h[(size_t)i * d], &h[(size_t)i * d], d, nullptr, nullptr);
  }
  run_whole(spec_, s, h.data(), n, kChunk);
  float *z = s.wide.data();
  for (int i = 1; i <= len; i++) {
    const float scale = quantize(&h[(size_t)i * d], s.q.data(), d);
    multiply(s.q.data(), &scale, 1, o_[kana], s.tile[0], z, classes, false, false);
    int best = 0; float top = 0;
    for (int k = 0; k < classes; k++) { const float v = z[k] + half_at(bias_[kana], k); if (!k || v > top) { top = v; best = k; } }
    out[i - 1] = (uint8_t)best;
  }
  const uint8_t *pos, *label; int count;
  if (exception(kana, word, &pos, &label, &count)) for (int i = 0; i < count; i++) if (pos[i] < len) out[pos[i]] = label[i];
  return len;
}

/// "HH AH0 L" -> ids and stress marks. weak: AH0 becomes AX0. secondary: the first 1 becomes 2.
bool English::phonemes(const char *p, size_t n, Sequence &out, bool weak, bool secondary) {
  bool any = false;
  for (const char *end = p + n; p < end;) {
    if (*p == ' ') { p++; continue; }
    char name[4] = ""; int len = 0, stress = -1;
    for (; p < end && *p != ' '; p++) { if (is_digit(*p)) stress = *p - '0'; else if (len < 3) name[len++] = *p; }
    if (secondary && stress == 1) { stress = 2; secondary = false; }
    if (weak && stress == 0 && !strcmp(name, "AH")) strcpy(name, "AX");
    int id = 53; const char *q = kPhones;
    while (*q && !(!strncmp(q, name, len) && q[len] == ' ')) { q = strchr(q, ' ') + 1; id++; }
    if (!*q) continue;
    out.add(id, stress < 0 ? 1 : stress == 0 ? 1 : stress == 1 ? 3 : 2);
    any = true;
  }
  return any;
}

bool English::phones(Scratch &s, const char16_t *w, int n, Sequence &out) {
  auto name = [&](char16_t c, bool secondary = false) { if (!is_alpha(c)) return; size_t len; const char *p = item(kNames, lower(c) - 'a', len); phonemes(p, len, out, false, secondary); };
  auto spell = [&] { for (int i = 0; i < n; i++) name(w[i]); return true; };
  if (n > kLongest) return spell();
  if (n == 1) { name(w[0]); return true; }
  char l[kLongest + 1]; to_lower(w, n, l, sizeof l);
  const uint8_t *pos, *label; int count; const char *v; size_t len;
  if (all_upper(w, n) && !exception(0, l, &pos, &label, &count) && (n < 4 || !has_vowel(w, n)) && !look_up(kWeak, l, v, len)) {
    int m = 0; while (m < n && w[m] != '\'') m++;
    for (int i = 0; i < m; i++) name(w[i], i < m - 1);
    return true;
  }
  uint8_t c[kLongest]; bool any = false;
  const int k = classify(s, l, 0, c);
  for (int i = 0; i < k; i++) { const char *p = text_ + labels_[0][c[i]]; any |= phonemes(p, strchr(p, '"') - p, out, true); }
  return any || spell();
}

bool English::symbols(Scratch &s, View in, Sequence &out) {
  Str a(heap_), b(heap_); Vec<Word> list(heap_), words(heap_);
  squeeze(in, a); expand(a, b);
  if (heap_.failed || a.size() > 65535) return false;
  find_words(a, list);
  const View v(a);
  for (const Word &w : list) {  // GitHub -> Git Hub
    bool camel = false;
    for (int i = w.at; i + 1 < w.at + w.n; i++) camel |= is_lower(v[i]) && is_upper(v[i + 1]);
    if (!camel) { words.push(w); continue; }
    const View t = v.sub(w.at, w.at + w.n);
    for (int i = 0; i < t.n;) {
      int up = i; while (is_upper(t[up])) up++;
      int e;
      if (up - i >= 3 && is_lower(t[up])) e = up - 1;
      else {
        e = i + (is_upper(t[i]) ? 1 : 0); const int from = e;
        while (is_lower(t[e]) || t[e] == '\'') e++;
        if (e == from) { e = i + 1; while (is_upper(t[e]) || t[e] == '\'') e++; }
      }
      words.push({(uint16_t)(w.at + i), (uint16_t)(e - i), 0}); i = e;
    }
    words.back().sep = w.sep;
  }
  if (words.empty()) return false;
  if (!words.back().sep || words.back().sep == ',') words.back().sep = '.';
  out.clear(); out.add(1, 0);
  for (size_t i = 0; i < words.size(); i++) {
    const Word &w = words[i]; const bool last = i + 1 == words.size();
    const char16_t *p = a.data() + w.at; const char *weak; size_t len; char l[8];
    if (!w.sep && !last && !(w.n > 1 && all_upper(p, w.n)) && to_lower(p, w.n, l, sizeof l) && look_up(kWeak, l, weak, len)) phonemes(weak, len, out);
    else phones(s, p, w.n, out);
    out.add(last ? w.sep == '?' ? 6 : w.sep == '!' ? 7 : 5 : w.sep ? 5 : 3, 0);
  }
  out.add(2, 0);
  return !heap_.failed;
}

void English::read_kana(Scratch &s, const char *word, int n, Str &out) {
  if (n > kLongest) { for (int i = 0; i < n; i++) put_letter_name(out, word[i] - 'a'); return; }
  const char *v; size_t len;
  if (look_up(kKana, word, v, len)) return put_utf8(out, v, len);
  uint8_t c[kLongest];
  const int k = classify(s, word, 1, c);
  for (int i = 0; i < k; i++) for (const char *p = text_ + labels_[1][c[i]]; *p != '"';) { const char *e = p; while (*e != '"' && *e != ' ') e++; put_utf8(out, p, e - p); p = *e == ' ' ? e + 1 : e; }
}

/// One match of [A-Za-z]+(?:'[a-z]+)?
void English::mix_word(Scratch &s, const char16_t *w, int n, Str &out) {
  const bool caps = all_upper(w, n);
  char l[64], plain[64]; const char *v; size_t len;
  const bool fits = to_lower(w, n, l, sizeof l) && to_lower(w, n, plain, sizeof plain, true);
  if (fits && look_up(kFix, plain, v, len)) return put_utf8(out, v, len);
  if (fits && !caps && look_up(kKana, l, v, len)) return put_utf8(out, v, len);
  // didn't, it's, we'll
  const View t(w, n);
  int quote = 0; while (quote < n && w[quote] != '\'') quote++;
  if (quote < n) {
    const View tail = t.sub(quote + 1, n);
    const bool nt = tail.n == 1 && tail[0] == 't' && quote > 1 && w[quote - 1] == 'n';
    const char *suffix = nullptr;
    if (tail.n == 2 && tail.has(0, "ll")) suffix = "ル"; else if (tail.n == 2 && tail.has(0, "ve")) suffix = "ブ"; else if (tail.n == 2 && tail.has(0, "re")) suffix = "ア";
    else if (tail.n == 1 && tail[0] == 'd') suffix = "ド"; else if (tail.n == 1 && tail[0] == 'm') suffix = "ム"; else if (tail.n == 1 && tail[0] == 's') suffix = "";
    if (nt || suffix) {
      const int stem = nt ? quote - 1 : quote; const size_t from = out.size();
      if (stem < 2) put_letter_name(out, lower(w[0]) - 'a'); else mix_word(s, w, stem, out);
      if (nt) return put(out, u"ント");
      if (*suffix) return put_utf8(out, suffix, strlen(suffix));
      const char16_t last = out.size() > from ? out.back() : 0;
      if (last == u'ト' || last == u'ド') { out.pop(); out.push(last == u'ト' ? u'ツ' : u'ズ'); }
      else out.push(one_of(last, u"クプフ") ? u'ス' : u'ズ');
      return;
    }
  }
  bool y = false; for (int i = 0; i < n; i++) y |= one_of(lower(w[i]), u"aeiouy");
  const uint8_t *pos, *label; int count;
  if (n < 2 || !y || (caps && !(fits && exception(1, plain, &pos, &label, &count)) && (n < 5 || !has_vowel(w, n)))) { for (int i = 0; i < n; i++) out.push(upper(w[i])); return; }
  for (int i = 0; i < n;) {
    if (w[i] == '\'') { i++; continue; }
    int up = i; while (is_upper(t[up])) up++;
    int e;
    if (up - i >= 3 && is_lower(t[up])) e = up - 1;
    else if (up - i <= 1 && is_lower(t[up])) { e = up; while (is_lower(t[e])) e++; }
    else e = up;
    if (e - i < 2 || (!caps && all_upper(w + i, e - i))) for (int k = i; k < e; k++) put_letter_name(out, lower(w[k]) - 'a');
    else {
      Vec<char> p(heap_);
      if (!p.exact(e - i + 1)) return;
      to_lower(w + i, e - i, p.data(), e - i + 1); read_kana(s, p.data(), e - i, out);
    }
    i = e;
  }
}

bool English::mix(Scratch &s, View in, Str &out) {
  Str a(heap_), b(heap_);
  squeeze(in, a);
  { // Units after a number
    static const struct { const char *unit, *kana; } kUnits[] = {{"km/h", "キロメートルマイジ"}, {"m/s", "メートルマイビョウ"}, {"km", "キロメートル"}, {"KG", "キログラム"}, {"kg", "キログラム"}, {"cm", "センチメートル"}, {"CM", "センチメートル"},
      {"mm", "ミリメートル"}, {"mg", "ミリグラム"}, {"ml", "ミリリットル"}, {"g", "グラム"}, {"m", "メートル"}, {"L", "リットル"}};
    const View v(a);
    for (int i = 0; i < v.n;) {
      int k = i - 1; bool done = false;
      if (is_alpha(v[i])) {
        while (v[k] == ' ') k--;
        if (is_digit(v[k])) for (const auto &u : kUnits) {
          const int len = (int)strlen(u.unit); bool same = v.has(i, u.unit);
          if (!strcmp(u.unit, "km") || !strcmp(u.unit, "kg") || !strcmp(u.unit, "ml")) {  // [kK][mM], [kK]g, m[lL]
            const char16_t x = v[i], z = v[i + 1];
            same = u.unit[1] == 'm' ? lower(x) == 'k' && lower(z) == 'm' : u.unit[1] == 'g' ? lower(x) == 'k' && z == 'g' : x == 'm' && lower(z) == 'l';
          }
          const char16_t after = v[i + len];
          if (!same || is_alpha(after) || is_digit(after) || after == '/' || (u.unit[0] == 'L' && v.has(i + 1, u"サイズ"))) continue;
          put_utf8(b, u.kana, strlen(u.kana)); i += len; done = true; break;
        }
      }
      if (!done) b.push(v[i++]);
    } }
  a.clear();
  const View v(b);
  for (int i = 0; i < v.n; i++) if (v[i] == u'’' && is_alpha(v[i - 1]) && is_lower(v[i + 1])) b[i] = '\'';
  for (int i = 0; i < v.n;) {  // Mr. -> Mr
    if (!is_word(v[i - 1])) { const int len = v.has(i, "Mrs.") ? 3 : v.has(i, "Mr.") || v.has(i, "Dr.") ? 2 : 0; if (len) { a.append(v.s + i, len); i += len + 1; continue; } }
    a.push(v[i++]);
  }
  const View t(a);
  for (int i = 0; i < t.n && !heap_.failed;) {
    if (!is_alpha(t[i])) { out.push(t[i++]); continue; }
    int j = i; while (is_alpha(t[j])) j++;
    if (t[j] == '\'' && is_lower(t[j + 1])) { j++; while (is_lower(t[j])) j++; }
    mix_word(s, t.s + i, j - i, out);
    i = j;
  }
  return !heap_.failed;
}

bool English::is_english(View v) {
  bool words = false;
  for (int i = 0; i < v.n; i++) {
    const uint32_t c = v.code(i);
    if (is_kana_mark(c) || is_han(c)) return false;
    if (is_alpha(c) && is_alpha(v[i + 1])) words = true;
    if ((c == 'A' || c == 'I') && !is_word(v[i - 1]) && !is_word(v[i + 1])) words = true;
    if (c > 0xffff) i++;
  }
  return words;
}
}  // namespace mame
