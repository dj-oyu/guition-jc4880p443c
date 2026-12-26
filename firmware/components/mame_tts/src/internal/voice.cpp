// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "voice.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>

namespace mame {
namespace {
constexpr float kMiddle[kVoices] = {-.24f, .778f, -.12f, -.653f};  // center of each voice, log(Hz / 200)

/// Sum of one packed row into out.
void add_row(const Packed &w, int row, float *out) {
  const float s = half_at(w.scale, row) * 0.5f;
  size_t bit = (size_t)row * w.cols * w.bits;
  const int mask = (1 << w.bits) - 1;
  for (int j = 0; j < w.cols; j++, bit += w.bits) out[j] += (float)(2 * (w.q[bit >> 3] >> (bit & 7) & mask) - mask) * s;
}

float bent(const float *b, float r) { return r < .25f ? b[0] + (b[1] - b[0]) * r * 4 : r > .75f ? b[1] + (b[2] - b[1]) * (r - .75f) * 4 : b[1]; }
float fade(float z) { return z <= 0 ? 0 : z >= 1 ? 1 : .5f - .5f * cosf(3.14159265f * z); }
}  // namespace

bool load_stack(const Tensors &t, const char *prefix, int d, int ex, int blocks, int loops, int bits, CnnSpec &s) {
  if (d < 8 || ex < 1 || d * ex > kMaxInner || d % 8 || blocks < 1 || blocks > 2 || loops < 1 || loops > 8) return false;
  s.d = d; s.hidden = d * ex; s.blocks = blocks; s.loops = loops; s.dilated = true;
  char name[24];
  for (int b = 0; b < blocks; b++) {
    snprintf(name, sizeof name, "%s.dw.%d", prefix, b);
    if (!t.packed(name, d, 7, 4, false, s.dw[b])) return false;
    snprintf(name, sizeof name, "%s.w1.%d", prefix, b);
    if (!t.packed(name, d, s.hidden, bits, true, s.w1[b])) return false;
    snprintf(name, sizeof name, "%s.w2.%d", prefix, b);
    if (!t.packed(name, s.hidden, d, bits, true, s.w2[b])) return false;
  }
  snprintf(name, sizeof name, "%s.g", prefix); s.g = t.half(name, (size_t)blocks * loops * d);
  snprintf(name, sizeof name, "%s.b", prefix); s.b = t.half(name, (size_t)blocks * loops * d);
  return s.g && s.b;
}

bool VoiceModel::load(const void *data, size_t size) {
  Tensors t;
  if (!t.open(data, size)) return false;
  const int d = d_ = t.cfg("d"), ex = t.cfg("ex");
  if (d < 8 || t.cfg("wbits") != 4) return false;
  if (!load_stack(t, "enc", d, ex, t.cfg("eb"), t.cfg("el"), 4, enc_) || !load_stack(t, "dec", d, ex, t.cfg("db"), t.cfg("dl"), 4, dec_)) return false;
  v1_ = t.half("v1", kVoices * d); v2_ = t.half("v2", kVoices * d); pos_ = t.half("pos", 4 * d); durb_ = t.half("durb", 2);
  outb_ = t.half("outb", kParams); mean_ = t.half("mean", kParams); std_ = t.half("std", kParams);
  return t.packed("tok", kSymbols, d, 4, false, tok_) && t.packed("pit", 4, d, 4, false, pit_) && t.packed("dur", d, 2, 4, true, dur_) &&
         t.packed("out", d, kParams, 4, true, out_) && v1_ && v2_ && pos_ && durb_ && outb_ && mean_ && std_;
}

void VoiceModel::release() { encoder_.release(); decoder_.release(); vocoder_.release(); pending_.free(); frames_.free(); tables_.free(); }

bool VoiceModel::prepare(Scratch &s) {
  const int d = d_;
  if (!s.fit(enc_, kChunk) || !s.fit(dec_, kChunk) || !encoder_.init(enc_, kChunk) || !decoder_.init(dec_, kChunk) || !vocoder_.init()) return false;
  if (!pending_.exact((size_t)kChunk * d) || !frames_.exact((size_t)kChunk * d) || !tables_.exact(5 * d + 3 * kParams)) return false;
  float *p = tables_.data() + d;
  for (int i = 0; i < 4 * d; i++) *p++ = half_at(pos_, i);
  for (const uint8_t *q : {outb_, std_, mean_}) for (int i = 0; i < kParams; i++) *p++ = half_at(q, i);
  return true;
}

struct VoiceModel::Run {
  Scratch &s; const Sequence &in; const VoiceOptions &o; SampleSink sink; Timing *time; const Probe *probe;
  int seen = 0;               // symbols whose duration is known
  int queued = 0;             // rows waiting in frames_
  int64_t total = 0;          // frames so far
  int64_t sent = 0, skip = 0;
  float a = 0, b = 0;
  bool all = false;           // total is final
  Vec<float> bends;           // pitch shift of the frames inside the decoder
  size_t bend_at = 0;
};

void VoiceModel::embed(const Sequence &in, int from, int n, int voice, float *out) {
  const int d = d_;
  for (int i = 0; i < n; i++, out += d) {
    for (int j = 0; j < d; j++) out[j] = half_at(v1_, (size_t)voice * d + j);
    add_row(tok_, in.ids[from + i], out);
    add_row(pit_, in.pitch[from + i], out);
    normalize(out, out, d, nullptr, nullptr);
  }
}

bool VoiceModel::emit(Run &r, const float *x, int n) {
  float y[kBlock];
  const float S = (float)(r.total * kHop);
  // sent stays exact in float up to 2^24 samples, 11 minutes in one sentence
  for (int i = 0; i < n; i++, r.sent++) {
    const float t = (float)r.sent;
    float g = r.skip ? fade((t - (float)r.skip) / (2 * kHop)) : fade((t - r.a) / r.a);
    if (r.all) g *= fade((S - r.b - t) / r.b);
    y[i] = x[i] * g;
  }
  const int64_t first = r.skip - (r.sent - n);
  if (first >= n) return true;
  const int from = first > 0 ? (int)first : 0;
  return r.sink(y + from, n - from);
}

/// Rows out of the decoder -> parameters -> vocoder.
bool VoiceModel::decoded(Run &r, float *h, int n) {
  if (!n) return true;
  const int d = d_;
  const float *outb = tables_.data() + 5 * d, *std = outb + kParams, *mean = std + kParams;
  for (int i = 0; i < n; i++) r.s.scale[i] = quantize(h + (size_t)i * d, r.s.q.data() + (size_t)i * d, d);
  // h is no longer needed, and a row of parameters is shorter than a row of h.
  multiply(r.s.q.data(), r.s.scale, n, out_, r.s.tile[0], h, d, false, false);
  bool go = true;
  for (int i = 0; i < n && go; i++) {
    float *v = h + (size_t)i * d;
    for (int j = 0; j < kParams; j++) v[j] = (v[j] + outb[j]) * std[j] + mean[j];
    if (r.probe) r.probe->frame(r.probe->self, v);
    const float mid = kMiddle[r.o.voice];
    if (r.o.shift != 0 || r.o.range != 1 || !r.in.bend.empty()) v[0] = mid + (v[0] - mid) * r.o.range + r.o.shift + (r.in.bend.empty() ? 0 : r.bends[r.bend_at++]);
    const int64_t t0 = r.time ? now_us() : 0;
    vocoder_.push(v, [&](const float *x, int m) { if (go) go = emit(r, x, m); });
    if (r.time) { r.time->vocoder += now_us() - t0; r.time->frames++; }
  }
  if (r.bend_at > 256) { const size_t left = r.bends.size() - r.bend_at; memmove(r.bends.data(), r.bends.data() + r.bend_at, left * sizeof(float)); r.bends.resize(left); r.bend_at = 0; }
  return go;
}

bool VoiceModel::flush_frames(Run &r, bool end) {
  const int64_t t0 = r.time ? now_us() : 0, v0 = r.time ? r.time->vocoder : 0;
  bool go = true;
  if (r.queued) { const int n = decoder_.push(r.s, frames_.data(), r.queued, frames_.data()); r.queued = 0; go = decoded(r, frames_.data(), n); }
  while (end && go) { const int n = decoder_.finish(r.s, frames_.data()); if (!n) break; go = decoded(r, frames_.data(), n); }
  if (r.time) r.time->decoder += now_us() - t0 - (r.time->vocoder - v0);
  return go;
}

/// n rows of the encoder are in pending_: find the durations and lay out the frames.
bool VoiceModel::encoded(Run &r, int n) {
  const int d = d_;
  float u[kChunk][2], T[kChunk];
  for (int i = 0; i < n; i++) r.s.scale[i] = quantize(pending_.data() + (size_t)i * d, r.s.q.data() + (size_t)i * d, d);
  multiply(r.s.q.data(), r.s.scale, n, dur_, r.s.tile[0], u[0], 2, false, false);
  const int first = r.seen;
  for (int i = 0; i < n; i++, r.seen++) {
    const int id = r.in.ids[r.seen];
    const bool on = id == 4 || id >= 8 || id == 1 || id == 2 || u[i][1] + half_at(durb_, 1) > 0;
    const double len = r.in.length.empty() ? 1 : r.in.length[r.seen];
    T[i] = on ? (float)std::max(1.0, floor(expm1(std::min(6.0f, std::max(0.0f, u[i][0] + half_at(durb_, 0)))) * len / r.o.speed + .5)) : 0;
    if (r.probe) r.probe->duration(r.probe->self, (int)T[i]);
    if (!r.seen) { r.a = T[i] * kHop / 4; if (r.o.lead >= 0 && r.o.lead < T[i]) r.skip = ((int64_t)T[i] - r.o.lead) * kHop; }
    r.b = T[i] * kHop / 4; r.total += (int64_t)T[i];
  }
  r.all = r.seen == (int)r.in.ids.size();
  const float *pos = tables_.data() + d;
  float *base = tables_.data();
  for (int i = 0; i < n; i++) {
    const float *e = pending_.data() + (size_t)i * d;
    for (int j = 0; j < d; j++) base[j] = e[j] + half_at(v2_, (size_t)r.o.voice * d + j);
    const int len = (int)T[i];
    const float f2 = log1pf(T[i]) / 4;
    for (int k = 0; k < len; k++) {
      const float p = ((float)k + .5f) / T[i], f0 = p, f1 = 1 - p, f3 = (float)std::min(std::min(k, len - 1 - k), 8) / 8;
      float *x = frames_.data() + (size_t)r.queued * d;
      for (int j = 0; j < d; j++) x[j] = base[j] + f0 * pos[j] + f1 * pos[d + j] + f2 * pos[2 * d + j] + f3 * pos[3 * d + j];
      normalize(x, x, d, nullptr, nullptr);
      if (!r.in.bend.empty() && !r.bends.push(bent(&r.in.bend[(size_t)(first + i) * 3], p))) return false;
      if (++r.queued == kChunk && !flush_frames(r, false)) return false;
    }
  }
  return true;
}

bool VoiceModel::run(Scratch &s, const Sequence &in, const VoiceOptions &o, SampleSink sink, Timing *time, const Probe *probe) {
  Run r{s, in, o, sink, time, probe, 0, 0, 0, 0, 0, 0, 0, false, Vec<float>(pending_.heap())};
  encoder_.reset(); decoder_.reset();
  vocoder_.reset(o.voice == 0 ? 1.2f : 0, o.seed, o.fixed);
  const int N = (int)in.ids.size();
  int64_t t = time ? now_us() : 0;
  auto lap = [&](bool encoder) { if (!time) return; const int64_t u = now_us(); if (encoder) time->encoder += u - t; t = u; };
  for (int fed = 0; fed < N;) {
    const int n = std::min(kChunk, N - fed);
    embed(in, fed, n, o.voice, pending_.data());
    fed += n;
    const int m = encoder_.push(s, pending_.data(), n, pending_.data());
    lap(true);
    if (m && !encoded(r, m)) return false;
    lap(false);
  }
  while (const int m = encoder_.finish(s, pending_.data())) { lap(true); if (!encoded(r, m)) return false; lap(false); }
  if (!flush_frames(r, true)) return false;
  bool go = true;
  const int64_t t0 = time ? now_us() : 0;
  vocoder_.finish([&](const float *x, int m) { if (go) go = emit(r, x, m); });
  if (time) time->vocoder += now_us() - t0;
  return go;
}
}  // namespace mame
