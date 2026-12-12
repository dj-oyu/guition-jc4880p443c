#pragma once

#include "mu.h"
#include "p4_panel.h"
#include "p4_touch.h"

void p4_launcher_start(mu_font_t font);
void p4_launcher_show_probe(void);
bool p4_launcher_probe_service(void);
unsigned p4_launcher_epoch(void);
bool p4_launcher_can_auto_lock(void);
void p4_launcher_redraw(void);
void p4_launcher_draw_back(const mu_dc_t *dc, mu_area_t box);
void p4_launcher_agent_redraw(void);
bool p4_launcher_touch(p4_touch_sample_t sample);
void p4_launcher_draw_navigation(uint16_t *pixels, const panel_video_view_t *view);
