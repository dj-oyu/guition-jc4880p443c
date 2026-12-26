# GUITION JC4880P443C_I_W: a drawing display for StackChan

Firmware that makes the GUITION JC4880P443C_I_W touchscreen board a second
display and speaker for StackChan. StackChan compiles an SVG and moves its parts. The
board's ESP32-P4 receives the binary scene over a wire, renders it at 800 × 480,
and reports touches back. Songs come over the same wire.

The ESP32-C6 on the board is not used, so there is no Wi-Fi. The camera viewer,
tailnet, RSS reader, and Agent that needed it were removed. They remain in the
Git history, up to commit `08b81ea`.

## Wiring

The scene arrives over a UART on JP1 (2 Mbit/s, 3.3 V):

| JP1 | Direction | StackChan PORT.C | ESP-Mosaico H1 |
| --- | --- | --- | --- |
| 12 (GPIO30) | P4 receives | yellow (G17) | 2 (GPIO46) |
| 14 (GPIO29) | P4 sends | white (G18) | 4 (GPIO47) |
| 16 | ground | black | 20 |

Leave the 5 V and 3.3 V pins unconnected; each board keeps its own supply.
[Board I/O](docs/guition-board-io.md) lists the other pins.

Without the wires, a PC can relay the packets over the P4's USB serial port with
StackChan's `firmware/agent/svg_bridge.py <StackChan port> --to <P4 port>`.

## On the screen

- **Drawing** opens at startup and shows what StackChan sends. A tap reports the
  parts of the drawing under the finger. A sideways swipe asks for the next or
  previous page. StackChan can ask for the picture on the screen and gets a JPEG.
- **Signage** plays the pictures in the `storage` partition after two minutes
  without a new scene or a touch. Either one ends it. A clip or live video covers it, and it goes on
  when that ends. If StackChan has drawn nothing, it also begins when that ends, without the two minutes.
- **Demo** repeats the clip in the `demo` partition instead, if `storage` holds no pictures.
- **Settings** opens from the button at the bottom right. It sets the brightness
  and turns the picture upside down, for a board mounted that way. **Sound** has the volume and mute,
  and **Sleep now** under **Power** turns the display off. With an active USB
  connection only the backlight goes off. Otherwise the P4 enters light sleep,
  then deep sleep after the set time. Touch the screen to wake it. A new scene
  from StackChan does not wake it. Closing Settings returns to Drawing.

The packets are described at the top of
[`p4_drawing.c`](firmware/main/p4_drawing.c).

## Music

The P4 plays a song on a speaker at CN1, through the board's ES8311 codec and amplifier.
The song is Opus, 48 kHz mono, and is kept whole in PSRAM (4 MB, over 5 minutes at 100 kbit/s).
Sound starts after the first 16 KB, so it does not wait for the rest. Drawing goes on meanwhile.
Sleep ends the song. The sender and **Sound** in Settings set the same
volume (0 to 100, 60 at first). Only what is set on the screen is kept for the next start. Only the
screen mutes and unmutes; a muted song plays on in silence.

[`tools/send_music.py`](tools/send_music.py) sends a song from a PC over the P4's USB serial
port, for tests:

```powershell
python tools/send_music.py COM5 song.ogg --volume 40
```

## Speech

The P4 speaks Japanese and English text by itself, with [mame-tts-esp32](https://github.com/kyoro/mame-tts-esp32).
StackChan sends only the text (up to 2000 bytes), the voice (two male, two female), the pitch and the speed.
Up to 8 texts wait for the one being computed. A song goes on quietly under the speech, and both have the same volume.
Sound starts about 0.1 s after a text arrives. A second of it takes 0.31 s of computing on one core, or up to 0.4 s while the
signage is drawn, which then loses about a tenth of its pictures per second. Its working memory is in PSRAM.
Once half a second of sound is ready, pictures are drawn first, so that a page turned as a sentence begins does not wait
for all of it.
Readings can be wrong, above all of names.

```powershell
python tools/send_speech.py COM5 "こんにちは。" --voice mio --volume 40
```

## Video

The P4 plays a silent H.264 clip in the middle of the screen, enlarged by a whole number. The clip
is constrained baseline, up to 800x480, and is kept whole in PSRAM (4 MB), so it can repeat without
being sent again. It covers the drawing until it ends, a touch, or sleep. The P4 decodes in software:
a clip that is too fast for it plays slower, and the log says how long each picture took.

[`tools/send_video.py`](tools/send_video.py) converts a video with ffmpeg and sends it, for tests.
`test` is a moving test picture:

```powershell
python tools/send_video.py COM5 test --size 240x240 --fps 16 --times 3
```

Live video is shown as it comes: a keyframe every second or two, each picture behind the 8-byte header
of Muse's `VIDEO.md`. The packets are described in
[`p4_drawing.c`](firmware/main/p4_drawing.c). `--live` sends a video that way. When the stream ends,
or nothing comes for 2 seconds, the signage or the drawing comes back.

The demo, for a board without signage pictures, is a file from `--save`, up to 3 MB, written to its own partition:

```powershell
python tools/send_video.py - film.mp4 --size 400x240 --fps 24 --save demo.clip
python -m esptool --chip esp32p4 -p COM5 write-flash 0x420000 demo.clip
```

## Build

`firmware/` is an ordinary ESP-IDF 5.5.4 project for the ESP32-P4 rev 3.x. The first build
downloads two components from Espressif: `esp_audio_codec` for its Opus decoder and `esp_h264` for its H.264 decoder. With ESP-IDF activated:

```text
cd firmware
idf.py build
idf.py -p PORT flash monitor
```

`tools/idf.ps1` does the same on Windows with an ESP-IDF checkout in `work/idf554`
and its tools in `work/idf-tools`. Without arguments it builds:

```powershell
./tools/idf.ps1
./tools/idf.ps1 --port COM5 flash monitor
```

Flashing writes the bootloader, partition table, and app. The signage pictures in
the `storage` partition and the demo stay.

The NVS partition now holds only what Settings saves. Firmware
up to `08b81ea` also left its camera URL, model API key, and relay token there, and
Agent files at 0xd20000. Erase both areas once when you replace that firmware. The
settings return to their defaults:

```text
python -m esptool --chip esp32p4 -p PORT erase_region 0xb000 0x6000
python -m esptool --chip esp32p4 -p PORT erase_region 0xd20000 0x200000
```

`./tools/idf.ps1 -SignageBench build` makes an image in `firmware/build-signage-bench`
that plays each signage page for a few seconds, logs its speed, and checks the
vector code against the C code. Its log also has the free internal RAM (`MEM`), the
stack and processor share of each task (`TASK`), and where each core was 4000 times
a second (`PROF`); `python tools/profile.py LOG ELF` turns the last into a list of
functions for each page. `./tools/idf.ps1 -Emulator build` makes the same image for
Espressif's esp-emu in `firmware/build-emulator`, with the blur in C because esp-emu
1.6.0 lacks two of its instructions; the checksums of its pages match the board's.

## Source

| Path | Contents |
| --- | --- |
| `firmware/main/p4_drawing.c` | Packets from StackChan, touches, page turns, screenshots |
| `firmware/main/p4_svg_draw.c` | Rendering the changed areas with both cores |
| `firmware/main/p4_music.c` | Songs from StackChan: buffer, Opus decoder, codec, amplifier |
| `firmware/main/p4_speech.c` | Text from StackChan to sound |
| `firmware/main/p4_video.c`, `p4_video_rgb.c` | Clips, live video, demo: buffer, H.264 decoder, colors |
| `firmware/main/p4_signage.c` | Pictures shown while StackChan is quiet |
| `firmware/main/p4_report.c`, `p4_profile.c` | Free memory in the log; tasks and a sampling profiler in the bench image |
| `firmware/main/p4_ui.c`, `p4_settings.c`, `p4_standby.c` | Touch loop, settings, sleep |
| `firmware/main/p4_panel.c`, `p4_touch.c`, `p4_touch_lp*.c` | ST7701 panel, GT911 touch, touch in deep sleep |
| `firmware/components/svg_renderer` | Renderer from [esp32-dual-svg-renderer](https://github.com/dj-oyu/esp32-dual-svg-renderer) |
| `firmware/components/mame_tts` | Text to speech from mame-tts-esp32, see its [`UPSTREAM.md`](firmware/components/mame_tts/UPSTREAM.md) |
| `firmware/components/mu_render` | Text and shapes for Settings and buttons |
| [`signage/`](signage/README.md) | The signage pictures and the tools that draw and pack them |

## License

This project's code and documentation are licensed under the [MIT License](LICENSE).
Third-party material retains its original license. This includes the
[MIT-licensed mu renderer](firmware/components/mu_render/LICENSE), the
[MIT-licensed SVG renderer](firmware/components/svg_renderer/LICENSE), and the
[bundled font under the SIL Open Font License 1.1](firmware/components/mu_render/assets/OFL.txt).
The [speech library and its voices](firmware/components/mame_tts/UPSTREAM.md) are under the Apache License 2.0; pass its
`LICENSE`, `NOTICE` and `LICENSES/` on with a firmware image. The panel's register sequence comes from GUITION's CC0-1.0 sample. The downloaded `esp_audio_codec`
is a binary library under Espressif's own license, for Espressif chips only.
