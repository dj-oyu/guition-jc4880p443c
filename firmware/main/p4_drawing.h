#pragma once

#include <stdbool.h>
#include "mu.h"

/* Shows the scenes that StackChan sends over the UART on JP1, or a PC relays over USB. */
void p4_drawing_open(mu_font_t font);
void p4_drawing_close(void);
void p4_drawing_draw(uint16_t *pixels);
/* Returns true when the settings button was tapped. */
bool p4_drawing_touch(int x, int y, bool pressed);
