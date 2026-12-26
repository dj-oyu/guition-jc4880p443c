// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Kyosuke Inoue
//
// mame-tts-esp32: Japanese and English text to speech for ESP32-S3 and ESP32-P4.
// An unofficial C++ port of mame-tts (https://github.com/shunmoridev/mame-tts).
//
// Mono, 24000 samples per second, signed 16 bit.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAME_TTS_VERSION "1.0.0"
#define MAME_TTS_SAMPLE_RATE 24000

typedef struct mame_tts mame_tts_t;

typedef enum {
  MAME_TTS_OK = 0,
  MAME_TTS_ERR_ARG = -1,      // an argument or option is out of range
  MAME_TTS_ERR_MEMORY = -2,   // not enough RAM
  MAME_TTS_ERR_MODEL = -3,    // a model file is damaged or of another version
  MAME_TTS_ERR_TEXT = -4,     // not in the kana notation
  MAME_TTS_ERR_EMPTY = -5,    // nothing in the text can be read
  MAME_TTS_ERR_BUSY = -6,     // this engine is already speaking
  MAME_TTS_CANCELLED = -7,    // mame_tts_stop(), or the write function asked to stop
} mame_tts_err_t;

typedef enum {
  MAME_TTS_YAMATO = 0,   // Japanese, male
  MAME_TTS_MIO = 1,      // Japanese, female
  MAME_TTS_HEART = 2,    // English, female
  MAME_TTS_MICHAEL = 3,  // English, male
} mame_tts_voice_t;      // every voice reads both languages

/// A model file in memory. It must stay there while the engine exists.
typedef struct { const void *data; size_t size; } mame_tts_blob_t;

typedef struct {
  mame_tts_blob_t voice;    // chibi-tts-looped-cnn.bin, required
  mame_tts_blob_t yomi;     // mame-yomi.bin: Japanese text. Not needed for kana
  mame_tts_blob_t english;  // english.bin: English text. Without it, letters are spelled out
  bool internal_ram_only;   // do not use PSRAM even if there is some
  bool models_in_flash;     // do not copy the models to PSRAM. The copy is faster to read
  bool low_memory;          // free the voice's buffers while text is read: about 60 KB less at most
  size_t memory_limit;      // bytes this engine may allocate, 0 for no limit
} mame_tts_config_t;

/// The models linked into the firmware. Only the ones you call are linked.
mame_tts_blob_t mame_tts_model_voice(void);
mame_tts_blob_t mame_tts_model_yomi(void);
mame_tts_blob_t mame_tts_model_english(void);
/// All three built-in models.
#define MAME_TTS_CONFIG_DEFAULT() { mame_tts_model_voice(), mame_tts_model_yomi(), mame_tts_model_english(), false, false, false, 0 }

/// One sentence, just before it is spoken. The pointers are valid during the call only.
typedef struct {
  const char *text;       // this part of the text; empty for symbols
  const uint8_t *ids;     // symbols of the acoustic model
  const uint8_t *pitch;   // 0 none, 1 low, 2 high, 3 falling
  size_t count;
  bool english;
} mame_tts_sentence_t;

typedef struct {
  int voice;               // mame_tts_voice_t
  float speed;             // 0.25 to 4
  float pitch;             // semitones, -24 to 24
  float intonation;        // 0 is flat, 1 is normal, up to 4
  float volume;            // 0 to 1
  bool english_as_kana;    // read English sentences with Japanese sounds
  uint32_t seed;           // of the noise in the voice; the same seed gives the same samples
  void (*on_sentence)(void *user, const mame_tts_sentence_t *sentence);  // may be null
  void *user;              // for on_sentence
} mame_tts_options_t;

#define MAME_TTS_OPTIONS_DEFAULT() { MAME_TTS_YAMATO, 1.0f, 0.0f, 1.0f, 1.0f, false, 1, NULL, NULL }

/// Takes samples as they are made, 1 to 128 at a time. Return false to stop.
typedef bool (*mame_tts_write_t)(void *user, const int16_t *pcm, size_t samples);

typedef struct {
  uint32_t samples, sentences, symbols;
  int64_t first_audio_us;                            // from the call to the first write
  int64_t total_us;                                  // whole call, including the write function
  int64_t text_us, encoder_us, decoder_us, vocoder_us, write_us;
  size_t memory_now, memory_peak;                    // bytes allocated by this engine, without copies of models
} mame_tts_stats_t;

/// Creates an engine. On error *out is null.
mame_tts_err_t mame_tts_create(const mame_tts_config_t *config, mame_tts_t **out);
void mame_tts_destroy(mame_tts_t *tts);

/// Speaks UTF-8 text, sentence by sentence. Broken bytes are skipped.
/// options may be null. Returns when the last sample is written.
mame_tts_err_t mame_tts_speak(mame_tts_t *tts, const char *text, const mame_tts_options_t *options, mame_tts_write_t write, void *user);

/// Speaks kana with accents, for example "ハシ'ノ/ハシデ、ハ'シヲ/ヒロッタ。"
///   '  the pitch falls after this kana     /  or a space: next accent phrase
///   、 a pause (also , and _)              。 ？ ！  end of a sentence
/// Write long vowels with ー and particles as they sound (ワ, エ, オ). Hiragana works too.
mame_tts_err_t mame_tts_speak_kana(mame_tts_t *tts, const char *kana, const mame_tts_options_t *options, mame_tts_write_t write, void *user);

/// Speaks symbols of the acoustic model, as given to on_sentence. length (a factor
/// for each symbol) and bend (three pitch shifts in semitones for each symbol: start,
/// middle, end) may be null.
mame_tts_err_t mame_tts_speak_symbols(mame_tts_t *tts, const uint8_t *ids, const uint8_t *pitch, const float *length, const float *bend, size_t count,
                                      const mame_tts_options_t *options, mame_tts_write_t write, void *user);

/// Stops the current call soon. May be called from another task or from the write function.
void mame_tts_stop(mame_tts_t *tts);

/// Text to the notation of mame_tts_speak_kana(). Like snprintf: returns the length
/// without the final zero even if it did not fit, or a negative mame_tts_err_t.
int mame_tts_reading(mame_tts_t *tts, const char *text, char *out, size_t size);
/// The same as kana() of mame-tts, for comparison with it.
int mame_tts_kana(mame_tts_t *tts, const char *text, char *out, size_t size);

/// Sets the reading of a word, for example ("豆音声", "マメオ'ンセー"). Without ' the
/// model chooses the accent. A later word with the same spelling replaces it.
mame_tts_err_t mame_tts_add_word(mame_tts_t *tts, const char *word, const char *kana);
void mame_tts_clear_words(mame_tts_t *tts);

/// Numbers of the last call to a speak function.
void mame_tts_get_stats(const mame_tts_t *tts, mame_tts_stats_t *out);

const char *mame_tts_error_name(mame_tts_err_t err);
const char *mame_tts_voice_name(int voice);  // null if there is none
const char *mame_tts_kernel_name(void);      // which matrix kernel is in use

#ifdef __cplusplus
}
#endif
