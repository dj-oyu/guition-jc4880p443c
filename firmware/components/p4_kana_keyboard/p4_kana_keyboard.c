#include "p4_kana_keyboard.h"
#include "p4_text_entry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dict.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "skk_core.h"

enum {
    COLUMNS = 4, ROWS = SC_KB_CELLS / COLUMNS, CELL_W = 96, CELL_H = 62,
    WIDTH = COLUMNS * CELL_W, HEIGHT = ROWS * CELL_H,
    LEFT = (800 - WIDTH) / 2, TOP = P4_KEYBOARD_TOP,
    FLICK = 22, OKURI_FLICK = 28, SLIDE = 12, HOLD_US = 400000,
    BACKSPACE_KEY = 3, CONVERT_KEY = 7, MODE_KEY = 15,
    CANDIDATE_LEFT = 14, CANDIDATE_WIDTH = 182, CANDIDATE_TOP = 266,
    CANDIDATE_STEP = 51, CANDIDATE_HEIGHT = 46
};
enum { MAX_CARD_DICTIONARY_SIZE = 8 * 1024 * 1024, DICTIONARY_READ_CHUNK = 8192 };
static const char *const dict_tag = "kana_dictionary";
static mu_font_t font;
static bool dictionary_available;
extern const uint8_t kana_font_start[] asm("_binary_jp_sans_ttf_start");
extern const uint8_t kana_font_end[] asm("_binary_jp_sans_ttf_end");

static bool load_flash_dictionary(esp_partition_mmap_handle_t *mapping)
{
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "skk_dict");
    const void *bytes;
    if (!partition || esp_partition_mmap(partition, 0, partition->size, ESP_PARTITION_MMAP_DATA,
                                         &bytes, mapping) != ESP_OK) {
        return false;
    }
    if (dict_open_larger(bytes, partition->size)) {
        return true;
    }
    esp_partition_munmap(*mapping);
    return false;
}

static bool load_card_dictionary(void)
{
    FILE *file = fopen("/sdcard/skk_dict.bin", "rb");
    if (!file) {
        return false;
    }
    const long size = !fseek(file, 0, SEEK_END) ? ftell(file) : -1;
    uint8_t *bytes = size > 0 && size <= MAX_CARD_DICTIONARY_SIZE && !fseek(file, 0, SEEK_SET) ?
        heap_caps_aligned_alloc(SKK_IMAGE_ALIGN, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    uint8_t *chunk = bytes ? heap_caps_malloc(DICTIONARY_READ_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) : NULL;
    size_t offset = 0;
    while (chunk && offset < (size_t)size) {
        const size_t remaining = (size_t)size - offset;
        const size_t amount = remaining < DICTIONARY_READ_CHUNK ? remaining : DICTIONARY_READ_CHUNK;
        if (fread(chunk, 1, amount, file) != amount) {
            break;
        }
        memcpy(bytes + offset, chunk, amount);
        offset += amount;
    }
    heap_caps_free(chunk);
    fclose(file);
    const bool loaded = bytes && offset == (size_t)size && dict_open_larger(bytes, size);
    if (!loaded) {
        ESP_LOGW(dict_tag, "Card SKK image not selected (%zu/%ld bytes read)", offset, size);
        heap_caps_free(bytes);
    }
    return loaded;
}

bool p4_kana_keyboard_init(void)
{
    if (mu_font_add(kana_font_start, kana_font_end - kana_font_start, 22, &font) != ESP_OK) {
        return false;
    }
    esp_partition_mmap_handle_t mapping;
    const bool internal = load_flash_dictionary(&mapping);
    const bool card = load_card_dictionary();
    dictionary_available = internal || card;
    if (card) {
        if (internal) {
            esp_partition_munmap(mapping);
        }
        ESP_LOGI(dict_tag, "Using microSD SKK dictionary");
    } else if (internal) {
        ESP_LOGI(dict_tag, "Using internal SKK dictionary");
    } else {
        ESP_LOGW(dict_tag, "SKK dictionary unavailable");
    }
    return true;
}

mu_font_t p4_kana_keyboard_font(void)
{
    return font;
}

mu_font_t p4_kana_keyboard_font_at(int pixels, mu_font_t fallback)
{
    mu_font_t face;
    return mu_font_add(kana_font_start, kana_font_end - kana_font_start, pixels, &face) == ESP_OK ? face : fallback;
}

void p4_kana_keyboard_start(p4_kana_keyboard_t *keyboard, const char *text)
{
    *keyboard = (p4_kana_keyboard_t){0};
    sc_kb_set_text(&keyboard->input, text);
}

static mu_area_t key_box(int cell)
{
    return mu_rect(LEFT + cell % COLUMNS * CELL_W + 3, TOP + cell / COLUMNS * CELL_H + 2,
                   CELL_W - 6, CELL_H - 2);
}

static mu_area_t candidate_box(int row)
{
    return mu_rect(CANDIDATE_LEFT, CANDIDATE_TOP + row * CANDIDATE_STEP,
                   CANDIDATE_WIDTH, CANDIDATE_HEIGHT);
}

static int hit(int x, int y)
{
    for (int cell = 0; cell < SC_KB_CELLS; ++cell) {
        const mu_area_t box = key_box(cell);
        if (mu_has_point(&box, x, y)) {
            return cell;
        }
    }
    for (int row = 0; row < P4_KANA_VISIBLE_CANDIDATES; ++row) {
        const mu_area_t box = candidate_box(row);
        if (mu_has_point(&box, x, y)) {
            return SC_KB_CELLS + row;
        }
    }
    return -1;
}

bool p4_kana_keyboard_hit(int x, int y)
{
    return hit(x, y) >= 0;
}

static int byte_offset(const sc_kb_t *input, int index)
{
    int offset = 0;
    for (int i = 0; i < index; ++i) {
        offset += sc_kb_utf8_len(input->text[offset]);
    }
    return offset;
}

static void draw_input(const sc_kb_t *input, const mu_dc_t *dc, const mu_area_t *entry)
{
    const char *reading = input->conv ? input->cand : input->pre;
    const int offset = byte_offset(input, input->cur);
    int32_t from, to;
    sc_kb_selection(input, &from, &to);
    const int selected_from = byte_offset(input, from);
    const int selected_to = byte_offset(input, to);

    mu_dc_t clipped;
    mu_area_t box;
    if (!p4_text_entry_frame(dc, entry, &clipped, &box)) {
        return;
    }
    const int line_height = mu_font_line_h(font);
    const int y = box.y1 + (mu_h(&box) - line_height) / 2;
    char prefix[sizeof(input->text)];
    memcpy(prefix, input->text, offset);
    prefix[offset] = 0;
    const int reading_width = mu_text_width(font, reading);
    int cursor = box.x1 + mu_text_width(font, prefix);
    int x = box.x1;
    if (cursor + reading_width > box.x2 - 5) {
        x -= cursor + reading_width - box.x2 + 5;
        cursor = box.x2 - 5 - reading_width;
    }
    for (int i = 0; i <= input->text_bytes;) {
        if (i == offset && reading_width > 0) {
            const mu_area_t mark = mu_rect(x, y - 1, reading_width, line_height + 2);
            const int underline_y = y + line_height - 1;
            const mu_area_t underline = mu_rect(x, underline_y, reading_width, 2);
            mu_fill(&clipped, &mark, MU_RGB(0xffedc2));
            mu_draw_text(&clipped, x, y, font, MU_RGB(0x713500), reading);
            mu_fill(&clipped, &underline, MU_RGB(0xa44800));
            x += reading_width;
        }
        if (i == input->text_bytes) {
            break;
        }
        const int n = sc_kb_utf8_len(input->text[i]);
        char glyph[5] = {0};
        memcpy(glyph, input->text + i, n);
        const int width = mu_text_width(font, glyph);
        if (i >= selected_from && i < selected_to && width > 0) {
            const mu_area_t selection = mu_rect(x, y, width, line_height);
            mu_fill(&clipped, &selection, MU_RGB(0xcdddf2));
        }
        mu_draw_text(&clipped, x, y, font, MU_RGB(0x222436), glyph);
        x += width;
        i += n;
    }
    mu_vline(&clipped, cursor + reading_width, y, y + line_height - 1, MU_RGB(0x222436));
}

static void draw_candidates(const p4_kana_keyboard_t *keyboard, const mu_dc_t *dc)
{
    const sc_kb_t *input = &keyboard->input;
    if (!input->conv && input->okuri <= 0) {
        return;
    }
    char count[32];
    const char *status = "送りがな";
    if (input->conv) {
        snprintf(count, sizeof(count), "候補 %ld/%ld", (long)input->sel + 1, (long)input->cand_n);
        status = dictionary_available ? count : "辞書なし";
    }
    const mu_area_t header = mu_rect(CANDIDATE_LEFT, TOP, CANDIDATE_WIDTH, 30);
    mu_rrect(dc, &header, 6, 0xe9ecf6, 0xc9d2e6);
    mu_draw_text(dc, header.x1 + 8, header.y1 + (mu_h(&header) - mu_font_line_h(font)) / 2,
                 font, MU_RGB(0x22223a), status);
    for (int row = 0; input->conv && row < P4_KANA_VISIBLE_CANDIDATES; ++row) {
        const char *candidate = keyboard->candidates[row];
        if (!*candidate) {
            continue;
        }
        const bool selected = row == input->sel % P4_KANA_VISIBLE_CANDIDATES;
        const mu_area_t box = candidate_box(row);
        mu_rrect(dc, &box, 6, selected ? 0xd9e8ff : 0xffffff, selected ? 0xabbff1 : 0xe4e7f2);
        mu_rrect_border(dc, &box, 6, 1, MU_RGB(0xa6afc3));
        mu_dc_t clipped = *dc;
        const mu_area_t content = mu_rect(box.x1 + 8, box.y1, mu_w(&box) - 16, mu_h(&box));
        if (mu_intersect(&clipped.clip, &dc->clip, &content)) {
            mu_draw_text(&clipped, content.x1, content.y1 + (mu_h(&content) - mu_font_line_h(font)) / 2,
                         font, MU_RGB(0x222436), candidate);
        }
    }
}

void p4_kana_keyboard_draw(const p4_kana_keyboard_t *keyboard, const mu_dc_t *dc, const mu_area_t *entry)
{
    const sc_kb_t *input = &keyboard->input;
    draw_input(input, dc, entry);
    draw_candidates(keyboard, dc);
    const int lit = sc_kb_lit_cell(input);
    const int inner = sc_kb_lit_inner(input);
    const bool navigating = lit >= 0 || inner >= 0;
    const mu_area_t dock = mu_rect(LEFT, TOP, WIDTH, HEIGHT);
    mu_rrect(dc, &dock, 10, 0xdce1ef, 0xd0d6e8);
    for (int cell = 0; cell < SC_KB_CELLS; ++cell) {
        const mu_area_t box = key_box(cell);
        const bool pressed = input->press.kind != SC_PNONE && input->press.cell == cell;
        const bool mode_pressed = keyboard->down && keyboard->target == MODE_KEY && cell == MODE_KEY;
        const bool active = cell == lit || (pressed && lit < 0 && inner < 0) || mode_pressed;
        const char *label = sc_kb_shown(input, cell);
        if (!strcmp(label, "⌫")) {
            label = "BS";
        }
        mu_rrect(dc, &box, 6, active ? 0xd9e8ff : 0xffffff, active ? 0xabbff1 : 0xe4e7f2);
        mu_rrect_border(dc, &box, 6, 1, MU_RGB(0xa6afc3));
        if (cell == MODE_KEY && !navigating) {
            p4_keyboard_mode_icon(dc, &box, false);
        } else {
            mu_draw_text(dc, box.x1 + (mu_w(&box) - mu_text_width(font, label)) / 2,
                     box.y1 + (mu_h(&box) - mu_font_line_h(font)) / 2, font, MU_RGB(0x222436), label);
        }
        for (int d = SC_DL; pressed && d <= SC_DD; ++d) {
            const char *hint = sc_kb_inner(input, (sc_dir_t)d);
            if (!*hint) {
                continue;
            }
            const int w = mu_text_width(font, hint);
            const int hx = d == SC_DL ? box.x1 + 8 : d == SC_DR ? box.x2 - 8 - w :
                           box.x1 + (mu_w(&box) - w) / 2 + 32;
            const int hy = d == SC_DD ? box.y2 + 1 - mu_font_line_h(font) : box.y1;
            const mu_color_t color = d == inner ? MU_RGB(0x22598b) : MU_RGB(0x56596b);
            mu_draw_text(dc, hx, hy, font, color, hint);
        }
    }
}

static bool drawable(const char *text, int size)
{
    for (size_t offset = 0; offset < (size_t)size;) {
        size_t used;
        const uint32_t codepoint = skk_utf8_decode(text, size, offset, &used);
        if (!used || !mu_font_has(font, codepoint)) {
            return false;
        }
        offset += used;
    }
    return true;
}

static bool katakana_reading(const sc_kb_t *input, char *out)
{
    memcpy(out, input->pre, input->pre_bytes + 1);
    bool changed = false;
    for (size_t offset = 0; offset < (size_t)input->pre_bytes;) {
        size_t used;
        uint32_t cp = skk_utf8_decode(input->pre, input->pre_bytes, offset, &used);
        if ((cp >= 0x3041 && cp <= 0x3096) || cp == 0x309d || cp == 0x309e) {
            cp += 0x60;
            out[offset] = (char)(0xe0 | (cp >> 12));
            out[offset + 1] = (char)(0x80 | ((cp >> 6) & 0x3f));
            out[offset + 2] = (char)(0x80 | (cp & 0x3f));
            changed = true;
        }
        offset += used;
    }
    return changed;
}

static void update_candidates(p4_kana_keyboard_t *keyboard)
{
    sc_kb_t *input = &keyboard->input;
    memset(keyboard->candidates, 0, sizeof(keyboard->candidates));
    if (!input->conv) {
        return;
    }
    char katakana[sizeof(input->pre)];
    const bool add_katakana = katakana_reading(input, katakana);
    const int first = input->sel / P4_KANA_VISIBLE_CANDIDATES * P4_KANA_VISIBLE_CANDIDATES;
    const int dict_first = add_katakana && first > 0 ? first - 1 : first;
    const int stem = sc_kb_stem(input);
    const char *suffix = input->pre + stem;
    const size_t suffix_bytes = strlen(suffix);
    DictWord words[P4_KANA_VISIBLE_CANDIDATES] = {0};
    const int dict_count = dict_find_page(input->pre, stem, dict_first, words,
                                         P4_KANA_VISIBLE_CANDIDATES,
                                         add_katakana && !suffix_bytes ? katakana : NULL, drawable);
    const int katakana_index = dict_count > 0 ? 1 : 0;
    const int count = dict_count + add_katakana;
    input->cand_n = count + 1;
    for (int row = 0; row < P4_KANA_VISIBLE_CANDIDATES && first + row <= count; ++row) {
        const int index = first + row;
        char *candidate = keyboard->candidates[row];
        if (index == count) {
            strcpy(candidate, input->pre);
        } else if (add_katakana && index == katakana_index) {
            strcpy(candidate, katakana);
        } else {
            const int word_index = index - dict_first - (add_katakana && index > katakana_index);
            const DictWord *word = &words[word_index];
            if (word->text && (size_t)word->bytes + suffix_bytes < SC_KB_CAND_BYTES) {
                memcpy(candidate, word->text, word->bytes);
                memcpy(candidate + word->bytes, suffix, suffix_bytes + 1);
            }
        }
    }
    const char *selected = keyboard->candidates[input->sel % P4_KANA_VISIBLE_CANDIDATES];
    strcpy(input->cand, *selected ? selected : input->pre);
}

static p4_kana_action_t release(p4_kana_keyboard_t *keyboard, size_t limit)
{
    sc_kb_t *input = &keyboard->input;
    keyboard->down = false;
    const int target = keyboard->target;
    if (target == BACKSPACE_KEY) {
        if (p4_key_repeat_release(&keyboard->backspace)) sc_kb_backspace(input);
        input->press = (sc_press_t){0};
        update_candidates(keyboard);
        return P4_KANA_REDRAW;
    }
    if (target >= SC_KB_CELLS) {
        const char *candidate = keyboard->candidates[target - SC_KB_CELLS];
        if (!input->conv || hit(keyboard->x, keyboard->y) != target || !*candidate ||
            (size_t)input->text_bytes + strlen(candidate) > limit) {
            return P4_KANA_IDLE;
        }
        if (sc_kb_commit_candidate(input, candidate)) {
            update_candidates(keyboard);
            return P4_KANA_REDRAW;
        }
        return P4_KANA_IDLE;
    }
    if (target == MODE_KEY) {
        if (hit(keyboard->x, keyboard->y) != target) {
            return P4_KANA_REDRAW;
        }
        sc_kb_commit(input);
        return P4_KANA_ABC;
    }
    if (input->press.kind == SC_PNONE) {
        return P4_KANA_IDLE;
    }
    const sc_kb_t previous = *input;
    sc_kb_up(input);
    update_candidates(keyboard);
    const size_t pending = input->conv ? strlen(input->cand) : (size_t)input->pre_bytes;
    if ((size_t)input->text_bytes + pending > limit) {
        *input = previous;
        input->press = (sc_press_t){0};
        update_candidates(keyboard);
    }
    return P4_KANA_REDRAW;
}

p4_kana_action_t p4_kana_keyboard_touch(p4_kana_keyboard_t *keyboard, int x, int y,
                                       bool pressed, int64_t now, size_t byte_limit)
{
    sc_kb_t *input = &keyboard->input;
    if (!pressed) {
        return keyboard->down ? release(keyboard, byte_limit) : P4_KANA_IDLE;
    }
    keyboard->x = x;
    keyboard->y = y;
    if (!keyboard->down) {
        keyboard->down = true;
        keyboard->start_x = x;
        keyboard->start_y = y;
        keyboard->started = now;
        keyboard->target = hit(x, y);
        if (keyboard->target >= 0 && keyboard->target < SC_KB_CELLS) {
            if (keyboard->target == BACKSPACE_KEY) p4_key_repeat_start(&keyboard->backspace, now);
            if (keyboard->target != MODE_KEY) {
                sc_kb_down(input, keyboard->target);
            }
            return P4_KANA_REDRAW;
        }
        return P4_KANA_IDLE;
    }
    if (keyboard->target == BACKSPACE_KEY) {
        if (p4_key_repeat_tick(&keyboard->backspace, hit(x, y) == BACKSPACE_KEY, now) &&
            sc_kb_backspace(input)) {
            update_candidates(keyboard);
            return P4_KANA_REDRAW;
        }
        return P4_KANA_IDLE;
    }
    const int dx = x - keyboard->start_x;
    const int dy = y - keyboard->start_y;
    if (sc_kb_can_move(input)) {
        sc_dir_t dir = SC_DC;
        if (keyboard->target == CONVERT_KEY) {
            // Space only has one flick action: a deliberate upward motion starts okurigana.
            // Sideways drift must not turn a conversion tap into an unhandled gesture.
            if (!input->conv && dy <= -OKURI_FLICK && -dy > abs(dx)) {
                dir = SC_DU;
            }
        } else if (abs(dx) >= FLICK || abs(dy) >= FLICK) {
            dir = abs(dx) > abs(dy) ? (dx < 0 ? SC_DL : SC_DR) : (dy < 0 ? SC_DU : SC_DD);
        }
        if (dir != input->press.dir) {
            sc_kb_move(input, dir);
            return P4_KANA_REDRAW;
        }
    } else if (sc_kb_can_hold(input) && now - keyboard->started >= HOLD_US) {
        sc_kb_hold(input);
        keyboard->start_x = x;
        return P4_KANA_REDRAW;
    } else if (sc_kb_can_slide(input)) {
        const int cursor = input->cur;
        sc_kb_slide(input, dx / SLIDE);
        return cursor != input->cur ? P4_KANA_REDRAW : P4_KANA_IDLE;
    }
    return P4_KANA_IDLE;
}
