#pragma once

#include "mu.h"

typedef enum { P4_ASCII_LOWER, P4_ASCII_UPPER, P4_ASCII_SYMBOLS } p4_ascii_layout_t;

enum {
    P4_ASCII_SHIFT = 256, P4_ASCII_SYMBOL, P4_ASCII_SPACE, P4_ASCII_DELETE, P4_ASCII_KANA,
    P4_ASCII_ROW_COUNT = 4
};

int p4_ascii_hit(p4_ascii_layout_t layout, bool kana, int x, int y);
void p4_ascii_draw(const mu_dc_t *dc, mu_font_t font, p4_ascii_layout_t layout, bool kana);
