// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "port.h"
#include <stdlib.h>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "esp_timer.h"
#else
#include <chrono>
#endif

namespace mame {
namespace {
constexpr size_t kHeader = 16;  // keeps the size, and keeps the alignment

void *raw_alloc(size_t bytes, Mem kind, bool internal_only) {
#if defined(ESP_PLATFORM)
  const uint32_t in = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, ext = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  const bool fast = kind == Mem::Fast || internal_only;
  void *p = heap_caps_aligned_alloc(16, bytes, fast ? in : ext);
  if (!p && !(internal_only)) p = heap_caps_aligned_alloc(16, bytes, fast ? ext : in);
  if (!p && internal_only) p = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT);
  return p;
#else
  (void)kind; (void)internal_only;
  void *p = nullptr;
  return posix_memalign(&p, 16, bytes) ? nullptr : p;
#endif
}
}  // namespace

void *Heap::get(size_t bytes, Mem kind) {
  if (bytes > SIZE_MAX - kHeader || (limit && now + bytes + kHeader > limit)) { failed = true; return nullptr; }
  char *p = (char *)raw_alloc(bytes + kHeader, kind, prefer_internal);
  if (!p) { failed = true; return nullptr; }
  memset(p, 0, bytes + kHeader);
  *(size_t *)p = bytes + kHeader;
  now += bytes + kHeader;
  if (now > peak) peak = now;
  return p + kHeader;
}

void Heap::put(void *q) {
  if (!q) return;
  char *p = (char *)q - kHeader;
  now -= *(size_t *)p;
#if defined(ESP_PLATFORM)
  heap_caps_free(p);
#else
  ::free(p);
#endif
}

int64_t now_us() {
#if defined(ESP_PLATFORM)
  return esp_timer_get_time();
#else
  using namespace std::chrono;
  return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
#endif
}
}  // namespace mame
