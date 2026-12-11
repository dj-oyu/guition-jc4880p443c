#include "p4_agent_view.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_agent_markup.h"
#include "p4_agent_runtime.h"
#include "p4_agent_store.h"
#include "p4_ascii_keyboard.h"
#include "p4_kana_keyboard.h"
#include "p4_launcher.h"
#include "p4_text_entry.h"

enum {
    CHAT_LEFT = 86, CHAT_TOP = 28, CHAT_RIGHT = 742, SPLIT_RIGHT = 360, TERMINAL_LEFT = 368,
    CHAT_BOTTOM = 401, DRAWER_ROW = 44, WIDE_HITS = 14, WIDE_OFFSETS = 24,
};
typedef enum { SUMMARY, ABC, KANA } editor_t;
typedef enum { GESTURE_TAP, GESTURE_CHAT, GESTURE_LIST, GESTURE_BLOCK, GESTURE_TERM_X,
               GESTURE_TERM_Y, GESTURE_IGNORE } gesture_t;
enum { ICON_BACK, ICON_MENU, ICON_SPLIT };

typedef struct {
    p4_agent_session_t data;
    uint32_t queue, revision;
    bool running, stop, dirty, anchor, tail, fit_reply;
    int64_t save_after;
} slot_t;

typedef struct { unsigned id; int32_t offset; } horizontal_t;
typedef struct { mu_area_t box; unsigned id; int limit; } wide_hit_t;
typedef struct {
    mu_area_t chat, input, send, stop, terminal, older, newer;
    int scroll, chat_max, term_xmax, term_ymax, drawer_max;
    unsigned slot, wides;
    bool reflowed;
    wide_hit_t wide[WIDE_HITS];
} hit_map_t;
typedef struct {
    unsigned slot, revision, turns;
    int width, top[P4_AGENT_TURNS + 1];
} chat_index_t;

typedef struct {
    editor_t editor;
    bool drawer, running, stopping, anchor, tail, storage_error, fit_reply;
    unsigned slot, revision;
    int drawer_scroll, transition;
    bool cursor;
    char notice[96], titles[P4_AGENT_SESSIONS][80];
    unsigned list[P4_AGENT_SESSIONS], sessions;
    p4_ascii_layout_t layout;
    p4_kana_keyboard_t kana;
    horizontal_t offsets[WIDE_OFFSETS];
} frame_t;

static const mu_area_t back = { 16, 14, 65, 61 };
static const mu_area_t menu = { 16, 417, 65, 464 };
static const mu_area_t pane = { 750, 14, 793, 57 };
static const mu_area_t drawer = { CHAT_LEFT, 14, 407, 451 };
static const mu_area_t new_session = { 100, 29, 393, 69 };
static const mu_area_t session_list = { 100, 78, 393, 439 };
static StaticSemaphore_t lock_storage;
static SemaphoreHandle_t lock;
static slot_t *slots;
static p4_agent_session_t *view, *io;
extern const uint8_t mono_font_start[] asm("_binary_agent_mono_ttf_start");
extern const uint8_t mono_font_end[] asm("_binary_agent_mono_ttf_end");
static mu_font_t roman, body, small, heading, mono, mono_small;
static bool kana_available, drawer_open, storage_available, storage_error, worker, opened;
static editor_t editor;
static p4_ascii_layout_t layout;
static p4_kana_keyboard_t kana;
static unsigned selected, offset_next;
static uint32_t activity, order;
static int32_t drawer_scroll;
static int64_t reveal_at, cursor_at;
static char notice[96];
static horizontal_t offsets[WIDE_OFFSETS];
static hit_map_t hits;
static chat_index_t chat_index;
static struct {
    bool down, kana, backspace;
    p4_key_repeat_t repeat;
    int x, y, start, limit;
    unsigned id;
    gesture_t kind;
} gesture;

static void enter(void) { xSemaphoreTake(lock, portMAX_DELAY); }
static void leave(void) { xSemaphoreGive(lock); }
static bool inside(const mu_area_t *box, int x, int y) { return mu_w(box) > 1 && mu_h(box) > 1 && mu_has_point(box, x, y); }
static int bounded(int n, int max) { return n < 0 ? 0 : n > max ? max : n; }
static int positive(int n) { return n > 0 ? n : 0; }
static int right_edge(bool split) { return split ? SPLIT_RIGHT : CHAT_RIGHT; }

static void copy_utf8(char *out, size_t size, const char *text)
{
    size_t bytes = strlen(text);
    if (bytes >= size) {
        bytes = size - 1;
        while (bytes && ((unsigned char)text[bytes] & 0xc0) == 0x80) --bytes;
    }
    memcpy(out, text, bytes);
    out[bytes] = 0;
}

static void dirty(slot_t *slot, int delay_ms)
{
    slot->dirty = true;
    slot->save_after = esp_timer_get_time() + (int64_t)delay_ms * 1000;
}

static void changed(slot_t *slot)
{
    ++slot->revision;
    dirty(slot, 0);
}

static void restore_interrupted(slot_t *slot)
{
    p4_agent_session_t *s = &slot->data;
    for (unsigned i = 0; i < s->turns; ++i) {
        p4_agent_turn_t *turn = &s->turn[i];
        if (turn->kind == TURN_PENDING) {
            turn->kind = TURN_STATUS;
            strcpy(turn->reply, "Interrupted.");
            for (unsigned f = 0; f < turn->files; ++f) {
                if (turn->file[f].kind == FILE_WRITING) turn->file[f].kind = FILE_FAILED;
            }
            changed(slot);
        }
    }
    for (unsigned i = 0; i < s->runs; ++i) {
        if (s->terminal[i].kind == LUA_RUNNING) {
            s->terminal[i].kind = LUA_FAILED;
            strcpy(s->terminal[i].error, "Interrupted.");
            changed(slot);
        }
    }
}

void p4_agent_init(mu_font_t fallback)
{
    lock = xSemaphoreCreateMutexStatic(&lock_storage);
    roman = fallback;
    body = p4_kana_keyboard_font();
    kana_available = body != fallback;
    small = p4_kana_keyboard_font_at(16, body);
    heading = fallback;
    mono = body;
    mono_small = small;
    (void)mu_font_add(mono_font_start, mono_font_end - mono_font_start, 22, &mono);
    (void)mu_font_add(mono_font_start, mono_font_end - mono_font_start, 16, &mono_small);
    slots = heap_caps_calloc(P4_AGENT_SESSIONS, sizeof(*slots), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    view = heap_caps_malloc(sizeof(*view), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    io = heap_caps_malloc(sizeof(*io), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!slots || !view || !io) {
        free(slots);
        free(view);
        free(io);
        slots = NULL;
        return;
    }
    storage_available = p4_agent_store_init();
    storage_error = !storage_available;
    for (unsigned i = 0; storage_available && i < P4_AGENT_SESSIONS; ++i) {
        const int error = p4_agent_store_load(i, &slots[i].data, io);
        if (error == ENOENT) continue;
        if (error) {
            storage_error = true;
            continue;
        }
        memset(slots[i].data.draft, 0, sizeof(slots[i].data.draft));
        restore_interrupted(&slots[i]);
        if (slots[i].data.activity > activity) {
            activity = slots[i].data.activity;
            selected = i;
        }
    }
    if (!activity) slots[selected].data.activity = ++activity;
}

static void face(const mu_dc_t *dc, const mu_area_t *box, uint32_t a, uint32_t b)
{
    const mu_area_t shadow = mu_rect(box->x1, box->y1 + 3, mu_w(box), mu_h(box));
    mu_rrect(dc, &shadow, 8, 0xd0d4e4, 0xd0d4e4);
    mu_rrect(dc, box, 8, a, b);
    mu_rrect_border(dc, box, 8, 1, MU_RGB(0xa3a8bc));
}

static void button(const mu_dc_t *dc, const mu_area_t *box, mu_font_t font, const char *label,
                   bool blue, bool disabled)
{
    face(dc, box, blue && !disabled ? 0x5276cb : 0xffffff, blue && !disabled ? 0x314e99 : 0xe1e3ed);
    const mu_color_t color = MU_RGB(disabled ? 0x737c97 : blue ? 0xffffff : 0x22223a);
    mu_draw_text(dc, box->x1 + (mu_w(box) - mu_text_width(font, label)) / 2,
                 box->y1 + (mu_h(box) - mu_font_line_h(font)) / 2, font, color, label);
}

static void icon(const mu_dc_t *dc, const mu_area_t *box, int type, bool active)
{
    const int x = (box->x1 + box->x2 + 1) / 2, y = (box->y1 + box->y2 + 1) / 2;
    const int radius = type == ICON_SPLIT ? 9 : 24;
    const mu_area_t shadow = mu_rect(box->x1, box->y1 + 3, mu_w(box), mu_h(box));
    const mu_color_t ink = MU_RGB(0x22223a);
    mu_rrect(dc, &shadow, radius, 0xd0d4e4, 0xd0d4e4);
    mu_rrect(dc, box, radius, active ? 0xdce7ff : 0xffffff, active ? 0xbbc9eb : 0xe1e3ed);
    mu_rrect_border(dc, box, radius, 1, MU_RGB(0xa3a8bc));
    if (type == ICON_BACK) {
        mu_triangle(dc, x - 12, y, x - 5, y - 6, x - 5, y + 6, ink);
        mu_hline(dc, x - 5, x + 11, y, ink);
    } else if (type == ICON_MENU) {
        for (int i = -1; i <= 1; ++i) mu_hline(dc, x - 10, x + 10, y + i * 5, ink);
    } else {
        const mu_area_t border = mu_rect(x - 11, y - 8, 22, 16);
        const mu_area_t side = mu_rect(x + 3, y - 7, 7, 14);
        mu_rrect_border(dc, &border, 3, 1, ink);
        mu_vline(dc, x + 2, y - 7, y + 7, ink);
        if (active) mu_fill(dc, &side, MU_RGB(0x8798c8));
    }
}

static void scrollbar(const mu_dc_t *dc, const mu_area_t *box, int scroll, int overflow, bool dark)
{
    if (overflow <= 0) return;
    const int height = mu_h(box);
    int thumb = height * height / (height + overflow);
    if (thumb < 14) thumb = 14;
    const int y = box->y1 + scroll * (height - thumb) / overflow;
    const mu_area_t mark = mu_rect(box->x2 - 4, y, 4, thumb);
    mu_rrect(dc, &mark, 2, dark ? 0x607397 : 0x8a94b2, dark ? 0x607397 : 0x8a94b2);
}

static void snapshot(frame_t *f, int64_t now)
{
    enter();
    const slot_t *slot = &slots[selected];
    *view = slot->data;
    *f = (frame_t){
        .editor = editor, .layout = layout, .kana = kana, .drawer = drawer_open,
        .slot = selected, .revision = slot->revision, .running = slot->running,
        .stopping = slot->stop, .anchor = slot->anchor, .tail = slot->tail,
        .fit_reply = slot->fit_reply,
        .storage_error = storage_error, .drawer_scroll = drawer_scroll,
        .transition = reveal_at && now < reveal_at + 140000 ? (int)((reveal_at + 140000 - now) / 350) : 0,
        .cursor = (now / 500000) % 2 == 0,
    };
    memcpy(f->offsets, offsets, sizeof(offsets));
    memcpy(f->notice, notice, sizeof(notice));
    for (unsigned i = 0; i < P4_AGENT_SESSIONS; ++i) {
        const p4_agent_session_t *s = &slots[i].data;
        if (!s->activity) continue;
        unsigned at = f->sessions++;
        while (at && slots[f->list[at - 1]].data.activity < s->activity) {
            f->list[at] = f->list[at - 1];
            --at;
        }
        f->list[at] = i;
        const char *title = s->turns ? s->turn[0].prompt : *s->draft ? s->draft : "Empty session";
        copy_utf8(f->titles[i], sizeof(f->titles[i]), title);
    }
    leave();
}

static void caption(const mu_dc_t *dc, const mu_area_t *rect, const char *text, mu_font_t font,
                    mu_color_t color)
{
    mu_dc_t clipped = *dc;
    if (mu_intersect(&clipped.clip, &dc->clip, rect)) {
        mu_draw_text(&clipped, rect->x1 + 8, rect->y1 + (mu_h(rect) - mu_font_line_h(font)) / 2, font, color, text);
    }
}

static void draw_drawer(const mu_dc_t *dc, const frame_t *f, hit_map_t *map)
{
    const mu_area_t shade = mu_rect(CHAT_LEFT, 0, P4_UI_WIDTH - CHAT_LEFT, P4_UI_HEIGHT);
    mu_fill_opa(dc, &shade, MU_RGB(0x414966), 70);
    face(dc, &drawer, 0xf9f9fd, 0xebedf7);
    button(dc, &new_session, body, "+ New session", false, f->sessions == P4_AGENT_SESSIONS);
    map->drawer_max = positive((int)f->sessions * DRAWER_ROW - mu_h(&session_list));
    const int scroll = bounded(f->drawer_scroll, map->drawer_max);
    mu_dc_t clipped = *dc;
    clipped.clip = session_list;
    for (unsigned i = 0; i < f->sessions; ++i) {
        const unsigned slot = f->list[i];
        const mu_area_t row = mu_rect(session_list.x1, session_list.y1 + (int)i * DRAWER_ROW - scroll,
                                      mu_w(&session_list) - 8, DRAWER_ROW - 4);
        if (slot == f->slot) mu_rrect(&clipped, &row, 7, 0xd8e3f9, 0xd8e3f9);
        caption(&clipped, &row, f->titles[slot], body, MU_RGB(0x22223a));
    }
    scrollbar(dc, &session_list, scroll, map->drawer_max, false);
    if (f->sessions == P4_AGENT_SESSIONS) {
        const mu_area_t limit = mu_rect(100, 427, 293, 22);
        caption(dc, &limit, "Session limit reached.", small, MU_RGB(0x585b6e));
    }
}

static const char *turn_status(const frame_t *f, const p4_agent_turn_t *turn)
{
    if (turn->kind == TURN_STATUS) return turn->reply;
    if (turn->kind != TURN_PENDING) return NULL;
    if (f->stopping) return "Stopping...";
    if (turn->files || (view->runs && view->terminal[view->runs - 1].kind == LUA_RUNNING)) return "";
    return f->running ? "Working..." : "Queued...";
}

static void turn_flow(p4_agent_flow_t *f, const p4_agent_turn_t *turn, const frame_t *frame)
{
    const mu_color_t ink = MU_RGB(0x22223a), muted = MU_RGB(0x585b6e);
    p4_agent_plain(f, "You", body, muted, 0);
    p4_agent_plain(f, turn->prompt, body, ink, 0);
    for (unsigned i = 0; i < turn->files; ++i) {
        static const char *const labels[] = { "Writing", "Created", "Updated", "Saved", "Could not write" };
        const p4_agent_file_t *file = &turn->file[i];
        char text[PROBE_PATH_MAX + 44];
        if (file->kind == FILE_WRITING || file->kind == FILE_FAILED) {
            snprintf(text, sizeof(text), "%s %s", labels[file->kind], file->path);
        } else {
            snprintf(text, sizeof(text), "%s %s (%lu B)", labels[file->kind], file->path,
                     (unsigned long)file->bytes);
        }
        p4_agent_plain(f, text, small, muted, 15);
    }
    const char *status = turn_status(frame, turn);
    if (!status) {
        p4_agent_plain(f, "Agent", body, MU_RGB(0x314e99), 0);
        p4_agent_markdown(f, turn->reply);
    } else if (*status) {
        p4_agent_plain(f, status, small, muted, 15);
    }
}

typedef struct { const frame_t *frame; hit_map_t *map; } expose_t;

static int wide_hit(void *context, unsigned id, const mu_area_t *box, int overflow)
{
    expose_t *expose = context;
    hit_map_t *map = expose->map;
    mu_area_t shown;
    if (map->wides < WIDE_HITS && mu_intersect(&shown, box, &map->chat)) {
        map->wide[map->wides++] = (wide_hit_t){shown, id, overflow};
    }
    for (unsigned i = 0; i < WIDE_OFFSETS; ++i) {
        if (expose->frame->offsets[i].id == id) return bounded(expose->frame->offsets[i].offset, overflow);
    }
    return 0;
}

static void draw_chat(const mu_dc_t *dc, const frame_t *f, hit_map_t *map, chat_index_t *next)
{
    const bool pending = view->turns && view->turn[view->turns - 1].kind == TURN_PENDING;
    const bool split = view->split && view->runs;
    const int bottom = f->editor != SUMMARY ? 178 : pending ? 453 : CHAT_BOTTOM;
    map->chat = mu_rect(CHAT_LEFT, CHAT_TOP, right_edge(split) - CHAT_LEFT, bottom - CHAT_TOP);
    mu_dc_t clipped = *dc;
    clipped.clip = map->chat;
    expose_t expose = { f, map };
    p4_agent_flow_t flow = { .body = body, .small = small, .heading = heading, .mono = mono,
                            .mono_small = mono_small, .x = CHAT_LEFT + 7,
                            .width = mu_w(&map->chat) - 20, .wide = wide_hit, .context = &expose };
    chat_index_t index = chat_index;
    int scroll = view->scroll;
    unsigned reading_turn = 0;
    int reading_offset = 0, reading_height = 0;
    if (index.slot == f->slot && index.width != flow.width && index.turns && view->turns &&
        !f->tail && !f->anchor && scroll >= index.top[0]) {
        while (reading_turn + 1 < index.turns && reading_turn + 1 < view->turns &&
               index.top[reading_turn + 1] <= scroll) {
            ++reading_turn;
        }
        reading_height = index.top[reading_turn + 1] - index.top[reading_turn];
        reading_offset = bounded(scroll - index.top[reading_turn], reading_height - 1);
    }
    if (index.slot != f->slot || index.revision != f->revision || index.width != flow.width) {
        index.slot = f->slot;
        index.revision = f->revision;
        index.width = flow.width;
        index.turns = view->turns;
        flow.y = 4;
        for (unsigned i = 0; i < view->turns; ++i) {
            index.top[i] = flow.y;
            turn_flow(&flow, &view->turn[i], f);
            flow.y += 17;
        }
        index.top[view->turns] = flow.y;
    }
    if (reading_height) {
        // The old pixel offset refers to different wrapped lines at the new width.
        const int height = index.top[reading_turn + 1] - index.top[reading_turn];
        scroll = index.top[reading_turn] + (int)((int64_t)reading_offset * height / reading_height);
        map->reflowed = true;
    }
    const int end = index.top[view->turns];
    map->chat_max = positive(end + (pending && !f->stopping ? 36 : 0) - mu_h(&map->chat));
    const int requested = f->tail ? map->chat_max : f->anchor && view->turns ?
        index.top[view->turns - 1] - 4 : scroll;
    map->scroll = bounded(requested, map->chat_max);
    flow.dc = &clipped;
    for (unsigned i = 0; i < view->turns; ++i) {
        if (index.top[i + 1] < map->scroll || index.top[i] >= map->scroll + mu_h(&map->chat)) continue;
        flow.y = CHAT_TOP + index.top[i] - map->scroll;
        flow.turn_id = (i + 1) * ZCLAW_REPLY_BYTES;
        turn_flow(&flow, &view->turn[i], f);
    }
    const int stop_y = CHAT_TOP + end - 9 - map->scroll;
    if (pending && !f->stopping && stop_y <= clipped.clip.y2 && stop_y + 42 > clipped.clip.y1) {
        const mu_area_t control = mu_rect(CHAT_LEFT + 7, stop_y, 78, 42);
        button(&clipped, &control, small, "Stop", false, false);
        mu_intersect(&map->stop, &control, &clipped.clip);
    }
    scrollbar(dc, &map->chat, map->scroll, map->chat_max, false);
    *next = index;
}

static void draw_terminal(const mu_dc_t *dc, const frame_t *f, hit_map_t *map)
{
    if (!view->split || !view->runs) return;
    const int x = TERMINAL_LEFT + f->transition;
    if (x >= P4_UI_WIDTH) return;
    const int end = f->editor == SUMMARY ? 453 : 222;
    const mu_area_t frame = mu_rect(x, CHAT_TOP, CHAT_RIGHT - TERMINAL_LEFT, end - CHAT_TOP);
    mu_rrect(dc, &frame, 11, 0x171d30, 0x171d30);
    mu_rrect_border(dc, &frame, 11, 1, MU_RGB(0x3f4a64));
    const p4_agent_run_t *run = &view->terminal[view->run];
    const mu_area_t content = mu_rect(x + 16, CHAT_TOP + 14, mu_w(&frame) - 32,
                                      mu_h(&frame) - (view->runs > 1 ? 66 : 28));
    const int step = mu_font_line_h(small) + 7;
    char command[PROBE_PATH_MAX + 12];
    snprintf(command, sizeof(command), "$ lua %s", run->path);
    const char *const sections[] = { command, run->output, run->error,
        run->kind == LUA_OK ? "Completed" : run->kind == LUA_FAILED && !*run->error ? "Failed" : "",
        run->truncated ? "Output truncated" : "" };
    const mu_color_t colors[] = { MU_RGB(0xc6deee), MU_RGB(0xb8f0c9), MU_RGB(0xffc6ad),
                                  MU_RGB(0xb4c6df), MU_RGB(0xffd39a) };
    int height = 0, widest = 0;
    for (unsigned i = 0; i < sizeof(sections) / sizeof(*sections); ++i) {
        for (const char *s = sections[i]; *s;) {
            const char *p = strchr(s, '\n');
            const size_t size = p ? (size_t)(p - s) : strlen(s);
            if (i == 1 || i == 2) {
                const int width = p4_agent_mono_width(i == 1 ? mono : mono_small, s, size);
                if (width > widest) widest = width;
            }
            height += step + (i == 1 ? 4 : 0);
            s += size + (p != NULL);
        }
    }
    map->term_xmax = positive(widest - mu_w(&content));
    map->term_ymax = positive(height + (run->kind == LUA_RUNNING ? step : 0) - mu_h(&content));
    map->terminal = content;
    const int dx = bounded(view->terminal_x, map->term_xmax), dy = bounded(view->terminal_y, map->term_ymax);
    mu_dc_t clipped = *dc;
    if (mu_intersect(&clipped.clip, &content, &dc->clip)) {
        int y = content.y1 - dy;
        for (unsigned i = 0; i < sizeof(sections) / sizeof(*sections); ++i) {
            const bool can_scroll_x = i == 1 || i == 2;
            const int top = y > clipped.clip.y1 ? y : clipped.clip.y1;
            for (const char *s = sections[i]; *s && y <= clipped.clip.y2;) {
                const char *p = strchr(s, '\n');
                const size_t size = p ? (size_t)(p - s) : strlen(s);
                p4_agent_mono(&clipped, i == 1 ? mono : mono_small, i == 1 ? body : small,
                               content.x1 - (can_scroll_x ? dx : 0),
                               y, colors[i], s, size);
                y += step + (i == 1 ? 4 : 0);
                s += size + (p != NULL);
            }
            const int bottom = y < clipped.clip.y2 + 1 ? y : clipped.clip.y2 + 1;
            if (can_scroll_x && dx < map->term_xmax && bottom > top) {
                const mu_area_t edge = mu_rect(content.x2 - 9, top, 10, bottom - top);
                mu_fill_hgrad(&clipped, &edge, 0x171d30, 0x4b5c79);
            }
        }
        if (run->kind == LUA_RUNNING && f->cursor) {
            const mu_area_t caret = mu_rect(content.x1, y + 4, 9, 16);
            mu_fill(&clipped, &caret, MU_RGB(0xb8f0c9));
        }
        scrollbar(&clipped, &content, dy, map->term_ymax, true);
    }
    if (view->runs > 1) {
        const int y = end - 45;
        if (view->run) {
            map->older = mu_rect(x + 16, y, 78, 36);
            button(dc, &map->older, small, "Older", false, false);
        }
        if (view->run + 1 < view->runs) {
            map->newer = mu_rect(x + 174, y, 78, 36);
            button(dc, &map->newer, small, "Newer", false, false);
        }
        char count[44];
        snprintf(count, sizeof(count), "%lu / %lu",
                 (unsigned long)(view->omitted_runs + view->run + 1),
                 (unsigned long)(view->omitted_runs + view->runs));
        mu_draw_text(dc, x + 103, y + 8, small, MU_RGB(0xb4c6df), count);
    }
}

static void draw_input(const mu_dc_t *dc, const frame_t *f, hit_map_t *map, const char *draft,
                       bool split, bool keyboard)
{
    const bool editing = f->editor != SUMMARY;
    const int y = editing ? 189 : 417;
    const int width = right_edge(split) - CHAT_LEFT;
    map->input = mu_rect(CHAT_LEFT, y, width - 100, 39);
    map->send = mu_rect(CHAT_LEFT + width - 88, y, 88, 39);
    if (!editing) {
        const mu_area_t glass = mu_rect(CHAT_LEFT - 8, y - 8, width + 16, 55);
        face(dc, &glass, 0xfdfdff, 0xf4f5fc);
    }
    if (f->editor == KANA) {
        p4_kana_keyboard_draw(&f->kana, dc, &map->input);
    } else {
        p4_text_entry_draw_text(dc, &map->input, body, draft, editing);
        if (!editing && !*draft) caption(dc, &map->input, "Message", body, MU_RGB(0x64748b));
        if (editing && keyboard) p4_ascii_draw(dc, roman, f->layout, kana_available);
    }
    const bool empty = f->editor == KANA ? !f->kana.input.text_bytes && !f->kana.input.pre_bytes :
        !*draft;
    button(dc, &map->send, roman, "Send", true, empty);
}

void p4_agent_draw(uint16_t *pixels)
{
    const mu_area_t screen = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    const mu_dc_t dc = { .buf = pixels, .buf_area = screen, .clip = screen };
    mu_fill_vgrad(&dc, &screen, 0xf9f9fd, 0xdfe3f0);
    if (!slots) {
        mu_draw_text(&dc, CHAT_LEFT, CHAT_TOP, roman, MU_RGB(0x585b6e), "Agent needs more memory.");
        icon(&dc, &back, ICON_BACK, false);
        return;
    }
    static frame_t f;
    snapshot(&f, esp_timer_get_time());
    if (f.fit_reply && view->split && view->turns) {
        p4_agent_flow_t length = { .body = body, .small = small, .heading = heading,
                                  .mono = mono, .mono_small = mono_small,
                                  .width = SPLIT_RIGHT - CHAT_LEFT - 20 };
        p4_agent_markdown(&length, view->turn[view->turns - 1].reply);
        enter();
        slot_t *slot = &slots[f.slot];
        if (slot->revision == f.revision && slot->fit_reply) {
            slot->fit_reply = false;
            if (length.y > CHAT_BOTTOM - CHAT_TOP) {
                slot->data.split = view->split = false;
                dirty(slot, 0);
            }
        }
        leave();
    }
    hit_map_t map = { .slot = f.slot };
    chat_index_t next;
    draw_chat(&dc, &f, &map, &next);
    draw_terminal(&dc, &f, &map);
    if (*f.notice || f.storage_error) {
        const char *message = *f.notice ? f.notice : "Session storage unavailable.";
        const mu_area_t status = mu_rect(CHAT_LEFT + 8, 383, 600, 25);
        caption(&dc, &status, message, small, MU_RGB(0x8a4e13));
    }
    if (f.drawer) draw_drawer(&dc, &f, &map);
    else {
        if (!view->turns || view->turn[view->turns - 1].kind != TURN_PENDING) {
            draw_input(&dc, &f, &map, view->draft, view->split && view->runs, true);
        }
        if (view->runs) icon(&dc, &pane, ICON_SPLIT, view->split);
    }
    icon(&dc, &back, ICON_BACK, false);
    if (f.editor == SUMMARY) icon(&dc, &menu, ICON_MENU, f.drawer);
    enter();
    if (f.slot == selected && slots[selected].revision == f.revision &&
        slots[selected].data.scroll == view->scroll && slots[selected].data.split == view->split &&
        f.editor == editor && f.drawer == drawer_open) {
        hits = map;
        chat_index = next;
        if (slots[selected].tail) {
            slots[selected].data.scroll = map.scroll;
            slots[selected].anchor = slots[selected].tail = false;
        } else if (map.reflowed) {
            slots[selected].data.scroll = map.scroll;
            if (!slots[selected].dirty) dirty(&slots[selected], 750);
        }
    }
    leave();
}

void p4_agent_open(void)
{
    enter();
    editor = SUMMARY;
    drawer_open = false;
    gesture.down = gesture.kana = false;
    opened = true;
    leave();
    panel_ui_show(p4_agent_draw);
}

static bool refresh_region(uint16_t *pixels)
{
    enter();
    const bool active = opened;
    leave();
    if (active) p4_agent_draw(pixels);
    return active;
}

static bool update_chat(uint16_t *pixels, panel_ui_rect_t *rect)
{
    *rect = (panel_ui_rect_t){ CHAT_LEFT, CHAT_TOP, CHAT_RIGHT - CHAT_LEFT, 453 - CHAT_TOP };
    return refresh_region(pixels);
}

static bool update_drawer(uint16_t *pixels, panel_ui_rect_t *rect)
{
    *rect = (panel_ui_rect_t){ CHAT_LEFT, session_list.y1, mu_w(&drawer), mu_h(&session_list) };
    return refresh_region(pixels);
}

static bool update_terminal(uint16_t *pixels, panel_ui_rect_t *rect)
{
    *rect = (panel_ui_rect_t){ TERMINAL_LEFT, CHAT_TOP, P4_UI_WIDTH - TERMINAL_LEFT, 453 - CHAT_TOP };
    return refresh_region(pixels);
}

static bool redraw_editor(uint16_t *pixels, panel_ui_rect_t *rect, bool keyboard)
{
    // Avoid copying transcript and log buffers on each keystroke.
    static frame_t f;
    char draft[ZCLAW_PROMPT_BYTES];
    enter();
    if (!opened || editor == SUMMARY || (editor == KANA && !keyboard)) {
        leave();
        return false;
    }
    f.editor = editor;
    f.layout = layout;
    if (editor == KANA) f.kana = kana;
    const p4_agent_session_t *session = &slots[selected].data;
    memcpy(draft, session->draft, sizeof(draft));
    const bool split = session->split && session->runs;
    leave();

    const mu_area_t screen = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    const mu_area_t field_rows = mu_rect(CHAT_LEFT - 3, 187, right_edge(split) - CHAT_LEFT + 6, 43);
    const mu_area_t key_rows = mu_rect(0, 227, P4_UI_WIDTH, P4_UI_HEIGHT - 227);
    mu_dc_t dc = { .buf = pixels, .buf_area = screen, .clip = field_rows };
    mu_fill_vgrad(&dc, &screen, 0xf9f9fd, 0xdfe3f0);
    if (keyboard) {
        dc.clip = key_rows;
        mu_fill_vgrad(&dc, &screen, 0xf9f9fd, 0xdfe3f0);
        dc.clip = mu_rect(0, field_rows.y1, P4_UI_WIDTH, P4_UI_HEIGHT - field_rows.y1);
    }
    hit_map_t unused = {0};
    draw_input(&dc, &f, &unused, draft, split, keyboard);
    *rect = (panel_ui_rect_t){ dc.clip.x1, dc.clip.y1, mu_w(&dc.clip), mu_h(&dc.clip) };
    return true;
}

static bool update_editor_text(uint16_t *pixels, panel_ui_rect_t *rect)
{
    return redraw_editor(pixels, rect, false);
}

static bool update_editor_keys(uint16_t *pixels, panel_ui_rect_t *rect)
{
    return redraw_editor(pixels, rect, true);
}

static void activate(unsigned slot)
{
    selected = slot;
    slot_t *now = &slots[slot];
    now->data.activity = ++activity;
    dirty(now, 0);
    memset(offsets, 0, sizeof(offsets));
    drawer_open = false;
    reveal_at = 0;
    hits.slot = P4_AGENT_SESSIONS;
    *notice = 0;
}

static bool drawer_tap(int x, int y)
{
    if (inside(&new_session, x, y)) {
        for (unsigned i = 0; i < P4_AGENT_SESSIONS; ++i) {
            if (!slots[i].data.activity) {
                activate(i);
                return true;
            }
        }
        strcpy(notice, "Session limit reached.");
        return true;
    }
    if (inside(&session_list, x, y)) {
        unsigned list[P4_AGENT_SESSIONS], count = 0;
        for (unsigned i = 0; i < P4_AGENT_SESSIONS; ++i) {
            if (!slots[i].data.activity) continue;
            unsigned at = count++;
            while (at && slots[list[at - 1]].data.activity < slots[i].data.activity) {
                list[at] = list[at - 1];
                --at;
            }
            list[at] = i;
        }
        const unsigned row = (unsigned)(y - session_list.y1 + drawer_scroll) / DRAWER_ROW;
        if (row < count) activate(list[row]);
    } else if (!inside(&drawer, x, y)) {
        drawer_open = false;
    }
    return true;
}

static void commit_kana(slot_t *slot)
{
    if (editor != KANA) return;
    sc_kb_commit(&kana.input);
    copy_utf8(slot->data.draft, sizeof(slot->data.draft), kana.input.text);
}

static void queue_message(slot_t *slot)
{
    commit_kana(slot);
    p4_agent_session_t *s = &slot->data;
    if (!*s->draft || slot->running || slot->queue) return;
    if (s->turns == P4_AGENT_TURNS) {
        strcpy(notice, "Session is full. Start a new session.");
        return;
    }
    p4_agent_turn_t *turn = &s->turn[s->turns++];
    memset(turn, 0, sizeof(*turn));
    strcpy(turn->prompt, s->draft);
    *s->draft = 0;
    slot->queue = ++order;
    slot->anchor = true;
    slot->tail = false;
    slot->stop = false;
    slot->fit_reply = false;
    *notice = 0;
    editor = SUMMARY;
    changed(slot);
}

static bool ascii_key(slot_t *slot, int x, int y)
{
    char *draft = slot->data.draft;
    size_t used = strlen(draft);
    const int code = p4_ascii_hit(layout, kana_available, x, y);
    switch (code) {
    case 0: return false;
    case P4_ASCII_KANA:
        p4_kana_keyboard_start(&kana, draft);
        editor = KANA;
        return true;
    case P4_ASCII_SHIFT:
        layout = layout == P4_ASCII_UPPER ? P4_ASCII_LOWER : P4_ASCII_UPPER;
        return true;
    case P4_ASCII_SYMBOL:
        layout = layout == P4_ASCII_SYMBOLS ? P4_ASCII_LOWER : P4_ASCII_SYMBOLS;
        return true;
    case P4_ASCII_DELETE:
        if (!used) return false;
        do { --used; } while (used && ((unsigned char)draft[used] & 0xc0) == 0x80);
        draft[used] = 0;
        break;
    default: {
        size_t chars = 0;
        for (size_t i = 0; i < used; i += sc_kb_utf8_len(draft[i])) ++chars;
        if (used < sizeof(slot->data.draft) - 1 && chars < SC_KB_TEXT_MAX) {
            draft[used++] = code == P4_ASCII_SPACE ? ' ' : (char)code;
            draft[used] = 0;
        }
        break;
    }
    }
    return true;
}

static bool tap(slot_t *slot, int x, int y, bool *closed)
{
    if (inside(&back, x, y)) {
        if (drawer_open) drawer_open = false;
        else if (editor == SUMMARY) {
            if (slot->dirty) dirty(slot, 0);
            opened = false;
            *closed = true;
        } else {
            commit_kana(slot);
            editor = SUMMARY;
        }
        return true;
    }
    if (editor == SUMMARY && inside(&menu, x, y)) {
        drawer_open = !drawer_open;
        drawer_scroll = 0;
        *notice = 0;
        return true;
    }
    if (drawer_open) return drawer_tap(x, y);
    if (slot->data.runs && inside(&pane, x, y)) {
        slot->data.split = !slot->data.split;
        slot->fit_reply = false;
        reveal_at = slot->data.split ? esp_timer_get_time() : 0;
        dirty(slot, 750);
        return true;
    }
    if (hits.slot == selected) {
        if (inside(&hits.send, x, y)) {
            queue_message(slot);
            return true;
        }
        if (editor == SUMMARY && inside(&hits.input, x, y) && !slot->queue && !slot->running) {
            slot->tail = hits.scroll >= hits.chat_max;
            editor = ABC;
            return true;
        }
        if (inside(&hits.stop, x, y)) {
            if (slot->running) slot->stop = true;
            else if (slot->queue) {
                slot->queue = 0;
                p4_agent_turn_t *turn = &slot->data.turn[slot->data.turns - 1];
                turn->kind = TURN_STATUS;
                strcpy(turn->reply, "Stopped.");
            }
            changed(slot);
            return true;
        }
        if (inside(&hits.older, x, y) || inside(&hits.newer, x, y)) {
            const int step = inside(&hits.older, x, y) ? -1 : 1;
            slot->data.run = bounded((int)slot->data.run + step, slot->data.runs - 1);
            slot->data.terminal_x = slot->data.terminal_y = 0;
            dirty(slot, 750);
            return true;
        }
    }
    return editor == ABC && ascii_key(slot, x, y);
}

static horizontal_t *offset_for(unsigned id)
{
    for (unsigned i = 0; i < WIDE_OFFSETS; ++i) if (offsets[i].id == id) return &offsets[i];
    horizontal_t *new = &offsets[offset_next++ % WIDE_OFFSETS];
    *new = (horizontal_t){ .id = id };
    return new;
}

static void gesture_axis(slot_t *slot, int dx, int dy)
{
    const int x = gesture.x, y = gesture.y;
    const bool horizontal = abs(dx) > abs(dy);
    gesture.kind = GESTURE_IGNORE;
    if (drawer_open) {
        if (inside(&session_list, x, y) && !horizontal) {
            gesture.kind = GESTURE_LIST;
            gesture.start = drawer_scroll;
            gesture.limit = hits.drawer_max;
        }
        return;
    }
    if (inside(&hits.terminal, x, y)) {
        gesture.kind = horizontal ? GESTURE_TERM_X : GESTURE_TERM_Y;
        gesture.start = horizontal ? slot->data.terminal_x : slot->data.terminal_y;
        gesture.limit = horizontal ? hits.term_xmax : hits.term_ymax;
        return;
    }
    if (!inside(&hits.chat, x, y)) return;
    if (!horizontal) {
        gesture.kind = GESTURE_CHAT;
        gesture.start = hits.scroll;
        gesture.limit = hits.chat_max;
        slot->tail = slot->anchor = false;
    } else {
        for (unsigned i = 0; i < hits.wides; ++i) {
            if (inside(&hits.wide[i].box, x, y)) {
                gesture.kind = GESTURE_BLOCK;
                gesture.id = hits.wide[i].id;
                gesture.start = offset_for(gesture.id)->offset;
                gesture.limit = hits.wide[i].limit;
                break;
            }
        }
    }
}

static bool drag(slot_t *slot, int dx, int dy)
{
    if (gesture.kind == GESTURE_TAP) {
        if (abs(dx) + abs(dy) < 12) return false;
        gesture_axis(slot, dx, dy);
    }
    int32_t *position;
    switch (gesture.kind) {
    case GESTURE_CHAT: position = &slot->data.scroll; break;
    case GESTURE_TERM_X: position = &slot->data.terminal_x; break;
    case GESTURE_TERM_Y: position = &slot->data.terminal_y; break;
    case GESTURE_BLOCK: position = &offset_for(gesture.id)->offset; break;
    case GESTURE_LIST: position = &drawer_scroll; break;
    default: return false;
    }
    const bool horizontal = gesture.kind == GESTURE_TERM_X || gesture.kind == GESTURE_BLOCK;
    const int next = bounded(gesture.start - (horizontal ? dx : dy), gesture.limit);
    if (*position == next) return false;
    *position = next;
    if (gesture.kind != GESTURE_BLOCK && gesture.kind != GESTURE_LIST) dirty(slot, 750);
    return true;
}

bool p4_agent_touch(int x, int y, bool pressed)
{
    if (!slots) return !pressed && inside(&back, x, y);
    bool closed = false, redraw = false;
    panel_ui_update_fn partial = NULL;
    enter();
    slot_t *slot = &slots[selected];
    const editor_t previous_editor = editor;
    const p4_ascii_layout_t previous_layout = layout;
    if (pressed && !gesture.down) {
        gesture.x = x;
        gesture.y = y;
        gesture.kind = GESTURE_TAP;
        gesture.kana = editor == KANA && p4_kana_keyboard_hit(x, y);
        gesture.backspace = editor == ABC && p4_ascii_hit(layout, kana_available, x, y) == P4_ASCII_DELETE;
        if (gesture.backspace) p4_key_repeat_start(&gesture.repeat, esp_timer_get_time());
    }
    if (gesture.kana) {
        const p4_kana_action_t action = p4_kana_keyboard_touch(&kana, x, y, pressed, esp_timer_get_time(),
                                                              sizeof(slot->data.draft) - 1);
        if (action == P4_KANA_ABC) {
            commit_kana(slot);
            editor = ABC;
        } else if (action == P4_KANA_REDRAW) {
            copy_utf8(slot->data.draft, sizeof(slot->data.draft), kana.input.text);
        }
        redraw = action != P4_KANA_IDLE;
        gesture.kana = pressed;
    } else if (gesture.backspace) {
        const bool erase = pressed ?
            p4_key_repeat_tick(&gesture.repeat, p4_ascii_hit(layout, kana_available, x, y) == P4_ASCII_DELETE,
                               esp_timer_get_time()) : p4_key_repeat_release(&gesture.repeat);
        if (erase) redraw = ascii_key(slot, gesture.x, gesture.y);
        gesture.backspace = pressed;
    } else if (pressed && gesture.down && hits.slot == selected) {
        redraw = drag(slot, x - gesture.x, y - gesture.y);
        switch (gesture.kind) {
        case GESTURE_CHAT:
        case GESTURE_BLOCK: partial = update_chat; break;
        case GESTURE_LIST: partial = update_drawer; break;
        case GESTURE_TERM_X:
        case GESTURE_TERM_Y: partial = update_terminal; break;
        default: break;
        }
    } else if (!pressed && gesture.down && gesture.kind == GESTURE_TAP) {
        redraw = tap(slot, gesture.x, gesture.y, &closed);
    }
    gesture.down = pressed;
    if (redraw && !partial && editor != SUMMARY && previous_editor != SUMMARY) {
        partial = editor == ABC && previous_editor == ABC && layout == previous_layout ?
            update_editor_text : update_editor_keys;
    }
    const bool dispatch = !pressed && (slot->queue || closed);
    leave();
    if (redraw && !closed) {
        if (partial) panel_ui_update(partial);
        else panel_ui_show(p4_agent_draw);
    }
    if (dispatch) p4_agent_service();
    return closed;
}

static bool continue_turn(void *context)
{
    const slot_t *slot = context;
    enter();
    const bool go = !slot->stop;
    leave();
    return go;
}

static const char *json_string(const cJSON *object, const char *name)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(value) ? value->valuestring : "";
}

static void file_event(p4_agent_turn_t *turn, const char *path, bool finished, int error, const cJSON *result)
{
    if (!finished && turn->files < P4_AGENT_FILES) {
        p4_agent_file_t *entry = &turn->file[turn->files++];
        *entry = (p4_agent_file_t){ .kind = FILE_WRITING };
        copy_utf8(entry->path, sizeof(entry->path), path);
    } else if (finished && turn->files) {
        p4_agent_file_t *entry = &turn->file[turn->files - 1];
        if (entry->kind != FILE_WRITING) return;
        const cJSON *created = cJSON_GetObjectItemCaseSensitive(result, "created");
        const cJSON *bytes = cJSON_GetObjectItemCaseSensitive(result, "bytes_written");
        entry->kind = error ? FILE_FAILED : !cJSON_IsBool(created) ? FILE_SAVED :
            cJSON_IsTrue(created) ? FILE_CREATED : FILE_UPDATED;
        entry->bytes = cJSON_IsNumber(bytes) && bytes->valuedouble >= 0 && bytes->valuedouble <= UINT32_MAX ?
                       (uint32_t)bytes->valuedouble : 0;
    }
}

static void lua_event(slot_t *slot, const char *path, bool finished, int error, const cJSON *result)
{
    p4_agent_session_t *s = &slot->data;
    if (!finished) {
        if (s->runs == P4_AGENT_RUNS) {
            memmove(s->terminal, s->terminal + 1, (P4_AGENT_RUNS - 1) * sizeof(*s->terminal));
            --s->runs;
            ++s->omitted_runs;
        }
        s->run = s->runs++;
        p4_agent_run_t *run = &s->terminal[s->run];
        memset(run, 0, sizeof(*run));
        copy_utf8(run->path, sizeof(run->path), path);
        s->split = true;
        s->terminal_x = s->terminal_y = 0;
        if (slot == &slots[selected] && opened) reveal_at = esp_timer_get_time();
    } else if (s->runs) {
        p4_agent_run_t *run = &s->terminal[s->runs - 1];
        if (error) {
            run->kind = LUA_FAILED;
            snprintf(run->error, sizeof(run->error), "Lua could not start (%d).", error);
        } else {
            run->kind = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "ok")) ? LUA_OK : LUA_FAILED;
            run->truncated = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "truncated"));
            copy_utf8(run->output, sizeof(run->output), json_string(result, "stdout"));
            copy_utf8(run->error, sizeof(run->error), json_string(result, "error"));
        }
    }
}

static void tool_event(void *context, const char *name, const cJSON *arguments,
                       bool finished, int error, const cJSON *result)
{
    slot_t *slot = context;
    const bool file = !strcmp(name, "write_file") || !strcmp(name, "edit_file");
    const bool lua = !strcmp(name, "run_lua");
    if (!file && !lua) return;
    const char *path = json_string(arguments, "path");
    enter();
    if (file) file_event(&slot->data.turn[slot->data.turns - 1], path, finished, error, result);
    else lua_event(slot, path, finished, error, result);
    changed(slot);
    const bool active = opened && slot == &slots[selected];
    leave();
    if (active) p4_launcher_agent_redraw();
}

static const char *error_text(int error)
{
    switch (error) {
    case ECANCELED: return "Stopped.";
#ifdef GUITION_NO_C6
    case ENOTCONN: return "Model requests require a network connection.";
#else
    case ENOTCONN: return "C6 unavailable. Use Check in Wi-Fi settings to retry.";
#endif
    case EACCES: return "The provider rejected the API key or model.";
    case EAGAIN: return "The provider rate limit was reached. Try again later.";
    case ELOOP: return "The Agent reached its tool-call limit.";
    case EFBIG: return "The model response exceeded the configured limit.";
    case EPROTO: return "The provider returned an error or invalid response.";
    case ENOMEM: return "The Agent ran out of memory.";
    default: return "Could not finish the request. Check Wi-Fi, tailnet, and the provider URL.";
    }
}

static bool seed_history(zclaw_session_t *history, const p4_agent_session_t *s)
{
    unsigned first = s->turns - 1, count = 0;
    while (first && count < ZCLAW_HISTORY_TURNS) {
        --first;
        if (s->turn[first].kind == TURN_REPLY) ++count;
    }
    for (unsigned i = first; i + 1 < s->turns; ++i) {
        if (s->turn[i].kind != TURN_REPLY) continue;
        const size_t at = history->count++;
        history->turns[at].user = strdup(s->turn[i].prompt);
        history->turns[at].assistant = strdup(s->turn[i].reply);
        if (!history->turns[at].user || !history->turns[at].assistant) return false;
    }
    return true;
}

static void run_turn(slot_t *slot)
{
    char *reply = malloc(ZCLAW_REPLY_BYTES);
    zclaw_session_t history = {0};
    const char *message = p4_agent_runtime_init();
    p4_agent_turn_t *turn = &slot->data.turn[slot->data.turns - 1];
    bool system = true;
    if (!message) {
        const int error = reply && seed_history(&history, &slot->data) ?
            p4_agent_runtime_turn(&history, turn->prompt, reply, ZCLAW_REPLY_BYTES, continue_turn, tool_event, slot) :
            ENOMEM;
        message = error ? error_text(error) : reply;
        system = error != 0;
    }
    zclaw_session_reset(&history);
    enter();
    if (slot->stop) {
        system = true;
        message = "Stopped.";
    }
    copy_utf8(turn->reply, sizeof(turn->reply), message);
    turn->kind = system ? TURN_STATUS : TURN_REPLY;
    slot->fit_reply = !system && slot->data.split;
    slot->running = slot->stop = false;
    changed(slot);
    leave();
    free(reply);
}

static int pending_save(int64_t now)
{
    for (int i = 0; storage_available && i < P4_AGENT_SESSIONS; ++i) {
        if (slots[i].dirty && slots[i].save_after <= now) return i;
    }
    return -1;
}

static void agent_worker(void *unused)
{
    (void)unused;
    for (;;) {
        slot_t *job = NULL;
        enter();
        for (unsigned i = 0; i < P4_AGENT_SESSIONS; ++i) {
            if (slots[i].queue && (!job || slots[i].queue < job->queue)) job = &slots[i];
        }
        if (job) {
            job->queue = 0;
            job->running = true;
            ++job->revision;
        }
        const int save = storage_available && job && job->dirty ?
            (int)(job - slots) : pending_save(esp_timer_get_time());
        if (save >= 0) {
            *io = slots[save].data;
            // The record keeps this field for compatibility with existing sessions.
            memset(io->draft, 0, sizeof(io->draft));
            slots[save].dirty = false;
        } else if (!job) {
            worker = false;
            leave();
            break;
        }
        leave();
        if (save >= 0) {
            const int error = p4_agent_store_write((unsigned)save, io);
            enter();
            const bool redraw = storage_error != (error != 0);
            storage_error = error != 0;
            leave();
            if (redraw) p4_launcher_agent_redraw();
        }
        if (job) {
            p4_launcher_agent_redraw();
            run_turn(job);
            p4_launcher_agent_redraw();
        }
    }
    vTaskDelete(NULL);
}

bool p4_agent_turn_pending(void)
{
    if (!slots) return false;
    enter();
    bool pending = false;
    for (unsigned i = 0; i < P4_AGENT_SESSIONS && !pending; ++i) {
        pending = slots[i].queue || slots[i].running;
    }
    leave();
    return pending;
}

void p4_agent_service(void)
{
    if (!slots) return;
    const int64_t now = esp_timer_get_time();
    enter();
    bool start = pending_save(now) >= 0;
    for (unsigned i = 0; !start && i < P4_AGENT_SESSIONS; ++i) start = slots[i].queue != 0;
    start = start && !worker;
    if (start) worker = true;
    p4_agent_session_t *s = &slots[selected].data;
    const bool run = s->split && s->runs && s->terminal[s->run].kind == LUA_RUNNING;
    const bool reveal = reveal_at && now < reveal_at + 180000;
    const bool animate = opened && (run || reveal) && now - cursor_at >= (reveal ? 40000 : 500000);
    if (animate) cursor_at = now;
    leave();
    if (start && xTaskCreate(agent_worker, "agent", 12288, NULL, 3, NULL) != pdPASS) {
        enter();
        worker = false;
        for (unsigned i = 0; i < P4_AGENT_SESSIONS; ++i) {
            slot_t *slot = &slots[i];
            if (slot->queue) {
                p4_agent_turn_t *turn = &slot->data.turn[slot->data.turns - 1];
                turn->kind = TURN_STATUS;
                strcpy(turn->reply, "Could not start the Agent task.");
                slot->queue = 0;
                changed(slot);
            }
            if (slot->dirty) slot->save_after = now + 1000000;
        }
        leave();
        p4_launcher_agent_redraw();
    } else if (animate) {
        panel_ui_update(update_terminal);
    }
}
