# mame-tts-esp32

Japanese and English text to speech from [mame-tts-esp32](https://github.com/kyoro/mame-tts-esp32)
1.0.0, revision `08dce03`, under the Apache License 2.0 (`LICENSE`). It is an unofficial port of
[mame-tts](https://github.com/shunmoridev/mame-tts). A firmware image that holds it must be passed on
with `LICENSE`, `NOTICE` and `LICENSES/`. `docs/DATA.md` says what the voices were trained on.

Left out: the background player, the Arduino headers, examples, tests and tools.

Changed here, for a board with little internal RAM left (look for "Guition"):

- `src/internal/port.cpp`: the working memory (about 270 KB) is in PSRAM. Upstream takes internal RAM
  first, down to the last of it and then RTC RAM, where the vector instructions fault.
- `src/internal/port.h`, `simd_esp32p4.S`: the inner loops (7 KB) are not kept in internal RAM.

Neither costs measurable speed here, with a 512 KB L2 cache: 0.31 s of computing for a second of sound,
up to 0.4 s while the signage is drawn. 14 KB of internal RAM for the vocoder changed nothing.
