#pragma once

#include <stdbool.h>
#include "renderer.h"

/* Panel task only. Draws what changed since the last call into the renderer's
 * framebuffer with both cores. changed becomes the rectangle around it. */
bool p4_svg_draw_changes(svg_renderer_ctx_t *renderer, svg_rect_t *changed);
