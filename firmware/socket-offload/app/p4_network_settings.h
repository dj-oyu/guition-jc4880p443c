#pragma once

#include "mu.h"

void p4_network_settings_init(void);
void p4_network_settings_draw(const mu_dc_t *dc, mu_font_t font, bool tailnet);
bool p4_network_settings_click(int x, int y, bool tailnet);
bool p4_network_keyboard_open(void);
bool p4_network_kana_open(void);
bool p4_network_kana_touch(int x, int y, bool pressed);
bool p4_network_backspace_hit(int x, int y);
void p4_network_settings_cancel(void);
