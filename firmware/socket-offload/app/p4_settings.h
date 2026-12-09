#pragma once

#include "mu.h"

void p4_settings_init(mu_font_t face);
void p4_settings_draw(uint16_t *pixels);
bool p4_settings_close_hit(int x, int y);
bool p4_settings_click(int x, int y);
bool p4_settings_camera_hud(void);
unsigned p4_settings_power_seconds(bool deep);
