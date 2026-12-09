#pragma once

#include "mu.h"

void p4_rss_open(mu_font_t face);
void p4_rss_close(void);
bool p4_rss_click(int x, int y);
void p4_rss_refresh_ui(void);
void p4_rss_service(void);
