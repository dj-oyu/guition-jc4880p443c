#pragma once

#include "mu.h"

enum { P4_ENTRY_TITLE_X = 48, P4_ENTRY_TITLE_Y = 151, P4_KEYBOARD_TOP = 232 };
extern const mu_area_t p4_text_entry_action;
extern const mu_area_t p4_text_entry_default;

bool p4_text_entry_frame(const mu_dc_t *dc, const mu_area_t *frame, mu_dc_t *clipped, mu_area_t *content);
void p4_text_entry_draw_text(const mu_dc_t *dc, const mu_area_t *frame, mu_font_t font,
                             const char *text, bool caret);
void p4_keyboard_mode_icon(const mu_dc_t *dc, const mu_area_t *box, bool keypad);
