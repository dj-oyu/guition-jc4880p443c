#include "p4_svg_draw.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_panel.h"

/* The changed rectangles do not overlap, so any part of them can be drawn by
 * either core. They are cut into pieces of about the same area, and each core
 * takes the next piece when it is done with one. */
enum {
    RECTS = 8,
    PIECES = 32,
    SHARE = 16,          /* pieces for the whole area, when large enough */
    PIECE_AREA = 5000,   /* pixels; below this, cutting costs more than it saves */
    ROWS = 16,
    HELP_STACK = 12 * 1024, /* filters and masks nest: up to about 10 KB */
    HELP_PRIORITY = 3,   /* below the receiver (4): the panel task (5) keeps the other core busy */
};

static const char *const tag = "svg_draw";
static svg_renderer_ctx_t *job;
static svg_rect_t pieces[PIECES];
static size_t piece_count;
static _Atomic size_t next_piece;
static _Atomic bool failed;
static svg_render_scratch_t *scratch[2];
static SemaphoreHandle_t start, done;

#ifdef GUITION_SIGNAGE_BENCH
unsigned p4_svg_draw_stack[2]; /* bytes never used, of the caller and the helper */
p4_svg_draw_bench_t p4_svg_draw_bench;
#define TIMED(field, work) do { const int64_t timed = esp_timer_get_time(); work; \
    p4_svg_draw_bench.field += (unsigned)(esp_timer_get_time() - timed); } while (0)
#else
#define TIMED(field, work) do { work; } while (0)
#endif

static void draw_pieces(svg_render_scratch_t *own)
{
    for (size_t i; (i = atomic_fetch_add(&next_piece, 1)) < piece_count;) {
        TIMED(blocked[own != scratch[0]], panel_ui_wait_rows(pieces[i].y, pieces[i].h));
        if (!svg_renderer_render_rect(job, own, pieces[i])) {
            atomic_store(&failed, true);
        }
    }
}

static void help(void *context)
{
    (void)context;
    for (;;) {
        xSemaphoreTake(start, portMAX_DELAY);
        TIMED(help, draw_pieces(scratch[1]));
#ifdef GUITION_SIGNAGE_BENCH
        p4_svg_draw_stack[1] = uxTaskGetStackHighWaterMark(NULL);
#endif
        xSemaphoreGive(done);
    }
}

static svg_render_scratch_t *allocate(void)
{
    /* Internal memory is faster, but the other screens need some too. */
    const size_t size = sizeof(svg_render_scratch_t), keep = 80 * 1024;
    const bool internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > size + keep;
    svg_render_scratch_t *memory = internal ? heap_caps_calloc(1, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    ESP_LOGI(tag, "scratch %u bytes, %s; %u internal bytes left", (unsigned)size,
             memory ? "internal" : "PSRAM", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return memory ? memory : heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM);
}

static bool two_cores(void)
{
    static bool tried, ready;
    if (!tried) {
        tried = true;
        scratch[0] = allocate();
        scratch[1] = allocate();
        start = xSemaphoreCreateBinary();
        done = xSemaphoreCreateBinary();
        ready = scratch[1] && start && done &&
                xTaskCreatePinnedToCore(help, "svg_draw", HELP_STACK, NULL, HELP_PRIORITY, NULL, 0) == pdPASS;
    }
    return ready;
}

void p4_svg_draw_prepare(svg_renderer_ctx_t *renderer)
{
    /* Blurred pictures. The library makes them smaller when they do not fit. */
    enum { FILTER_BYTES = 4 * 1024 * 1024 };
    two_cores();
    void *const memory = heap_caps_aligned_alloc(64, FILTER_BYTES, MALLOC_CAP_SPIRAM);
    if (memory) {
        svg_renderer_set_filter_memory(renderer, memory, FILTER_BYTES, scratch[0]);
    }
    /* The part behind the first moving thing is kept as a picture and copied. */
    const size_t still_bytes = svg_renderer_still_bytes(renderer);
    void *const still = heap_caps_aligned_alloc(64, still_bytes, MALLOC_CAP_SPIRAM);
    if (still && !svg_renderer_set_still_memory(renderer, still, still_bytes)) {
        heap_caps_free(still);
    }
    /* Shapes that are drawn again and again (wobbling lines above all) keep the area they cover. */
    enum { SHAPE_BYTES = 1024 * 1024 };
    void *const shapes = heap_caps_aligned_alloc(64, SHAPE_BYTES, MALLOC_CAP_SPIRAM);
    if (shapes && !svg_renderer_set_shape_memory(renderer, shapes, SHAPE_BYTES)) {
        heap_caps_free(shapes);
    }
    ESP_LOGI(tag, "filter memory: %s, still picture: %s, shapes: %s; %u PSRAM bytes left", memory ? "4 MB" : "none",
             still ? "yes" : "no", shapes ? "1 MB" : "none",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

bool p4_svg_draw_changes(svg_renderer_ctx_t *renderer, svg_rect_t *changed)
{
    svg_rect_t rects[RECTS];
    size_t count;
    memset(changed, 0, sizeof(*changed));
    bool begun;
    TIMED(begin, begun = svg_renderer_begin_changes(renderer, 0, rects, RECTS, &count));
    if (!begun) {
        return false;
    }
    if (!count) {
        return true;
    }
    unsigned area = 0, left = UINT16_MAX, top = UINT16_MAX, right = 0, bottom = 0;
    for (size_t i = 0; i < count; ++i) {
        const svg_rect_t r = rects[i];
        area += (unsigned)r.w * r.h;
        left = r.x < left ? r.x : left;
        top = r.y < top ? r.y : top;
        right = r.x + r.w > right ? r.x + r.w : right;
        bottom = r.y + r.h > bottom ? r.y + r.h : bottom;
    }
    *changed = (svg_rect_t){ left, top, right - left, bottom - top };

    const bool both = two_cores() && area > PIECE_AREA;
    const unsigned share = area / SHARE > PIECE_AREA ? area / SHARE : PIECE_AREA;
    piece_count = 0;
    for (size_t i = 0; i < count; ++i) {
        svg_rect_t r = rects[i];
        const size_t others = count - i - 1; /* each needs one piece at least */
        while (both && (unsigned)r.w * r.h > share + share / 2 && piece_count + others + 1 < PIECES) {
            unsigned rows = share / r.w;
            rows = rows < ROWS ? ROWS : (rows + ROWS - 1) / ROWS * ROWS;
            if (rows >= r.h) {
                break;
            }
            pieces[piece_count++] = (svg_rect_t){ r.x, r.y, r.w, rows };
            r.y += rows;
            r.h -= rows;
        }
        pieces[piece_count++] = r;
    }

    job = renderer;
    atomic_store(&failed, false);
    atomic_store(&next_piece, 0);
    if (both) {
        xSemaphoreGive(start);
    }
    TIMED(own, draw_pieces(scratch[0]));
#ifdef GUITION_SIGNAGE_BENCH
    p4_svg_draw_stack[0] = uxTaskGetStackHighWaterMark(NULL);
#endif
    if (both) {
        TIMED(wait, xSemaphoreTake(done, portMAX_DELAY));
    }
    if (atomic_load(&failed)) {
        svg_renderer_invalidate(renderer);
        return false;
    }
    return true;
}
