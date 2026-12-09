#include "p4_rss.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "p4_panel.h"
#include "zero_wire_feed.h"

enum {
    ROW_H = 47, LIST_TOP = 107, ROWS = 7, BODY_STEP = 23, BODY_LINE_MAX = 512,
    ROTATE_S = 30, PAUSE_S = 90, REFRESH_S = 600, RETRY_S = 20, RETRY_MAX_S = 300,
};
static const mu_area_t article_window = { 14, 41, 470, 466 };
static const mu_area_t list_window = { 482, 41, 785, 466 };
static const mu_area_t list_rows = { 492, LIST_TOP, 754, LIST_TOP + ROWS * ROW_H - 1 };
static const mu_area_t reader_window = { 32, 43, 767, 462 };
static const mu_area_t reader_text = { 49, 130, 727, 442 };
static const mu_area_t reader_close = { 42, 48, 73, 73 };
static const mu_area_t home_button = { 9, 3, 81, 29 };
static const mu_area_t refresh_button = { 550, 3, 655, 29 };
static const mu_area_t auto_button = { 665, 3, 789, 29 };
static const mu_area_t read_button = { 30, 402, 158, 436 };
static const mu_area_t list_scroll = { 756, LIST_TOP, 776, LIST_TOP + ROWS * ROW_H - 1 };
static const mu_area_t reader_scroll = { 732, 130, 754, 442 };
static const mu_area_t progress_bar = { 24, 453, 460, 458 };
enum { DIRTY_FULL = 1, DIRTY_LIST = 2, DIRTY_READER = 4, DIRTY_PROGRESS = 8 };
enum { INK = 0x22223a, MUTED = 0x585b6e, PAPER = 0xfafafa, RULE = 0xd4d3d9, BLUE = 0x314e99 };

typedef struct {
    uint16_t offset, length;
    char kind;
} reader_line_t;

static StaticSemaphore_t mutex_storage;
static SemaphoreHandle_t mutex;
static _Atomic unsigned generation;
static _Atomic unsigned dirty;
static _Atomic bool update_queued;
static mu_font_t small_face, body_face, heading_face;
static zero_wire_feed_t *feed;
static unsigned selected, top;
static bool loading, failed, auto_rotate = true;
static int64_t fetch_at, rotate_at, progress_at;
static unsigned retry_s;
static struct {
    bool open, ready;
    unsigned scroll, lines;
    zero_wire_article_t article;
    char *text;
    reader_line_t *layout;
} reader;
static struct {
    bool down, dragged;
    int x, y, scroll;
} gesture;

extern const uint8_t rss_regular_start[] asm("_binary_rss_regular_ttf_start");
extern const uint8_t rss_regular_end[] asm("_binary_rss_regular_ttf_end");
extern const uint8_t rss_bold_start[] asm("_binary_rss_bold_ttf_start");
extern const uint8_t rss_bold_end[] asm("_binary_rss_bold_ttf_end");

void p4_rss_init(mu_font_t fallback)
{
    mutex = xSemaphoreCreateMutexStatic(&mutex_storage);
    small_face = body_face = heading_face = fallback;
    mu_font_add(rss_regular_start, rss_regular_end - rss_regular_start, 15, &small_face);
    mu_font_add(rss_regular_start, rss_regular_end - rss_regular_start, 18, &body_face);
    mu_font_add(rss_bold_start, rss_bold_end - rss_bold_start, 24, &heading_face);
}

static int64_t after_seconds(int64_t now, unsigned seconds)
{
    return now + (int64_t)seconds * 1000000;
}

static unsigned maximum_scroll(unsigned entries, unsigned line_height, unsigned viewport)
{
    const unsigned height = entries * line_height;
    return height > viewport ? height - viewport : 0;
}

static void fill(const mu_dc_t *dc, int x, int y, int w, int h, uint32_t color)
{
    const mu_area_t rect = mu_rect(x, y, w, h);
    mu_fill(dc, &rect, MU_RGB(color));
}

static void border(const mu_dc_t *dc, const mu_area_t *r, uint32_t color)
{
    mu_border(dc, r, 1, MU_RGB(color), MU_SIDE_ALL);
}

static void bezel(const mu_dc_t *dc, const mu_area_t *r, uint32_t a, uint32_t b)
{
    mu_fill_vgrad(dc, r, a, b);
    border(dc, r, 0x55555f);
    const mu_area_t inset = mu_rect(r->x1 + 1, r->y1 + 1, mu_w(r) - 2, mu_h(r) - 2);
    mu_border(dc, &inset, 1, MU_RGB(0xffffff), MU_SIDE_LEFT | MU_SIDE_TOP);
}

static void text_at(const mu_dc_t *dc, int x, int y, mu_font_t face, uint32_t color, const char *text)
{
    mu_draw_text(dc, x, y, face, MU_RGB(color), text);
}

static void label_in(const mu_dc_t *dc, const mu_area_t *r, mu_font_t face, uint32_t color, const char *label)
{
    mu_dc_t local = *dc;
    if (mu_intersect(&local.clip, &dc->clip, r)) {
        const int x = r->x1 + (mu_w(r) - mu_text_width(face, label)) / 2;
        text_at(&local, x < r->x1 ? r->x1 : x,
                r->y1 + (mu_h(r) - mu_font_line_h(face)) / 2, face, color, label);
    }
}

static void button(const mu_dc_t *dc, const mu_area_t *r, const char *label, bool active)
{
    bezel(dc, r, active ? 0xfcfcfd : 0xeae9ee, active ? 0xc8c8d4 : 0xc9c8cf);
    label_in(dc, r, small_face, active ? INK : MUTED, label);
}

static void window(const mu_dc_t *dc, const mu_area_t *r, const char *title)
{
    fill(dc, r->x1 + 4, r->y1 + 4, mu_w(r), mu_h(r), 0x414f7c);
    bezel(dc, r, 0xe6e5e9, 0xc8c6ce);
    for (int y = r->y1 + 5; y < r->y1 + 26; y += 3) {
        mu_hline(dc, r->x1 + 6, r->x2 - 6, y, MU_RGB(0x99979f));
        mu_hline(dc, r->x1 + 6, r->x2 - 6, y + 1, MU_RGB(0xfafafa));
    }
    const int width = mu_text_width(body_face, title) + 18;
    const int room = mu_w(r) - 64;
    const int title_w = width < room ? width : room;
    const mu_area_t title_box = mu_rect(r->x1 + (mu_w(r) - title_w) / 2, r->y1 + 2, title_w, 27);
    mu_fill(dc, &title_box, MU_RGB(0xdddddf));
    label_in(dc, &title_box, body_face, INK, title);
}

static size_t next_char(const char *p, size_t end, size_t pos)
{
    do {
        ++pos;
    } while (pos < end && ((unsigned char)p[pos] & 0xc0) == 0x80);
    return pos;
}

/* Break on spaces when possible, and preserve UTF-8 boundaries in long tokens. */
static size_t wrap(const char *p, size_t end, char *line, size_t capacity, mu_font_t face, int width, bool last)
{
    const size_t cap = end < capacity - 4 ? end : capacity - 4;
    size_t fit = mu_text_fit(face, p, cap, width);
    if (!fit && end) {
        fit = next_char(p, end, 0);
    }
    if (fit < end && p[fit] != ' ') {
        size_t space = fit;
        while (space && p[space] != ' ') {
            --space;
        }
        if (space) {
            fit = space;
        }
    }
    memcpy(line, p, fit);
    line[fit] = 0;
    if (last && fit < end) {
        size_t suffix = fit;
        do {
            memcpy(line + suffix, "...", 4);
            if (mu_text_width(face, line) <= width || !suffix) {
                break;
            }
            do { --suffix; } while (suffix && ((unsigned char)p[suffix] & 0xc0) == 0x80);
        } while (true);
    }
    return fit;
}

static int text_block(const mu_dc_t *dc, int x, int y, int width,
                      unsigned lines, mu_font_t face, uint32_t color, const char *value)
{
    size_t rest = strlen(value);
    while (rest && lines) {
        char line[240];
        const size_t n = wrap(value, rest, line, sizeof(line), face, width, --lines == 0);
        text_at(dc, x, y, face, color, line);
        y += mu_font_line_h(face) + 2;
        value += n;
        rest -= n;
        while (rest && *value == ' ') {
            ++value;
            --rest;
        }
    }
    return y;
}

static uint32_t action_color(const char *action)
{
    static const struct { const char *action; uint32_t color; } colors[] = {
        { "Prioritize patching", 0xba201e }, { "Update affected systems", 0xb24c13 },
        { "Assess your exposure", 0xab2371 }, { "Review trust settings", 0x3547ac },
    };
    for (unsigned i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        if (!strcmp(action, colors[i].action)) {
            return colors[i].color;
        }
    }
    return 0x646477;
}

static void metadata(char *line, size_t size, const zero_wire_article_t *a)
{
    if (a->year) {
        snprintf(line, size, "%04d-%02d-%02d%s%s", a->year, a->month, a->day,
                 a->creator[0] ? "  /  " : "", a->creator);
    } else {
        snprintf(line, size, "%s", a->creator);
    }
}

static void scrollbar(const mu_dc_t *dc, const mu_area_t *r, unsigned offset, unsigned max)
{
    const int arrow_h = 20;
    const mu_area_t up = mu_rect(r->x1, r->y1, mu_w(r), arrow_h);
    const mu_area_t down = mu_rect(r->x1, r->y2 - arrow_h + 1, mu_w(r), arrow_h);
    mu_fill_vgrad(dc, r, 0xc1bed0, 0xdad9e4);
    border(dc, r, 0x777480);
    button(dc, &up, "", max != 0);
    button(dc, &down, "", max != 0);
    const int mid = (r->x1 + r->x2) / 2;
    mu_triangle(dc, mid, up.y1 + 6, mid - 4, up.y1 + 12, mid + 4, up.y1 + 12, MU_RGB(INK));
    mu_triangle(dc, mid, down.y1 + 13, mid - 4, down.y1 + 7, mid + 4, down.y1 + 7, MU_RGB(INK));
    if (max) {
        const int thumb_h = 34;
        const int track = mu_h(r) - 2 * arrow_h - thumb_h;
        const mu_area_t thumb = mu_rect(r->x1, r->y1 + arrow_h + (int)(offset * track / max),
                                       mu_w(r), thumb_h);
        bezel(dc, &thumb, 0xf3f2fa, 0xa7a5bd);
        for (int i = 0; i < 3; ++i) {
            const int y = thumb.y1 + 13 + 3 * i;
            mu_hline(dc, r->x1 + 5, r->x2 - 5, y, MU_RGB(0x8b88a6));
        }
    }
}

static void draw_article(const mu_dc_t *dc, const zero_wire_article_t *a, unsigned total)
{
    window(dc, &article_window, "Zero Wire | Cloudflare Radar");
    const mu_area_t paper = mu_rect(23, 76, 439, 371);
    mu_fill(dc, &paper, MU_RGB(PAPER));
    border(dc, &paper, 0x8b8994);
    if (!a) {
        text_at(dc, 37, 109, body_face, INK, loading ? "Loading articles..." : "Feed unavailable. Tap Refresh.");
        return;
    }
    const char *action = a->action[0] ? a->action : "Advisory";
    const mu_area_t badge = mu_rect(36, 91, mu_text_width(small_face, action) + 16, 23);
    const uint32_t color = action_color(action);
    mu_rrect(dc, &badge, 5, color, color);
    label_in(dc, &badge, small_face, 0xffffff, action);
    char date[92];
    metadata(date, sizeof(date), a);
    text_at(dc, 36, 122, small_face, MUTED, date);
    const int headline_bottom = text_block(dc, 36, 149, 412, 4, heading_face, INK, a->title);
    const int separator = headline_bottom + 6;
    mu_hline(dc, 36, 447, separator, MU_RGB(RULE));
    const int summary_y = separator + 11;
    const int summary_lines = (391 - summary_y) / (mu_font_line_h(body_face) + 2);
    if (summary_lines > 0) {
        text_block(dc, 36, summary_y, 412, summary_lines, body_face, INK, a->summary);
    }
    button(dc, &read_button, "Read article", true);
    char counter[44];
    snprintf(counter, sizeof(counter), "%u / %u%s", selected + 1, total, failed ? "  (saved)" : "");
    text_at(dc, 448 - mu_text_width(small_face, counter), 412, small_face, MUTED, counter);

}

static void draw_progress(const mu_dc_t *dc)
{
    const mu_area_t *rail = &progress_bar;
    mu_fill(dc, rail, MU_RGB(0xb6b3c0));
    if (rotate_at > 0 && auto_rotate && !reader.open) {
        const int64_t left = rotate_at - esp_timer_get_time();
        if (left <= (int64_t)ROTATE_S * 1000000) {
            const int64_t elapsed = (int64_t)ROTATE_S * 1000000 - (left > 0 ? left : 0);
            const int width = elapsed * mu_w(rail) / ((int64_t)ROTATE_S * 1000000);
            if (width) {
                fill(dc, rail->x1, rail->y1, width, mu_h(rail), BLUE);
            }
        }
    }
}

static void draw_list_rows(const mu_dc_t *dc, unsigned total)
{
    mu_dc_t viewport = *dc;
    viewport.clip = list_rows;
    mu_fill(&viewport, &list_rows, MU_RGB(PAPER));
    for (unsigned i = top / ROW_H; i < total; ++i) {
        const int y = LIST_TOP + (int)(i * ROW_H) - (int)top;
        if (y > list_rows.y2) {
            break;
        }
        const bool active = i == selected && i < total;
        fill(&viewport, list_rows.x1, y, mu_w(&list_rows), ROW_H,
             active ? BLUE : i % 2 ? 0xefeff4 : PAPER);
        if (i < total) {
            const zero_wire_article_t *a = &feed->items[i];
            const mu_area_t dot = mu_rect(500, y + 15, 8, 8);
            const uint32_t color = action_color(a->action);
            mu_rrect(&viewport, &dot, 4, color, color);
            text_block(&viewport, 515, y + 4, 181, 2, small_face, active ? 0xffffff : INK, a->title);
            if (a->month) {
                char date[16];
                snprintf(date, sizeof(date), "%02d/%02d", a->month, a->day);
                text_at(&viewport, 704, y + 7, small_face, active ? 0xffffff : MUTED, date);
            }
        }
        mu_hline(&viewport, list_rows.x1, list_rows.x2, y + ROW_H - 1, MU_RGB(RULE));
    }
    scrollbar(dc, &list_scroll, top, maximum_scroll(total, ROW_H, mu_h(&list_rows)));
}

static void draw_list(const mu_dc_t *dc, unsigned total)
{
    window(dc, &list_window, "Articles");
    char count_label[28];
    snprintf(count_label, sizeof(count_label), "%u articles", total);
    text_at(dc, 492, 77, small_face, MUTED, count_label);
    text_at(dc, 702, 77, small_face, MUTED, "Date");
    draw_list_rows(dc, total);
}

static void layout_reader(void)
{
    reader.lines = 0;
    const bool has_body = reader.text && reader.text[0];
    const char *start = has_body ? reader.text : reader.article.summary;
    const char *block = start;
    while (*block && reader.lines < BODY_LINE_MAX) {
        const char *end = strchr(block, '\n');
        if (!end) {
            end = block + strlen(block);
        }
        const char kind = has_body && end > block ? *block++ : 'P';
        const char *p = block;
        do {
            const int width = mu_w(&reader_text) - (kind == 'L' ? 20 : 4);
            char line[240];
            const size_t n = wrap(p, end - p, line, sizeof(line), body_face, width, false);
            reader.layout[reader.lines++] = (reader_line_t){ p - start, n, kind };
            p += n;
            while (p < end && *p == ' ') {
                ++p;
            }
        } while (p < end && reader.lines < BODY_LINE_MAX);
        if (*end && reader.lines < BODY_LINE_MAX) {
            reader.layout[reader.lines++] = (reader_line_t){ 0, 0, ' ' };
        }
        block = *end ? end + 1 : end;
    }
    reader.ready = true;
}

static void draw_reader(const mu_dc_t *dc)
{
    window(dc, &reader_window, "Article");
    button(dc, &reader_close, "x", true);
    const mu_area_t paper = mu_rect(43, 76, 685, 371);
    mu_fill(dc, &paper, MU_RGB(PAPER));
    border(dc, &paper, 0x8b8994);
    text_block(dc, 50, 79, 670, 1, heading_face, INK, reader.article.title);
    char date[92];
    metadata(date, sizeof(date), &reader.article);
    text_at(dc, 50, 108, small_face, MUTED, date);
    mu_hline(dc, 50, 721, 127, MU_RGB(RULE));
}

static void draw_reader_body(const mu_dc_t *dc)
{
    mu_dc_t viewport = *dc;
    viewport.clip = reader_text;
    mu_fill(&viewport, &reader_text, MU_RGB(PAPER));
    if (!reader.ready) {
        layout_reader();
    }
    const char *source = reader.text && reader.text[0] ? reader.text : reader.article.summary;
    for (unsigned row = reader.scroll / BODY_STEP; row < reader.lines; ++row) {
        const int y = reader_text.y1 + (int)(row * BODY_STEP) - (int)reader.scroll;
        if (y > reader_text.y2) {
            break;
        }
        const reader_line_t *line = &reader.layout[row];
        if (!line->length) {
            continue;
        }
        char content[240];
        memcpy(content, source + line->offset, line->length);
        content[line->length] = 0;
        if (line->kind == 'L') {
            text_at(&viewport, 52, y, body_face, BLUE, "-");
        }
        text_at(&viewport, line->kind == 'L' ? 68 : 52, y, body_face,
                line->kind == 'H' || line->kind == 'h' ? BLUE : INK, content);
    }
    scrollbar(dc, &reader_scroll, reader.scroll, maximum_scroll(reader.lines, BODY_STEP, mu_h(&reader_text)));
}

static bool draw(uint16_t *pixels, panel_ui_rect_t *changed)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    const unsigned flags = atomic_exchange(&dirty, 0);
    atomic_store(&update_queued, false);
    if (!(atomic_load(&generation) & 1) || !flags) {
        xSemaphoreGive(mutex);
        return false;
    }
    const mu_area_t full = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    const mu_dc_t dc = { .buf = pixels, .buf_area = full, .clip = full };
    const unsigned total = feed ? feed->count : 0;
    if (flags == DIRTY_LIST && !reader.open) {
        draw_list_rows(&dc, total);
        *changed = (panel_ui_rect_t){ list_rows.x1, list_rows.y1,
                                     list_scroll.x2 - list_rows.x1 + 1, mu_h(&list_rows) };
        xSemaphoreGive(mutex);
        return true;
    }
    if (flags == DIRTY_READER && reader.open) {
        draw_reader_body(&dc);
        *changed = (panel_ui_rect_t){ reader_text.x1, reader_text.y1,
                                     reader_scroll.x2 - reader_text.x1 + 1, mu_h(&reader_text) };
        xSemaphoreGive(mutex);
        return true;
    }
    if (flags == DIRTY_PROGRESS && !reader.open) {
        draw_progress(&dc);
        *changed = (panel_ui_rect_t){ progress_bar.x1, progress_bar.y1,
                                     mu_w(&progress_bar), mu_h(&progress_bar) };
        xSemaphoreGive(mutex);
        return true;
    }

    mu_fill_vgrad(&dc, &full, 0x8798c8, 0x55669e);
    const mu_area_t bar = mu_rect(0, 0, P4_UI_WIDTH, 33);
    bezel(&dc, &bar, 0xf3f2f4, 0xcdc9d3);
    button(&dc, &home_button, "Home", true);
    text_at(&dc, 97, 6, body_face, INK, "Zero Wire");
    button(&dc, &refresh_button, loading ? "Loading..." : "Refresh", !loading);
    button(&dc, &auto_button, auto_rotate ? "Auto: On" : "Auto: Off", auto_rotate);
    draw_article(&dc, total ? &feed->items[selected] : NULL, total);
    if (total) {
        draw_progress(&dc);
    }
    draw_list(&dc, total);
    if (reader.open) {
        draw_reader(&dc);
        draw_reader_body(&dc);
    }
    *changed = (panel_ui_rect_t){ 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    xSemaphoreGive(mutex);
    return true;
}

static void select_article(unsigned index, int64_t now, unsigned delay)
{
    selected = index;
    const unsigned y = index * ROW_H;
    const unsigned viewport = mu_h(&list_rows);
    if (y < top) {
        top = y;
    } else if (y + ROW_H > top + viewport) {
        top = y + ROW_H - viewport;
    }
    rotate_at = after_seconds(now, delay);
    atomic_fetch_or(&dirty, DIRTY_FULL);
}

static void open_reader(void)
{
    if (!reader.layout) {
        reader.layout = heap_caps_malloc(BODY_LINE_MAX * sizeof(*reader.layout), MALLOC_CAP_SPIRAM);
    }
    if (!reader.layout) {
        return;
    }
    reader.article = feed->items[selected];
    const char *body = reader.article.body;
    if (body && !reader.text) {
        reader.text = heap_caps_malloc(ZERO_WIRE_BODY_CAPACITY, MALLOC_CAP_SPIRAM);
    }
    if (reader.text) {
        strlcpy(reader.text, body ? body : "", ZERO_WIRE_BODY_CAPACITY);
    }
    reader.article.body = NULL;
    reader.open = true;
    reader.ready = false;
    reader.lines = reader.scroll = 0;
    atomic_fetch_or(&dirty, DIRTY_FULL);
}

void p4_rss_open(void)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    atomic_fetch_add(&generation, 1);
    const int64_t now = esp_timer_get_time();
    memset(&gesture, 0, sizeof(gesture));
    if (!feed) {
        fetch_at = now;
    }
    rotate_at = after_seconds(now, ROTATE_S);
    xSemaphoreGive(mutex);
    atomic_fetch_or(&dirty, DIRTY_FULL);
}

void p4_rss_close(void)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    atomic_fetch_add(&generation, 1);
    reader.open = false;
    if (loading) {
        fetch_at = esp_timer_get_time();
        loading = false;
    }
    xSemaphoreGive(mutex);
}

static void change_scroll(unsigned *offset, unsigned limit, int target)
{
    const unsigned next = target <= 0 ? 0 : (unsigned)target > limit ? limit : (unsigned)target;
    if (*offset != next) {
        *offset = next;
        atomic_fetch_or(&dirty, reader.open ? DIRTY_READER : DIRTY_LIST);
    }
}

static void scrollbar_touch(const mu_area_t *r, unsigned *offset, unsigned limit, int y, bool drag)
{
    const int track_start = r->y1 + 20 + 17;
    const int track = mu_h(r) - 40 - 34;
    int target = (y - track_start) * (int)limit / track;
    const int step = reader.open ? BODY_STEP : ROW_H;
    if (!drag) {
        if (y < r->y1 + 20) {
            target = (int)*offset - step;
        } else if (y > r->y2 - 20) {
            target = (int)*offset + step;
        }
    }
    change_scroll(offset, limit, target);
}

bool p4_rss_touch(int x, int y, bool pressed)
{
    bool exit = false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    const int64_t now = esp_timer_get_time();
    const unsigned total = feed ? feed->count : 0;
    const unsigned limit = reader.open ? maximum_scroll(reader.lines, BODY_STEP, mu_h(&reader_text)) :
                           maximum_scroll(total, ROW_H, mu_h(&list_rows));
    unsigned *offset = reader.open ? &reader.scroll : &top;
    const mu_area_t *scroll = reader.open ? &reader_scroll : &list_scroll;
    const mu_area_t *content = reader.open ? &reader_text : &list_rows;
    if (pressed && !gesture.down) {
        gesture.x = x;
        gesture.y = y;
        gesture.scroll = *offset;
        gesture.dragged = false;
        rotate_at = after_seconds(now, PAUSE_S);
    } else if (pressed && gesture.down) {
        const int delta = gesture.y - y;
        gesture.dragged |= abs(delta) > 8 || abs(gesture.x - x) > 10;
        if (gesture.dragged && mu_has_point(scroll, gesture.x, gesture.y)) {
            scrollbar_touch(scroll, offset, limit, y, true);
        } else if (gesture.dragged && mu_has_point(content, gesture.x, gesture.y)) {
            change_scroll(offset, limit, gesture.scroll + delta);
        }
    } else if (!pressed && gesture.down && !gesture.dragged) {
        x = gesture.x;
        y = gesture.y;
        if (mu_has_point(scroll, x, y)) {
            scrollbar_touch(scroll, offset, limit, y, false);
        } else if (reader.open) {
            if (mu_has_point(&reader_close, x, y)) {
                reader.open = false;
            }
        } else if (mu_has_point(&home_button, x, y)) {
            exit = true;
        } else if (mu_has_point(&refresh_button, x, y) && !loading) {
            fetch_at = now;
        } else if (mu_has_point(&auto_button, x, y)) {
            auto_rotate = !auto_rotate;
            rotate_at = after_seconds(now, ROTATE_S);
        } else if (total && mu_has_point(&read_button, x, y)) {
            open_reader();
        } else if (mu_has_point(&list_rows, x, y)) {
            const unsigned index = (top + y - LIST_TOP) / ROW_H;
            if (index < total) {
                select_article(index, now, PAUSE_S);
            }
        }
        if (!mu_has_point(scroll, x, y)) {
            atomic_fetch_or(&dirty, DIRTY_FULL);
        }
    }
    gesture.down = pressed;
    xSemaphoreGive(mutex);
    return exit;
}

void p4_rss_refresh_ui(void)
{
    if ((atomic_load(&generation) & 1) && atomic_load(&dirty) &&
        !atomic_exchange(&update_queued, true)) {
        panel_ui_update(draw);
    }
}

void p4_rss_service(void)
{
    const unsigned request = atomic_load(&generation);
    if (!(request & 1)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (request != atomic_load(&generation)) {
        xSemaphoreGive(mutex);
        return;
    }
    if (feed && auto_rotate && !reader.open && !gesture.down) {
        if (now >= rotate_at) {
            select_article((selected + 1) % feed->count, now, ROTATE_S);
        }
        if (now >= progress_at && rotate_at - now <= (int64_t)ROTATE_S * 1000000) {
            progress_at = after_seconds(now, 1);
            atomic_fetch_or(&dirty, DIRTY_PROGRESS);
        }
    }
    const bool due = !loading && !reader.open && now >= fetch_at;
    if (due) {
        loading = true;
        atomic_fetch_or(&dirty, DIRTY_FULL);
    }
    xSemaphoreGive(mutex);
    if (!due) {
        return;
    }

    zero_wire_feed_t *updated = zero_wire_fetch(&generation, request);
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (request == atomic_load(&generation)) {
        if (updated) {
            unsigned index = 0;
            if (feed && feed->items[selected].link[0]) {
                for (unsigned i = 0; i < updated->count; ++i) {
                    if (!strcmp(updated->items[i].link, feed->items[selected].link)) {
                        index = i;
                        break;
                    }
                }
            }
            zero_wire_feed_t *old = feed;
            feed = updated;
            updated = old;
            top = 0;
            select_article(index, esp_timer_get_time(), ROTATE_S);
            retry_s = 0;
        } else {
            retry_s = retry_s ? retry_s * 2 : RETRY_S;
            if (retry_s > RETRY_MAX_S) {
                retry_s = RETRY_MAX_S;
            }
        }
        failed = retry_s != 0;
        loading = false;
        fetch_at = after_seconds(esp_timer_get_time(), failed ? retry_s : REFRESH_S);
        ESP_LOGI("zero_wire", "%s, articles=%u", failed ? "Feed unavailable" : "Feed loaded",
                 feed ? feed->count : 0);
        atomic_fetch_or(&dirty, DIRTY_FULL);
    }
    xSemaphoreGive(mutex);
    zero_wire_feed_free(updated);
}
