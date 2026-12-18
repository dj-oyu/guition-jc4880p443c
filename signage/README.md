# Signage pictures

The pictures the board plays when nobody touches it and nothing new arrives for
two minutes. There are 15 pieces with 63 pages, all animated SVG or short documents.

| Path | Contents |
| --- | --- |
| `pieces/<name>/` | `piece.json` (title, tool, input) and its SVG files. `"@p1.svg"` in the JSON means the file next to it |
| `gen/` | Scripts that wrote the SVG of five pieces. Run them in `signage/` |
| `tool/draw.mjs` | Draws a piece with the firmware's renderer and writes `out/<name>/p1.png` and so on |
| `tool/pack.mjs` | Packs the pieces into the form the board reads |
| `tool/src/`, `tool/build.sh` | Source of `bin/render.wasm`. The scene code is StackChan's; the renderer is `firmware/components/svg_renderer` |

Node.js is enough to draw and pack. Rebuilding `bin/render.wasm` needs zig 0.17.

```text
cd signage
node --no-warnings tool/draw.mjs pieces/lighthouse
node --no-warnings tool/pack.mjs out/storage.bin
```

`pack.mjs` takes piece names after the file name; without them it packs everything in
the order of the names. Write the result to the `storage` partition. This replaces the
pictures on the board and touches nothing else:

```text
python -m esptool --chip esp32p4 -p PORT write-flash 0x720000 out/storage.bin
```

The file carries the renderer's protocol version and structure sizes. The firmware
skips pictures that do not match, so rebuild `bin/render.wasm` and pack again after
the renderer changes.

`bin/jp_sans.ttf` is under the [SIL Open Font License 1.1](bin/OFL.txt).
