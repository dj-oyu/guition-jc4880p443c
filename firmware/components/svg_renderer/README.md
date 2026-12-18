# svg_renderer

The renderer half of [esp32-dual-svg-renderer](https://github.com/dj-oyu/esp32-dual-svg-renderer)
(MIT), copied from commit 255263d: `renderer/`, `protocol/` and `interpreter/svg_anim`. The
sender compiles the SVG; this side only receives the binary scene.

`renderer.c`, `renderer_pie.c`, `renderer.h` and `renderer_pie.h` have since been
made faster here and differ from upstream: strokes by distance, mask brightness
from tables, rounding without library calls, and vector code for a color with a
coverage per pixel. Upstream has these since pull request 84, in a version that
takes 40 KB less memory and has not run on this board.

The crash fixes of upstream pull request 85 (a path cut by a filter or a mask in a
damaged scene) and of 86 (a view box that changes between filters) are in here too.
