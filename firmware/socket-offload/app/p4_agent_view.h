#pragma once

#include "mu.h"

void p4_agent_init(mu_font_t fallback);
void p4_agent_open(void);
void p4_agent_draw(uint16_t *pixels);
bool p4_agent_touch(int x, int y, bool pressed);
bool p4_agent_turn_pending(void);
void p4_agent_service(void);
