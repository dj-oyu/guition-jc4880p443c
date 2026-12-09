# mu rendering component

The RGB565 primitives, PIE assembly, glyph cache and TrueType rasterizer come
from [esp32s31-rss-signage](https://github.com/dj-oyu/esp32s31-rss-signage) at
revision `1237b62e6a4891df2a96618c0cceb17419d65b52`, under the accompanying MIT license.

This build keeps the caller-owned RGB565 drawing context and single-line text
API. It trims the object tree, panel backend, and layout/widget helpers, and
uses a smaller glyph-cache table for the HUD. The existing video path owns the
JPEG buffer, display scheduling, and DMA resources.

`assets/hud_sans.ttf` is a renamed subset of upstream `fonts/jp_sans.ttf`
(Noto Sans JP Regular). It contains printable ASCII for the HUD, launcher and settings.
`assets/rss_regular.ttf` and `assets/rss_bold.ttf` are renamed subsets
of the reference's Noto Sans JP fonts. They cover basic Latin, Latin-1,
and the punctuation used by the Zero Wire feed. The original font license
is in `assets/OFL.txt`.
