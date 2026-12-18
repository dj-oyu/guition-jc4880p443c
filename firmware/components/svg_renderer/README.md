# svg_renderer

The renderer half of [esp32-dual-svg-renderer](https://github.com/dj-oyu/esp32-dual-svg-renderer)
(MIT), copied from commit 255263d: `renderer/`, `protocol/` and `interpreter/svg_anim`. The
sender compiles the SVG; this side only receives the binary scene.

`renderer.c`, `renderer_pie.c`, `renderer.h` and `renderer_pie.h` have since been
made faster here and differ from upstream: strokes by distance, mask brightness
from tables, rounding without library calls, and vector code for a color with a
coverage per pixel. Bring these changes upstream before copying the files again.
