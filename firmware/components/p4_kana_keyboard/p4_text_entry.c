#include "p4_text_entry.h"
#include "kbd.h"

const mu_area_t p4_text_entry_action = { 664, 189, 751, 227 };
const mu_area_t p4_text_entry_default = { 48, 189, 651, 227 };

bool p4_text_entry_frame(const mu_dc_t *dc, const mu_area_t *frame, mu_dc_t *clipped, mu_area_t *content)
{
    mu_rrect(dc, frame, 7, 0xffffff, 0xffffff);
    mu_rrect_border(dc, frame, 7, 1, MU_RGB(0x9fa8bf));
    *content = mu_rect(frame->x1 + 8, frame->y1 + 2, mu_w(frame) - 16, mu_h(frame) - 4);
    *clipped = *dc;
    return mu_intersect(&clipped->clip, &dc->clip, content);
}

void p4_text_entry_draw_text(const mu_dc_t *dc, const mu_area_t *frame, mu_font_t font,
                             const char *text, bool caret)
{
    mu_dc_t clipped;
    mu_area_t content;
    if (!p4_text_entry_frame(dc, frame, &clipped, &content)) {
        return;
    }
    const int limit = mu_w(&content) - (caret ? 2 : 0);
    int width = mu_text_width(font, text);
    while (*text && width > limit) {
        text += sc_kb_utf8_len(*text);
        width = mu_text_width(font, text);
    }
    const int y = content.y1 + (mu_h(&content) - mu_font_line_h(font)) / 2;
    mu_draw_text(&clipped, content.x1, y, font, MU_RGB(0x222436), text);
    if (caret) {
        const mu_area_t cursor = mu_rect(content.x1 + width, y, 2, mu_font_line_h(font));
        mu_fill(&clipped, &cursor, MU_RGB(0x314e99));
    }
}

void p4_keyboard_mode_icon(const mu_dc_t *dc, const mu_area_t *box, bool keypad)
{
    const int columns = keypad ? 3 : 5, rows = keypad ? 4 : 3;
    const int w = 6 * columns + 6, h = 6 * rows + 6;
    const int x = box->x1 + (mu_w(box) - w) / 2, y = box->y1 + (mu_h(box) - h) / 2;
    const mu_color_t ink = MU_RGB(0x22223a);
    const mu_area_t edge = mu_rect(x, y, w, h);
    mu_rrect_border(dc, &edge, 4, 2, ink);
    for (int row = 0; row < rows - 1; ++row) {
        for (int col = 0; col < columns; ++col) {
            const mu_area_t dot = mu_rect(x + 4 + col * 6, y + 4 + row * 6, 4, 4);
            mu_fill(dc, &dot, ink);
        }
    }
    const mu_area_t space = mu_rect(x + 10, y + h - 8, keypad ? 4 : 16, 4);
    mu_fill(dc, &space, ink);
}
