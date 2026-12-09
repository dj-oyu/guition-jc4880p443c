#pragma once

#include "mu.h"

void p4_rss_init(mu_font_t fallback);
void p4_rss_open(void);
void p4_rss_close(void);
bool p4_rss_touch(int x, int y, bool pressed);
void p4_rss_refresh_ui(void);
void p4_rss_service(void);
