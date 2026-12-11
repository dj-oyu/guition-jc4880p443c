#pragma once

#include "kbd.h"
#include "mu.h"
#include "p4_key_repeat.h"

typedef enum {
    P4_KANA_IDLE, P4_KANA_REDRAW, P4_KANA_ABC
} p4_kana_action_t;

enum { P4_KANA_VISIBLE_CANDIDATES = 4 };

typedef struct {
    sc_kb_t input;
    char candidates[P4_KANA_VISIBLE_CANDIDATES][SC_KB_CAND_BYTES];
    int start_x, start_y, x, y, target;
    int64_t started;
    p4_key_repeat_t backspace;
    bool down;
} p4_kana_keyboard_t;

bool p4_kana_keyboard_init(void);
mu_font_t p4_kana_keyboard_font(void);
mu_font_t p4_kana_keyboard_font_at(int pixels, mu_font_t fallback);
// text must be valid UTF-8. The first SC_KB_TEXT_MAX code points are loaded.
void p4_kana_keyboard_start(p4_kana_keyboard_t *keyboard, const char *text);
void p4_kana_keyboard_draw(const p4_kana_keyboard_t *keyboard, const mu_dc_t *dc, const mu_area_t *entry);
bool p4_kana_keyboard_hit(int x, int y);
p4_kana_action_t p4_kana_keyboard_touch(p4_kana_keyboard_t *keyboard, int x, int y,
                                       bool pressed, int64_t now, size_t byte_limit);
