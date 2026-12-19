#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "renderer.h"

enum { P4_VIDEO_LINE = 64 }; /* the longest report, with its NUL */

/* changed is called from the video task when p4_video_draw has something new. */
void p4_video_open(void (*changed)(void));
/* Takes the payload of a PACKET_VIDEO (see p4_drawing.c) and plays it. */
void p4_video_take(const uint8_t *payload, size_t size);
/* Ends the clip. The screen goes back to what was under it. */
void p4_video_stop(void);
bool p4_video_showing(void);
/* Panel task only. Draws the picture due now into pixels, which still hold the last one unless
 * fresh. Returns false, without drawing, when no clip is shown. */
bool p4_video_draw(uint16_t *pixels, bool fresh, svg_rect_t *changed);
/* Writes the line about the current clip into line. Returns its length, or 0 when the sender need not hear it now. */
int p4_video_report(char line[P4_VIDEO_LINE]);
