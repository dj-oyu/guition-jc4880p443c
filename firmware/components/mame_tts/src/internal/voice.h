// SPDX-License-Identifier: Apache-2.0
// Acoustic model (chibi-tts-looped-cnn): phoneme ids and pitch marks to 24 kHz samples.
#pragma once
#include "cnn.h"
#include "tensors.h"
#include "vocoder.h"

namespace mame {

/// Input of the acoustic model, one entry per symbol.
struct Sequence {
  explicit Sequence(Heap &h) : ids(h), pitch(h), length(h), bend(h) {}
  void clear() { ids.clear(); pitch.clear(); length.clear(); bend.clear(); }
  void add(int id, int mark) { ids.push((uint8_t)id); pitch.push((uint8_t)mark); }
  Vec<uint8_t> ids, pitch;
  Vec<float> length;  // empty, or a factor per symbol
  Vec<float> bend;    // empty, or three pitch shifts (log) per symbol: start, middle, end
};

struct VoiceOptions {
  int voice = 0;
  float speed = 1, shift = 0, range = 1;  // shift in log Hz
  int lead = -1;                          // frames of leading silence to keep, -1 for all
  uint32_t seed = 1;
  FixedNoise fixed;
};

struct Timing { int64_t encoder = 0, decoder = 0, vocoder = 0; uint32_t frames = 0; };

/// Receives samples; false stops the synthesis.
struct SampleSink {
  bool (*call)(void *self, const float *x, int n);
  void *self;
  bool operator()(const float *x, int n) const { return call(self, x, n); }
};
/// For tests: the raw 135 values of each frame, before pitch changes, and the durations.
struct Probe {
  void (*frame)(void *self, const float *v);
  void (*duration)(void *self, int frames);
  void *self;
};

constexpr int kSymbols = 93, kVoices = 4;

class VoiceModel {
 public:
  explicit VoiceModel(Heap &h) : encoder_(h), decoder_(h), vocoder_(h), pending_(h, Mem::Fast), frames_(h, Mem::Fast), tables_(h, Mem::Fast) {}
  bool load(const void *data, size_t size);
  bool prepare(Scratch &s);  // allocates; nothing to do if that is done
  void release();
  /// False if the sink stopped it.
  bool run(Scratch &s, const Sequence &in, const VoiceOptions &o, SampleSink sink, Timing *timing = nullptr, const Probe *probe = nullptr);

 private:
  struct Run;
  void embed(const Sequence &in, int from, int n, int voice, float *out);
  bool encoded(Run &r, int n);
  bool flush_frames(Run &r, bool end);
  bool decoded(Run &r, float *h, int n);
  bool emit(Run &r, const float *x, int n);
  static constexpr int kChunk = 16;
  int d_ = 0;
  CnnSpec enc_, dec_;
  Packed tok_, pit_, dur_, out_;
  const uint8_t *v1_ = nullptr, *v2_ = nullptr, *pos_ = nullptr, *durb_ = nullptr, *outb_ = nullptr, *mean_ = nullptr, *std_ = nullptr;
  CnnStream encoder_, decoder_;
  Vocoder vocoder_;
  Vec<float> pending_, frames_, tables_;
};

bool load_stack(const Tensors &t, const char *prefix, int d, int ex, int blocks, int loops, int bits, CnnSpec &s);
}  // namespace mame
