#pragma once

#include "mu.h"
#include "p4_panel.h"
#include "p4_touch.h"

void p4_launcher_start(mu_font_t font);
unsigned p4_launcher_epoch(void);
bool p4_launcher_can_auto_lock(void);
void p4_launcher_redraw(void);
bool p4_launcher_touch(p4_touch_sample_t sample);
void p4_launcher_draw_navigation(uint16_t *pixels, const panel_video_view_t *view);
