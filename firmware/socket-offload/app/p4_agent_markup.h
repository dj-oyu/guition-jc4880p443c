#pragma once

#include "mu.h"

typedef int (*p4_agent_wide_fn)(void *context, unsigned id, const mu_area_t *box, int overflow);

typedef struct {
    const mu_dc_t *dc; // NULL to measure without painting.
    mu_font_t body, small, heading, mono, mono_small;
    int x, y, width;
    unsigned turn_id;
    p4_agent_wide_fn wide;
    void *context;
} p4_agent_flow_t;

void p4_agent_plain(p4_agent_flow_t *flow, const char *text, mu_font_t font, mu_color_t ink, int indent);
void p4_agent_markdown(p4_agent_flow_t *flow, const char *text);
int p4_agent_mono_width(mu_font_t font, const char *text, size_t bytes);
void p4_agent_mono(const mu_dc_t *dc, mu_font_t font, mu_font_t fallback, int x, int y,
                   mu_color_t ink, const char *text, size_t bytes);
