// SPDX-License-Identifier: Apache-2.0
// Ported from src/chibi-tts-looped-cnn.js of mame-tts (Copyright 2026 shunmoridev,
// Apache-2.0). The phonemes and the rules for whispered vowels come from chibi-tts
// (Copyright 2026 Sakasegawa, Apache-2.0).
#include "optimize.h"
#include "reader.h"
#include <algorithm>

namespace mame {
namespace {
// Symbols of the acoustic model.
enum : uint8_t { kBos = 1, kEos = 2, kSpace = 3, kPause = 5, kAsk = 6, kCry = 7 };
constexpr const char *kSymbolNames[] = {"<pad>", "<bos>", "<eos>", "<sp>", "<unk>", "_", "?", "!", "a", "i", "u", "e", "o", "A", "I", "U", "E", "O", "k", "g", "s", "z", "t", "d", "n", "h", "b", "p", "m", "y", "r", "w", "f", "j", "v", "N", "cl", "sh", "ch", "ts",
                                  "ky", "gy", "hy", "by", "py", "my", "ny", "ry", "fy", "ty", "dy", "kw", "gw"};
constexpr bool equal(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
constexpr uint8_t id(const char *s) { for (int i = 0; i < 53; i++) if (equal(kSymbolNames[i], s)) return (uint8_t)i; return 255; }
constexpr uint8_t kA = id("a"), kI = id("i"), kU = id("u"), kE = id("e"), kO = id("o"), kN = id("N"), kS = id("s");
inline bool vowel(uint8_t p) { return p >= kA && p <= kO; }

struct Sound { uint8_t consonant, vowel; };  // consonant 0: none; vowel 0: none

/// One kana.
struct Ones {
  Sound v[92] = {};
  constexpr Ones() {
    const struct { char16_t kana[6]; uint8_t c; } rows[] = {
        {u"アイウエオ", 0}, {u"カキクケコ", id("k")}, {u"ガギグゲゴ", id("g")}, {u"サ_スセソ", id("s")}, {u"ザ_ズゼゾ", id("z")}, {u"タ__テト", id("t")}, {u"ダ__デド", id("d")}, {u"ナニヌネノ", id("n")}, {u"ハヒ_ヘホ", id("h")}, {u"バビブベボ", id("b")},
        {u"パピプペポ", id("p")}, {u"マミムメモ", id("m")}, {u"ヤ_ユ_ヨ", id("y")}, {u"ラリルレロ", id("r")}, {u"ワ____", id("w")}, {u"ヷヸヴヹヺ", id("v")}, {u"ァィゥェォ", 0}, {u"ャ_ュ_ョ", id("y")}, {u"ヮ____", id("w")}, {u"_シ___", id("sh")}, {u"_ジ___", id("j")},
        {u"_ヂ___", id("j")}, {u"_チ___", id("ch")}, {u"__ツ__", id("ts")}, {u"__ヅ__", id("z")}, {u"__フ__", id("f")}, {u"_ヰ_ヱヲ", 0}};
    for (const auto &r : rows) for (int i = 0; i < 5; i++) if (r.kana[i] != u'_') v[r.kana[i] - 0x30a0] = {r.c, (uint8_t)(kA + i)};
    v[u'ン' - 0x30a0] = {kN, 0};
    v[u'ッ' - 0x30a0] = {id("cl"), 0};
  }
};
constexpr Ones kOne;

/// Two kana, like キャ.
bool two(uint8_t first, uint8_t second, Sound &o) {
  static constexpr struct { char16_t first; uint8_t c; char16_t small[6]; uint8_t v[6]; } kTwo[] = {
#define YA {u"ャュョェ"}, {kA, kU, kO, kE}
      {u'キ', id("ky"), YA}, {u'ギ', id("gy"), YA}, {u'シ', id("sh"), YA}, {u'ジ', id("j"), YA}, {u'チ', id("ch"), YA}, {u'ニ', id("ny"), YA}, {u'ヒ', id("hy"), YA}, {u'ビ', id("by"), YA}, {u'ピ', id("py"), YA}, {u'ミ', id("my"), YA}, {u'リ', id("ry"), YA}, {u'ヂ', id("j"), YA},
#undef YA
      {u'フ', id("f"), u"ァィェォ", {kA, kI, kE, kO}}, {u'フ', id("fy"), u"ュャョ", {kU, kA, kO}}, {u'テ', id("t"), u"ィ", {kI}}, {u'デ', id("d"), u"ィ", {kI}}, {u'ト', id("t"), u"ゥ", {kU}}, {u'ド', id("d"), u"ゥ", {kU}},
      {u'テ', id("ty"), u"ュャョ", {kU, kA, kO}}, {u'デ', id("dy"), u"ュャョ", {kU, kA, kO}}, {u'ウ', id("w"), u"ィェォ", {kI, kE, kO}}, {u'ヴ', id("v"), u"ァィェォ", {kA, kI, kE, kO}}, {u'ツ', id("ts"), u"ァィェォ", {kA, kI, kE, kO}},
      {u'ス', id("s"), u"ィ", {kI}}, {u'ズ', id("z"), u"ィ", {kI}}, {u'イ', id("y"), u"ェ", {kE}}, {u'ク', id("kw"), u"ァィェォヮ", {kA, kI, kE, kO, kA}}, {u'グ', id("gw"), u"ァィェォヮ", {kA, kI, kE, kO, kA}}};
  const char16_t a = kana_char(first), b = kana_char(second);
  for (const auto &t : kTwo) if (t.first == a) for (int i = 0; t.small[i]; i++) if (t.small[i] == b) { o = {t.c, t.v[i]}; return true; }
  return false;
}

template <class... T> constexpr uint64_t set_of(T... names) { return ((1ull << id(names)) | ...); }
constexpr uint64_t kVoiceless = set_of("k", "s", "t", "h", "p", "f", "sh", "ch", "ts", "ky", "hy", "py", "fy", "ty", "kw"), kFricative = set_of("s", "sh", "h", "f", "hy", "fy");

bool wide_digit(char16_t c) { return is_digit(c) || (c >= 0xff10 && c <= 0xff19); }
bool stop_mark(char16_t c) { return one_of(c, u"。．！？!?"); }
bool japanese(uint32_t c) { return is_kana_mark(c) || is_han(c); }

/// Whether the letters before `end` are an abbreviation, or a single letter.
bool abbreviation(View v, int end, const char *list) {
  int b = end; while (is_alpha(v[b - 1])) b--;
  const int n = end - b;
  if (!n) return false;
  if (n == 1) return true;
  for (const char *p = list; *p;) {
    const char *e = strchr(p, ' ');
    if (e - p == n) { int i = 0; while (i < n && lower(v[b + i]) == (char16_t)p[i]) i++; if (i == n) return true; }
    p = e + 1;
  }
  return false;
}
}  // namespace

bool Reader::start(const char *utf8, size_t n) {
  text_.clear(); stack_.clear(); at_ = 0; from_ = to_ = 0;
  Str a(heap_), b(heap_);
  if (!from_utf8(utf8, n, a)) return false;
  { // A new line after an English sentence
    const View v(a);
    for (int i = 0; i < v.n;) {
      b.push(v[i]);
      if (v[i++] != '.') continue;
      int k = i - 2; while (one_of(v[k], u"'\"”)")) k--;
      if (!is_lower(v[k]) && !is_digit(v[k])) continue;
      bool title = false;
      for (const char16_t *t : {u"Mr.", u"Mrs.", u"Ms.", u"Dr.", u"St.", u"vs.", u"Prof."}) if (v.ends(i, t)) { int len = 0; while (t[len]) len++; title |= !is_word(v[i - len - 1]); }
      if (title) continue;
      int e = i; while (e < v.n && is_space(v[e])) e++;
      if (e == i) continue;
      int q = e; while (one_of(v[q], u"\"“'(")) q++;
      if (is_upper(v[q])) { b.push(u'\n'); i = e; }
    } }
  { // ... and between English and Japanese
    const View v(b);
    int line = 0;  // where the current sentence starts
    for (int i = 0; i < v.n;) {
      const char16_t c = v[i];
      bool cut = false; int e = i + 1;
      if (c == '.') {
        int k = i - 1; while (one_of(v[k], u"'\"”)")) k--;
        if (is_alpha(v[k]) || is_digit(v[k])) {
          while (one_of(v[e], u"'\"”)")) e++;
          int q = e; while (q < v.n && is_space(v[q])) q++;
          while (one_of(v[q], u"「『（(【〈《\"“")) q++;
          if (japanese(v.code(q))) {
            bool ja = false, words = false;
            for (int j = line; j < i; j++) { const uint32_t x = v.code(j); ja |= japanese(x); words |= is_alpha(v[j]) && j + 1 < i && is_alpha(v[j + 1]); }
            static const char kList[] = "mr mrs ms dr drs prof st vs no nos vol fig figs ver ch sec p pp ed eds etc al cf ca approx inc co corp ltd dept est jr sr gen sen rep rev gov capt col lt sgt ave blvd rd mt ft tel ext jan feb mar apr jun jul aug sep sept oct nov dec ";
            cut = !ja && words && !abbreviation(v.sub(line, i), i - line, kList);
          }
        }
        if (!cut) e = i + 1;
      }
      text_.append(v.s + i, e - i);
      if (cut) text_.push(u'\n');
      if (stop_mark(c) || c == '\n') line = i + 1;
      i = e;
    } }
  return !heap_.failed;
}

/// The comma nearest to the middle, as the position after it. 0 if there is none.
int Reader::middle(const Piece &p) const {
  const View t = View(text_).sub(p.from, p.to);
  int best = 0, gap = 0;
  for (int i = 1; i < t.n; i++) {
    if (!one_of(t[i - 1], u"、,，") || (wide_digit(t[i - 2]) && wide_digit(t[i]))) continue;
    const int g = abs(2 * i - t.n);
    if (!best || g < gap) { best = i; gap = g; }
  }
  return best;
}

bool Reader::replace_words(Str &t) {
  if (words_.empty()) return false;
  Str o(heap_); bool any = false; const View v(t);
  for (int i = 0; i < v.n;) {
    int best = -1; uint32_t len = 1;
    for (size_t k = 0; k < words_.size(); k++) {
      const UserWord &w = words_[k]; const char16_t *p = &word_text_[w.surface];
      if (w.surface_len < len || (int)w.surface_len > v.n - i || memcmp(p, v.s + i, w.surface_len * sizeof *p)) continue;
      if ((is_alpha(p[0]) && is_alpha(v[i - 1])) || (is_alpha(p[w.surface_len - 1]) && is_alpha(v[i + w.surface_len]))) continue;
      best = (int)k; len = w.surface_len;
    }
    if (best >= 0) { o.push((char16_t)(kWord + best)); i += len; any = true; }
    else { o.push(v[i] >= kPoint && v[i] < 0xf900 ? u' ' : v[i]); i++; }
  }
  if (any) t.swap(o);
  return any;
}

bool Reader::read(View t, Str *mark) {
  Str mixed(heap_);
  if (has_english_) { if (!english_.mix(scratch_, t, mixed)) return false; }
  else mixed.append(t.s, t.n);
  if (!yomi_.read(scratch_, mixed, reading_, &words_, &word_kana_)) return false;
  if (mark) Yomi::mark(reading_, *mark);
  return true;
}

bool Reader::next(Sequence &out) {
  const View v(text_);
  while (!heap_.failed) {
    if (stack_.empty()) {
      auto inside = [&](int i) { return i < v.n && v[i] != '\n' && (!stop_mark(v[i]) || (v[i] == u'．' && wide_digit(v[i - 1]) && wide_digit(v[i + 1]))); };
      while (at_ < v.n && !inside(at_)) at_++;
      if (at_ >= v.n) return false;
      Piece p{at_, 0, kPause};
      while (inside(at_)) at_++;
      if (stop_mark(v[at_])) { while (stop_mark(v[at_])) at_++; while (one_of(v[at_], u"」』）)】〉》\"”")) at_++; }
      p.to = at_;
      while (p.from < p.to && is_space(v[p.from])) p.from++;
      while (p.to > p.from && is_space(v[p.to - 1])) p.to--;
      bool any = false, ask = false, cry = false;
      for (int i = p.from; i < p.to; i++) { any = any || is_letter_or_number(v.code(i)); ask |= one_of(v[i], u"?？"); cry |= one_of(v[i], u"!！"); }
      if (!any) continue;
      p.stop = ask ? kAsk : cry ? kCry : kPause;
      stack_.push(p);
      continue;
    }
    const Piece p = stack_.back(); stack_.pop();
    auto split = [&](int cut) { stack_.push({p.from + cut, p.to, p.stop}); stack_.push({p.from, p.from + cut, kPause}); };
    if (p.to - p.from > 300) if (const int cut = middle(p)) { split(cut); continue; }
    Str t(heap_);
    if (!nfkc(v.s + p.from, p.to - p.from, t)) return false;
    from_ = p.from; to_ = p.to;
    is_english_ = has_english_ && !(as_kana_ && has_japanese_) && English::is_english(t);
    if (!is_english_ || !has_japanese_) { if (has_japanese_) replace_words(t); }
    else { Str plain(heap_); plain.append(t.data(), t.size()); if (replace_words(t) && !English::is_english(t)) is_english_ = false; else t.swap(plain); }
    if (is_english_) { if (english_.symbols(scratch_, t, out)) return true; continue; }
    if (!has_japanese_) continue;
    if (!read(t) || !encode(p.stop, true, out)) continue;
    if (out.ids.size() > 220) if (const int cut = middle(p)) { split(cut); continue; }
    return !heap_.failed;
  }
  return false;
}

bool Reader::kana(const char *utf8, size_t n, Str &out) {
  Str a(heap_), t(heap_);
  if (!from_utf8(utf8, n, a) || !nfkc(a.data(), a.size(), t)) return false;
  replace_words(t);
  return has_japanese_ && read(t, &out);
}

/// One phrase to moras. stretch: write おう and えい as long vowels where one word holds them.
void Reader::split_moras(const Phrase &ph, uint32_t, bool stretch) {
  const uint32_t first = (uint32_t)moras_.size();
  auto vowel_of = [](const Mora &m) -> uint8_t { return m.n && vowel(m.p[m.n - 1]) ? m.p[m.n - 1] : 0; };
  auto is_kana = [](char16_t c) { return (c >= 0x3041 && c <= 0x30fa) || c == u'ー'; };
  for (uint32_t i = ph.from; i < ph.to;) {
    const uint8_t k = reading_.kana[i];
    Sound s{0, 0}; int width = 1;
    const Mora *prev = moras_.empty() ? nullptr : &moras_.back();
    Mora m{{0, 0}, 0, 0, 0, false, 0, i, 0};
    if (k == kLong) {
      if (prev) {
        if (prev->n == 1 && prev->p[0] == kN) s = {kN, 0};
        else { s.vowel = kA; for (size_t j = moras_.size(); j--;) if (const uint8_t w = vowel_of(moras_[j])) { s.vowel = w; break; } }
        m.stretched = true;
      }
    } else if (i + 1 < ph.to && two(k, reading_.kana[i + 1], s)) width = 2;
    else {
      s = kOne.v[k];
      if (stretch && prev && s.vowel && !s.consonant) {
        const uint8_t b = vowel_of(*prev);
        if ((b == kO && s.vowel == kU) || (b == kE && s.vowel == kI)) {
          const uint16_t x = prev->letter, y = reading_.source[i]; const char16_t cx = reading_.letters[x].c, cy = reading_.letters[y].c;
          if (x == y || (b == kO && ((is_kana(cx) && is_kana(cy) && cx != u'の') || cy == u'日' || cy == u'除'))) { s.vowel = b; m.stretched = true; }
        }
      }
    }
    i += width;
    if (s.consonant || s.vowel) {
      if (s.consonant) m.p[m.n++] = s.consonant;
      if (s.vowel) m.p[m.n++] = s.vowel;
      m.letter = stretch ? reading_.source[i - 1] : 0; m.end = i;
      moras_.push(m);
    } else if (moras_.size() > first) moras_.back().end = i;
  }
}

/// reading_ -> ids and pitch marks. False if there is nothing to say.
bool Reader::encode(uint8_t stop, bool stretch, Sequence &out) {
  moras_.clear(); accents_.clear(); out.clear(); stop_ = stop;
  for (uint32_t k = 0; k < reading_.phrases.size(); k++) {
    const Phrase &q = reading_.phrases[k];
    if (!accents_.empty()) accents_.back().pause = q.pause;
    const uint32_t from = (uint32_t)moras_.size();
    split_moras(q, k, stretch);
    const uint32_t to = (uint32_t)moras_.size();
    if (from == to) continue;
    int accent = 0;
    if (q.fall > 0) for (uint32_t j = from; j < to; j++) if ((int)(moras_[j].end - q.from) >= q.fall) { accent = (int)(j - from) + 1; break; }
    accents_.push({from, to, accent, false});
  }
  if (heap_.failed || accents_.empty()) return false;
  for (size_t k = 0; k < accents_.size(); k++) {
    const Accent &a = accents_[k]; const int len = (int)(a.to - a.from), n = a.accent;
    auto high = [&](int j) { return n == 1 && len > 1 ? j == 0 : j > 0 && (!n || j < n || n == len); };
    for (int j = 0; j < len; j++) {
      Mora &m = moras_[a.from + j];
      m.mark = j + 1 == len && n == len ? 3 : !high(j) ? 1 : j + 1 < len && !high(j + 1) ? 3 : 2;
      m.stop = j + 1 < len ? (uint8_t)0 : k + 1 == accents_.size() ? stop : (uint8_t)(a.pause ? kPause : kSpace);
    }
  }
  // Whispered vowels: i and u between voiceless consonants.
  const int count = (int)moras_.size();
  auto last = [&](int k) { return moras_[k].stop && moras_[k].stop != kSpace; };
  auto candidate = [&](int k) { const Mora &m = moras_[k]; return m.n > 1 && (m.p[1] == kI || m.p[1] == kU) && (kVoiceless >> m.p[0] & 1); };
  auto can = [&](int k) {
    const Mora &m = moras_[k];
    if (last(k) || k + 1 >= count) return m.p[0] == kS && m.p[1] == kU;
    const Mora &n = moras_[k + 1];
    return m.mark != 3 && n.n > 1 && (kVoiceless >> n.p[0] & 1);
  };
  constexpr uint8_t kWhisper = id("A") - id("a");
  int done = -2;
  for (int k = 0; k < count; k++) {
    if (!candidate(k) || done == k - 1 || !can(k)) continue;
    if (k + 1 < count && !last(k) && (kFricative >> moras_[k + 1].p[0] & 1) && candidate(k + 1) && can(k + 1)) k++;
    done = k;
    moras_[k].p[1] += kWhisper;
  }
  out.add(kBos, 0);
  for (const Mora &m : moras_) {
    for (int i = 0; i < m.n; i++) out.add(m.p[i], m.mark);
    if (m.stop) out.add(m.stop, 0);
  }
  out.add(kEos, 0);
  return !heap_.failed;
}

void Reader::notation(Str &o) const {
  for (size_t k = 0; k < accents_.size(); k++) {
    const Accent &a = accents_[k];
    for (uint32_t j = a.from; j < a.to; j++) {
      const Mora &m = moras_[j];
      if (m.stretched) o.push(u'ー'); else for (uint32_t i = m.from; i < m.end; i++) o.push(kana_char(reading_.kana[i]));
      if ((int)(j - a.from) + 1 == a.accent) o.push(u'\'');
    }
    if (k + 1 < accents_.size()) o.push(a.pause ? u'、' : u'/');
  }
  o.push(stop_ == kAsk ? u'？' : stop_ == kCry ? u'！' : u'。');
}

int Reader::next_kana(View v, int &at, Sequence &out) {
  reading_.clear();
  bool fresh = true, gap = false; uint8_t stop = kPause;
  for (; at < v.n; at++) {
    char16_t c = v[at];
    if (c >= 0x3041 && c <= 0x3096) c += 96;
    if (const uint8_t k = kana_code(c)) {
      if (fresh) { const uint32_t n = (uint32_t)reading_.kana.size(); if (!reading_.phrases.push({n, n, -1, gap})) return -1; }
      fresh = gap = false;
      reading_.kana.push(k); reading_.phrases.back().to++;
    } else if (c == '\'' || c == u'’') { if (!fresh) { Phrase &p = reading_.phrases.back(); if (p.fall < 0) p.fall = (int)(p.to - p.from); } }
    else if (c == '/' || is_space(c)) fresh = true;
    else if (one_of(c, u"_、,")) fresh = gap = true;
    else if (one_of(c, u"。.!?")) {
      if (reading_.phrases.empty()) continue;
      stop = c == '?' ? kAsk : c == '!' ? kCry : kPause; at++;
      break;
    } else return -1;
  }
  if (reading_.phrases.empty()) return 0;
  return encode(stop, false, out) ? 1 : 0;
}

bool Reader::add_word(const char *surface, const char *kana) {
  Str a(heap_), s(heap_), k(heap_);
  if (!from_utf8(surface, strlen(surface), a) || !nfkc(a.data(), a.size(), s)) return false;
  a.clear();
  if (!from_utf8(kana, strlen(kana), a) || !nfkc(a.data(), a.size(), k)) return false;
  UserWord w{(uint32_t)word_text_.size(), (uint32_t)s.size(), (uint32_t)word_kana_.size(), 0, 0};
  uint32_t n = 0;
  for (char16_t c : k) {
    if (c >= 0x3041 && c <= 0x3096) c += 96;
    if (c == '\'') { w.fall = (uint8_t)n; w.has_accent = 1; continue; }
    if (!kana_code(c) || ++n > 60) { word_kana_.resize(w.kana); return false; }
    word_kana_.push(kana_code(c));
  }
  if (s.empty() || !n || words_.size() >= 2000) { word_kana_.resize(w.kana); return false; }
  word_kana_.push(0);
  return word_text_.append(s.data(), s.size()) && words_.push(w);
}
}  // namespace mame
