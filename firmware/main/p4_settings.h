#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "mu.h"

void p4_settings_init(mu_font_t face);
void p4_settings_draw(uint16_t *pixels);
bool p4_settings_close_hit(int x, int y);
/* Returns true when the screen must be drawn again. */
bool p4_settings_click(int x, int y);
unsigned p4_settings_deep_sleep_seconds(void);
