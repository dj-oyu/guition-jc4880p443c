#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "renderer.h"

enum { P4_VIDEO_LINE = 64 }; /* the longest report, with its NUL */

/* changed is called from the video task when p4_video_draw has something new. */
void p4_video_open(void (*changed)(void));
/* Takes the payload of a PACKET_VIDEO, or of a PACKET_STREAM when live (see p4_drawing.c), and plays it. */
void p4_video_take(const uint8_t *payload, size_t size, bool live);
/* A clip or a live stream is being sent or played, or its end is still to be reported. */
bool p4_video_busy(void);
/* Repeats the clip in the "demo" partition until something else plays, or ends it. Returns false when there is none. */
bool p4_video_demo(bool on);
/* Ends the clip, the stream or the demo. The screen goes back to what was under it. */
void p4_video_stop(void);
bool p4_video_showing(void);
/* Panel task only. Draws the picture due now into pixels, which still hold the last one unless
 * fresh. Returns false, without drawing, when no clip is shown. */
bool p4_video_draw(uint16_t *pixels, bool fresh, svg_rect_t *changed);
/* Writes the line about the current clip or stream into line. Returns its length, or 0 when the sender need not hear it now. */
int p4_video_report(char line[P4_VIDEO_LINE]);
