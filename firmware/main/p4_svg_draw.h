#pragma once

#include <stdbool.h>
#include "renderer.h"

/* Panel task only. Gives the renderer room for blurred pictures. */
void p4_svg_draw_prepare(svg_renderer_ctx_t *renderer);

/* Panel task only. Draws what changed since the last call into the renderer's
 * framebuffer with both cores. changed becomes the rectangle around it. */
bool p4_svg_draw_changes(svg_renderer_ctx_t *renderer, svg_rect_t *changed);
