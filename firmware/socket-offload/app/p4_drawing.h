#pragma once

#include <stdbool.h>
#include "mu.h"

/* Shows the scenes that StackChan sends over the P4 USB port. */
void p4_drawing_open(mu_font_t font);
void p4_drawing_close(void);
void p4_drawing_draw(uint16_t *pixels);
/* Returns true when the home button was tapped. */
bool p4_drawing_touch(int x, int y, bool pressed);
