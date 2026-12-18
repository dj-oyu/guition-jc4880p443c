#pragma once

#include <stdbool.h>
#include "renderer.h"

/* Panel task only. Gives the renderer room for blurred pictures. */
void p4_svg_draw_prepare(svg_renderer_ctx_t *renderer);

/* Panel task only. Draws what changed since the last call into the renderer's
 * framebuffer (the pixels of p4_panel.h) with both cores, below the rows that
 * are still copied for the LCD. changed becomes the rectangle around it. */
bool p4_svg_draw_changes(svg_renderer_ctx_t *renderer, svg_rect_t *changed);

#ifdef GUITION_SIGNAGE_BENCH
/* Where the time of the frames went, in microseconds, since the bench cleared it. */
typedef struct {
    unsigned begin;      /* finding what changed, and redrawing what is kept for several frames */
    unsigned own, help;  /* drawing, on the panel's core and on the other one */
    unsigned blocked[2]; /* of these: waiting until the last frame was rotated there */
    unsigned wait;       /* the panel's core was done and waited for the other one */
    unsigned scanout;    /* waiting until the LCD lets go of the other frame buffer */
    unsigned rotate;     /* PPA, while the next frame is drawn */
} p4_svg_draw_bench_t;
extern p4_svg_draw_bench_t p4_svg_draw_bench;
#endif
