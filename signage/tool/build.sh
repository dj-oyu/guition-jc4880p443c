#!/bin/bash
# Makes bin/render.wasm (zig 0.17). Needed only after a change in tool/src or in firmware/components/svg_renderer.
set -e; cd "$(dirname "$0")/src"; R=../../../firmware/components/svg_renderer; o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
I="-Iinterpreter -Ijscan -I$R/include -I. -DSVG_ANIM_MAX_NODES=64u -DSVG_ANIM_MAX_TRACKS=96u -DSVG_RENDER_MAX_PATH_NODES=64u"
pids=()
for c in interpreter/interpreter interpreter/svg_ttf_provider jscan/jscan jscan/jscan_cls $R/svg_anim $R/ir_framing $R/renderer $R/renderer_pie $R/renderer_fx; do
  zig cc -target wasm32-wasi -std=c11 -O2 $I -c $c.c -o "$o/$(basename $c).o" & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
zig c++ -target wasm32-wasi -std=c++17 -O2 -s $I main.cpp drawing.cpp document.cpp pages.cpp palette.cpp source.cpp "$o"/*.o -Wl,-z,stack-size=1048576 -o ../../bin/render.wasm
