#include "p4_ascii_keyboard.h"
#include "p4_text_entry.h"

enum { KEY_H = 49, KEY_GAP = 4 };
static const char *const lower[] = { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const char *const upper[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
static const char *const symbols[] = { "!\"#$%&'()", "^~\\|[]{}<>", "-_+=*;:", "/?`," };
static const struct {
    int x, row, width, code;
    const char *label;
} controls[] = {
    { 688, 0, 64, P4_ASCII_DELETE, "BS" },
    { 48, 3, 92, P4_ASCII_SHIFT, "Shift" },
    { 48, 4, 104, P4_ASCII_SYMBOL, "#+=" },
    { 156, 4, 360, P4_ASCII_SPACE, "Space" },
    { 520, 4, 60, '@', "@" },
    { 584, 4, 60, '.', "." },
    { 652, 4, 100, P4_ASCII_KANA, "" },
};

static const char *const *rows(p4_ascii_layout_t layout)
{
    return layout == P4_ASCII_SYMBOLS ? symbols : layout == P4_ASCII_UPPER ? upper : lower;
}

static mu_area_t key_box(int x, int row, int width)
{
    return mu_rect(x, P4_KEYBOARD_TOP + row * KEY_H, width, KEY_H - KEY_GAP);
}

static mu_area_t letter_box(p4_ascii_layout_t layout, int row, int index)
{
    static const int start[] = { 48, 80, 112, 144 };
    const int left = layout == P4_ASCII_SYMBOLS && row == 3 ? 392 : start[row];
    return key_box(left + index * 64, row, 60);
}

int p4_ascii_hit(p4_ascii_layout_t layout, bool kana, int x, int y)
{
    const char *const *letters = rows(layout);
    for (int row = 0; row < P4_ASCII_ROW_COUNT; ++row) {
        for (int i = 0; letters[row][i]; ++i) {
            const mu_area_t box = letter_box(layout, row, i);
            if (mu_has_point(&box, x, y)) {
                return letters[row][i];
            }
        }
    }
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); ++i) {
        const mu_area_t box = key_box(controls[i].x, controls[i].row, controls[i].width);
        if (mu_has_point(&box, x, y) && (kana || controls[i].code != P4_ASCII_KANA)) {
            return controls[i].code;
        }
    }
    return 0;
}

static void draw_key(const mu_dc_t *dc, mu_font_t font, mu_area_t box, const char *label, bool active)
{
    mu_rrect(dc, &box, 6, active ? 0xd9e8ff : 0xffffff, active ? 0xabbff1 : 0xe4e7f2);
    mu_rrect_border(dc, &box, 6, 1, MU_RGB(0xa6afc3));
    if (!*label) {
        p4_keyboard_mode_icon(dc, &box, true);
    } else {
        mu_draw_text(dc, box.x1 + (mu_w(&box) - mu_text_width(font, label)) / 2,
                     box.y1 + (mu_h(&box) - mu_font_line_h(font)) / 2, font, MU_RGB(0x22223a), label);
    }
}

void p4_ascii_draw(const mu_dc_t *dc, mu_font_t font, p4_ascii_layout_t layout, bool kana)
{
    const mu_area_t dock = mu_rect(42, P4_KEYBOARD_TOP - 5, 716, 252);
    mu_rrect(dc, &dock, 10, 0xdce1ef, 0xd0d6e8);
    const char *const *letters = rows(layout);
    for (int row = 0; row < P4_ASCII_ROW_COUNT; ++row) {
        for (int i = 0; letters[row][i]; ++i) {
            const char label[] = { letters[row][i], 0 };
            draw_key(dc, font, letter_box(layout, row, i), label, false);
        }
    }
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); ++i) {
        const int code = controls[i].code;
        if (!kana && code == P4_ASCII_KANA) {
            continue;
        }
        const bool active = (code == P4_ASCII_SHIFT && layout == P4_ASCII_UPPER) ||
                            (code == P4_ASCII_SYMBOL && layout == P4_ASCII_SYMBOLS);
        draw_key(dc, font, key_box(controls[i].x, controls[i].row, controls[i].width), controls[i].label, active);
    }
}
