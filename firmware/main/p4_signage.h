#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "renderer.h"

/* Plays the pictures kept in the "storage" partition, one after another, while
 * StackChan has nothing to show. tool/pack.mjs of the signage lab writes them. */
void p4_signage_find(void); /* once, before p4_signage_start */
bool p4_signage_start(void); /* false: no pictures, or not enough memory */
/* Panel task only. Draws what changed since the last call into pixels, which
 * still hold that frame unless fresh. */
bool p4_signage_draw(uint16_t *pixels, bool fresh, svg_rect_t *changed);
