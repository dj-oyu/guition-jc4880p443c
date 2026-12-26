// SPDX-License-Identifier: Apache-2.0
#include "internal/optimize.h"
#include "mame_tts.h"
#include <atomic>
#include <math.h>
#include <new>
#include <stdlib.h>
#include <string.h>
#include "internal/reader.h"

using namespace mame;

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
/// A copy in PSRAM of a model in flash, or null: not in flash, no room, or no PSRAM.
static void *copy_to_psram(const mame_tts_blob_t &b) {
  if (!b.data || esp_ptr_internal(b.data) || !heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) return nullptr;
#if CONFIG_SPIRAM
  if (esp_ptr_external_ram(b.data)) return nullptr;
#endif
  void *p = heap_caps_aligned_alloc(64, b.size + 16, MALLOC_CAP_SPIRAM);
  if (p) memcpy(p, b.data, b.size);
  return p;
}
static void free_copy(void *p) { heap_caps_free(p); }
#else
static void *copy_to_psram(const mame_tts_blob_t &) { return nullptr; }
static void free_copy(void *) {}
#endif

struct mame_tts {
  void *copies[3] = {};
  ~mame_tts() { for (void *p : copies) free_copy(p); }
  Heap heap;
  Scratch scratch{heap};
  VoiceModel voice{heap};
  Reader reader{heap, scratch};
  Sequence sequence{heap};
  Vec<char> text{heap};
  bool has_yomi = false, has_english = false, low_memory = false;
  std::atomic<bool> busy{false}, stop{false};
  mame_tts_stats_t stats{};
};

namespace {
/// Holds the engine for one call.
struct Guard {
  mame_tts *t; bool ok;
  explicit Guard(mame_tts *tts) : t(tts), ok(!tts->busy.exchange(true)) { if (ok) { t->heap.failed = false; } }
  ~Guard() { if (ok) t->busy = false; }
};

struct Speech {
  mame_tts *t; const mame_tts_options_t *o; mame_tts_write_t write; void *user; int64_t start;
  bool go(const float *x, int n) {
    int16_t pcm[kBlock];
    const float volume = o->volume * 32767.0f;
    for (int i = 0; i < n; i++) {
      float y = 0.8f * x[i]; const float a = fabsf(y);
      if (a > 0.8f) y = copysignf(0.8f + 0.19f * tanhf((a - 0.8f) / 0.19f), y);  // upstream's limiter for streams
      y *= volume;
      pcm[i] = (int16_t)(y + (y < 0 ? -0.5f : 0.5f));
    }
    if (t->stop) return false;
    const int64_t now = now_us();
    if (!t->stats.samples) t->stats.first_audio_us = now - start;
    const bool more = write(user, pcm, (size_t)n);
    t->stats.samples += (uint32_t)n;
    t->stats.write_us += now_us() - now;
    return more && !t->stop;
  }
};

bool finite_in(float v, float lo, float hi) { return v >= lo && v <= hi; }
bool valid(const mame_tts_options_t &o) {
  return o.voice >= 0 && o.voice < kVoices && finite_in(o.speed, 0.25f, 4) && finite_in(o.pitch, -24, 24) && finite_in(o.intonation, 0, 4) && finite_in(o.volume, 0, 1);
}
constexpr float kSemitone = 0.05776226504666f;  // ln(2) / 12

mame_tts_err_t say(Speech &s, const Sequence &q, View piece, bool english) {
  mame_tts *t = s.t;
  if (t->stop) return MAME_TTS_CANCELLED;
  if (s.o->on_sentence) {
    t->text.clear();
    if (!to_utf8(piece.s, piece.n, t->text) || !t->text.push(0)) return MAME_TTS_ERR_MEMORY;
    const mame_tts_sentence_t e{t->text.data(), q.ids.data(), q.pitch.data(), q.ids.size(), english};
    s.o->on_sentence(s.o->user, &e);
  }
  if (!t->voice.prepare(t->scratch)) return MAME_TTS_ERR_MEMORY;
  VoiceOptions v;
  v.voice = s.o->voice; v.speed = s.o->speed; v.shift = s.o->pitch * kSemitone; v.range = s.o->intonation;
  v.lead = t->stats.sentences ? -1 : english ? 7 : 5;
  v.seed = s.o->seed + t->stats.sentences * 7919;
  Timing time;
  const int64_t wrote = t->stats.write_us;
  const bool done = t->voice.run(t->scratch, q, v, {[](void *self, const float *x, int n) { return ((Speech *)self)->go(x, n); }, &s}, &time);
  if (t->low_memory) t->voice.release();
  t->stats.sentences++; t->stats.symbols += (uint32_t)q.ids.size();
  t->stats.encoder_us += time.encoder; t->stats.decoder_us += time.decoder; t->stats.vocoder_us += time.vocoder - (t->stats.write_us - wrote);
  if (t->heap.failed) return MAME_TTS_ERR_MEMORY;
  return done ? MAME_TTS_OK : MAME_TTS_CANCELLED;
}

/// Runs body(speech) with the bookkeeping every speak function needs.
template <class F> mame_tts_err_t speak(mame_tts *t, const mame_tts_options_t *options, mame_tts_write_t write, void *user, F &&body) {
  static const mame_tts_options_t kDefault = MAME_TTS_OPTIONS_DEFAULT();
  if (!options) options = &kDefault;
  if (!t || !write || !valid(*options)) return MAME_TTS_ERR_ARG;
  Guard guard(t);
  if (!guard.ok) return MAME_TTS_ERR_BUSY;
  t->stop = false;
  t->stats = {};
  t->heap.peak = t->heap.now;
  Speech s{t, options, write, user, now_us()};
  mame_tts_err_t e = body(s);
  if (t->heap.failed) e = MAME_TTS_ERR_MEMORY;
  else if (e == MAME_TTS_OK && !t->stats.sentences) e = MAME_TTS_ERR_EMPTY;
  t->stats.total_us = now_us() - s.start;
  t->stats.memory_now = t->heap.now; t->stats.memory_peak = t->heap.peak;
  return e;
}

int give(mame_tts *t, const Str &s, char *out, size_t size) {
  Vec<char> u(t->heap);
  if (!to_utf8(s.data(), s.size(), u) || t->heap.failed) return MAME_TTS_ERR_MEMORY;
  if (size && out) {
    size_t n = u.size() < size - 1 ? u.size() : size - 1;
    while (n && n < u.size() && ((uint8_t)u[n] & 0xc0) == 0x80) n--;  // whole characters only
    if (n) memcpy(out, u.data(), n);
    out[n] = 0;
  }
  return (int)u.size();
}
}  // namespace

extern "C" {

mame_tts_err_t mame_tts_create(const mame_tts_config_t *config, mame_tts_t **out) {
  if (!out) return MAME_TTS_ERR_ARG;
  *out = nullptr;
  if (!config || !config->voice.data) return MAME_TTS_ERR_ARG;
  mame_tts_config_t copy = *config; const mame_tts_config_t *c = &copy;
  mame_tts *t = new (std::nothrow) mame_tts;
  if (!t) return MAME_TTS_ERR_MEMORY;
  t->heap.prefer_internal = c->internal_ram_only;
  t->heap.limit = c->memory_limit;
  t->low_memory = c->low_memory;
  if (!c->models_in_flash && !c->internal_ram_only) {
    mame_tts_blob_t *b[] = {&copy.voice, &copy.yomi, &copy.english};
    for (int i = 0; i < 3; i++) if ((t->copies[i] = copy_to_psram(*b[i]))) b[i]->data = t->copies[i];
  }
  bool ok = t->voice.load(c->voice.data, c->voice.size);
  if (ok && c->yomi.data) ok = t->has_yomi = t->reader.load_japanese(c->yomi.data, c->yomi.size);
  if (ok && c->english.data) ok = t->has_english = t->reader.load_english(c->english.data, c->english.size);
  if (ok) ok = t->voice.prepare(t->scratch);
  if (ok && t->low_memory) t->voice.release();
  if (!ok) {
    const bool memory = t->heap.failed;
    delete t;
    return memory ? MAME_TTS_ERR_MEMORY : MAME_TTS_ERR_MODEL;
  }
  *out = t;
  return MAME_TTS_OK;
}

void mame_tts_destroy(mame_tts_t *t) { delete t; }

mame_tts_err_t mame_tts_speak(mame_tts_t *t, const char *text, const mame_tts_options_t *options, mame_tts_write_t write, void *user) {
  if (!text || !t || !(t->has_yomi || t->has_english)) return MAME_TTS_ERR_ARG;
  return speak(t, options, write, user, [&](Speech &s) {
    int64_t t0 = now_us();
    t->reader.set_english_as_kana(s.o->english_as_kana);
    if (!t->reader.start(text, strlen(text))) return t->heap.failed ? MAME_TTS_ERR_MEMORY : MAME_TTS_ERR_TEXT;
    while (!t->stop && t->reader.next(t->sequence)) {
      t->stats.text_us += now_us() - t0;
      const mame_tts_err_t e = say(s, t->sequence, t->reader.piece(), t->reader.english());
      if (e) return e;
      t0 = now_us();
    }
    return t->stop ? MAME_TTS_CANCELLED : MAME_TTS_OK;
  });
}

mame_tts_err_t mame_tts_speak_kana(mame_tts_t *t, const char *kana, const mame_tts_options_t *options, mame_tts_write_t write, void *user) {
  if (!kana) return MAME_TTS_ERR_ARG;
  return speak(t, options, write, user, [&](Speech &s) {
    Str a(t->heap), k(t->heap);
    if (!from_utf8(kana, strlen(kana), a) || !nfkc(a.data(), a.size(), k)) return MAME_TTS_ERR_TEXT;
    // Look at all of it first: say everything or nothing.
    for (int at = 0, r = 1; r;) { r = t->reader.next_kana(k, at, t->sequence); if (r < 0) return MAME_TTS_ERR_TEXT; }
    for (int at = 0; !t->stop;) {
      const int from = at;
      if (!t->reader.next_kana(k, at, t->sequence)) break;
      const mame_tts_err_t e = say(s, t->sequence, View(k).sub(from, at), false);
      if (e) return e;
    }
    return t->stop ? MAME_TTS_CANCELLED : MAME_TTS_OK;
  });
}

mame_tts_err_t mame_tts_speak_symbols(mame_tts_t *t, const uint8_t *ids, const uint8_t *pitch, const float *length, const float *bend, size_t count,
                                      const mame_tts_options_t *options, mame_tts_write_t write, void *user) {
  if (!ids || !pitch || !count || count > 4096) return MAME_TTS_ERR_ARG;
  for (size_t i = 0; i < count; i++) if (ids[i] >= kSymbols || pitch[i] > 3 || (length && !finite_in(length[i], 0, 100))) return MAME_TTS_ERR_ARG;
  for (size_t i = 0; bend && i < 3 * count; i++) if (!finite_in(bend[i], -48, 48)) return MAME_TTS_ERR_ARG;
  return speak(t, options, write, user, [&](Speech &s) {
    Sequence q(t->heap);
    q.ids.append(ids, count); q.pitch.append(pitch, count);
    if (length) q.length.append(length, count);
    if (bend) { q.bend.append(bend, 3 * count); for (float &b : q.bend) b *= kSemitone; }
    return t->heap.failed ? MAME_TTS_ERR_MEMORY : say(s, q, View(), false);
  });
}

void mame_tts_stop(mame_tts_t *t) { if (t) t->stop = true; }

int mame_tts_reading(mame_tts_t *t, const char *text, char *out, size_t size) {
  if (!t || !text || !t->has_yomi) return MAME_TTS_ERR_ARG;
  Guard guard(t);
  if (!guard.ok) return MAME_TTS_ERR_BUSY;
  Str o(t->heap);
  t->reader.set_english_as_kana(true);
  if (!t->reader.start(text, strlen(text))) return t->heap.failed ? MAME_TTS_ERR_MEMORY : MAME_TTS_ERR_TEXT;
  while (t->reader.next(t->sequence)) t->reader.notation(o);
  return t->heap.failed ? (int)MAME_TTS_ERR_MEMORY : give(t, o, out, size);
}

int mame_tts_kana(mame_tts_t *t, const char *text, char *out, size_t size) {
  if (!t || !text || !t->has_yomi) return MAME_TTS_ERR_ARG;
  Guard guard(t);
  if (!guard.ok) return MAME_TTS_ERR_BUSY;
  Str o(t->heap);
  if (!t->reader.kana(text, strlen(text), o)) return t->heap.failed ? MAME_TTS_ERR_MEMORY : MAME_TTS_ERR_TEXT;
  return give(t, o, out, size);
}

mame_tts_err_t mame_tts_add_word(mame_tts_t *t, const char *word, const char *kana) {
  if (!t || !word || !kana) return MAME_TTS_ERR_ARG;
  Guard guard(t);
  if (!guard.ok) return MAME_TTS_ERR_BUSY;
  if (t->reader.add_word(word, kana)) return MAME_TTS_OK;
  return t->heap.failed ? MAME_TTS_ERR_MEMORY : MAME_TTS_ERR_TEXT;
}

void mame_tts_clear_words(mame_tts_t *t) { if (!t) return; Guard guard(t); if (guard.ok) t->reader.clear_words(); }

void mame_tts_get_stats(const mame_tts_t *t, mame_tts_stats_t *out) { if (out) *out = t ? t->stats : mame_tts_stats_t{}; }

const char *mame_tts_error_name(mame_tts_err_t e) {
  switch (e) {
    case MAME_TTS_OK: return "ok"; case MAME_TTS_ERR_ARG: return "bad argument"; case MAME_TTS_ERR_MEMORY: return "out of memory"; case MAME_TTS_ERR_MODEL: return "bad model";
    case MAME_TTS_ERR_TEXT: return "bad text"; case MAME_TTS_ERR_EMPTY: return "nothing to read"; case MAME_TTS_ERR_BUSY: return "busy"; case MAME_TTS_CANCELLED: return "cancelled";
  }
  return "unknown";
}
const char *mame_tts_voice_name(int v) { static const char *const k[] = {"yamato", "mio", "heart", "michael"}; return v >= 0 && v < kVoices ? k[v] : nullptr; }
const char *mame_tts_kernel_name(void) { return kernel_name(); }
}
