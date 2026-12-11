#include "p4_video_hud.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mu.h"
#include "mu_debug.h"
#include "p4_panel.h"
#include "p4_launcher.h"
#include "p4_rss.h"
#include "p4_standby.h"
#include "p4_touch.h"

enum {
    HUD_TILE_CAPACITY = 192,
    HUD_FONT_PX = 24,
    HUD_PADDING = 8,
    HUD_MARGIN = 8,
    HUD_DRAG_THRESHOLD = 7,
};

typedef struct {
    int x;
    int y;
} hud_point_t;

typedef struct {
    panel_video_view_t view;
    hud_point_t origin;
    int width;
    int height;
} hud_placement_t;

typedef struct {
    p4_touch_sample_t down;
    hud_placement_t placement;
    bool grabbed;
    bool moved;
} hud_gesture_t;

extern const uint8_t hud_font_start[] asm("_binary_hud_sans_ttf_start");
extern const uint8_t hud_font_end[] asm("_binary_hud_sans_ttf_end");

static mu_font_t hud_font;
static uint16_t *tile;
static unsigned tile_width;
static unsigned tile_height;
static unsigned line_height;

static _Atomic uint32_t total_jpeg_bytes;
static _Atomic uint32_t megabits_tenths;
static _Atomic uint32_t fps_tenths;
static _Atomic bool visible;
static portMUX_TYPE placement_lock = portMUX_INITIALIZER_UNLOCKED;
static hud_point_t requested_origin = { HUD_MARGIN, HUD_MARGIN };
static hud_placement_t drawn;

void p4_video_hud_set_visible(bool show)
{
    atomic_store_explicit(&visible, show, memory_order_relaxed);
}

void p4_video_hud_received(size_t jpeg_bytes)
{
    atomic_fetch_add_explicit(&total_jpeg_bytes, jpeg_bytes, memory_order_relaxed);
}

/* This tile is rebuilt only when the displayed numbers change. The panel task
 * owns it and copies its rows into the decoded frame before the PPA rotates it. */
static void update_tile(uint32_t mbps, uint32_t fps)
{
    char bandwidth[24];
    char frames[24];
    snprintf(bandwidth, sizeof(bandwidth), "%" PRIu32 ".%" PRIu32 " Mbps", mbps / 10, mbps % 10);
    snprintf(frames, sizeof(frames), "%" PRIu32 ".%" PRIu32 " fps", fps / 10, fps % 10);

    const int a = mu_text_width(hud_font, bandwidth);
    const int b = mu_text_width(hud_font, frames);
    const unsigned width = (a > b ? a : b) + 2 * HUD_PADDING;
    tile_width = a > 0 && b > 0 && width <= HUD_TILE_CAPACITY ? width : 0;
    if (!tile_width) {
        return;
    }
    const mu_area_t box = mu_rect(0, 0, tile_width, tile_height);
    const mu_dc_t dc = {
        .buf = tile,
        .buf_area = mu_rect(0, 0, HUD_TILE_CAPACITY, tile_height),
        .clip = box,
    };
    mu_fill(&dc, &box, MU_RGB(0x101010));
    mu_draw_text(&dc, HUD_PADDING, HUD_PADDING, hud_font, MU_RGB(0xffffff), bandwidth);
    mu_draw_text(&dc, HUD_PADDING, HUD_PADDING + line_height, hud_font, MU_RGB(0xe5e5e5), frames);
}

static int clamp_origin(int position, int frame_size, int overlay_size)
{
    const int limit = frame_size - overlay_size;
    return position < 0 ? 0 : position > limit ? limit : position;
}

static void draw_overlay(uint16_t *pixels, const panel_video_view_t *view)
{
    static uint32_t last_mbps = UINT32_MAX;
    static uint32_t last_fps = UINT32_MAX;
    if (!atomic_load_explicit(&visible, memory_order_relaxed)) {
        return;
    }

    const uint32_t mbps = atomic_load_explicit(&megabits_tenths, memory_order_relaxed);
    const uint32_t fps = atomic_load_explicit(&fps_tenths, memory_order_relaxed);
    if (mbps != last_mbps || fps != last_fps) {
        update_tile(mbps, fps);
        last_mbps = mbps;
        last_fps = fps;
    }
    if (!tile_width || view->width < tile_width || view->height < tile_height) {
        portENTER_CRITICAL(&placement_lock);
        drawn.width = 0;
        portEXIT_CRITICAL(&placement_lock);
        return;
    }

    portENTER_CRITICAL(&placement_lock);
    const hud_point_t origin = {
        .x = clamp_origin(requested_origin.x, view->width, tile_width),
        .y = clamp_origin(requested_origin.y, view->height, tile_height),
    };
    drawn = (hud_placement_t){ .view = *view, .origin = origin, .width = tile_width, .height = tile_height };
    portEXIT_CRITICAL(&placement_lock);
    for (unsigned row = 0; row < tile_height; ++row) {
        memcpy(pixels + (origin.y + row) * view->stride + origin.x,
               tile + row * HUD_TILE_CAPACITY, tile_width * sizeof(*tile));
    }
}

static hud_point_t touch_to_video(p4_touch_sample_t sample, const panel_video_view_t *view)
{
    const int scale = view->scale_sixteenths;
    const int x = ((int)sample.x - (int)view->panel_x) * 16 / scale;
    const int y = ((int)sample.y - (int)view->panel_y) * 16 / scale;
    if (view->rotate_ccw) {
        return (hud_point_t){ (int)view->width - 1 - y, x };
    }
    return (hud_point_t){ x, y };
}

static void handle_touch(hud_gesture_t *gesture, p4_touch_sample_t sample)
{
    if (!sample.pressed) {
        if (gesture->down.pressed && !gesture->moved) {
            const bool show = !atomic_load_explicit(&visible, memory_order_relaxed);
            atomic_store_explicit(&visible, show, memory_order_relaxed);
            ESP_LOGI("video_hud", "Bandwidth overlay %s", show ? "shown" : "hidden");
        } else if (gesture->grabbed && gesture->moved) {
            portENTER_CRITICAL(&placement_lock);
            const hud_point_t origin = requested_origin;
            portEXIT_CRITICAL(&placement_lock);
            ESP_LOGI("video_hud", "Bandwidth overlay moved to %d,%d", origin.x, origin.y);
        }
        *gesture = (hud_gesture_t){0};
        return;
    }

    if (!gesture->down.pressed) {
        gesture->down = sample;
        if (atomic_load_explicit(&visible, memory_order_relaxed)) {
            portENTER_CRITICAL(&placement_lock);
            gesture->placement = drawn;
            portEXIT_CRITICAL(&placement_lock);

            const hud_placement_t *box = &gesture->placement;
            if (box->width) {
                const hud_point_t p = touch_to_video(sample, &box->view);
                gesture->grabbed = p.x >= box->origin.x && p.x < box->origin.x + box->width &&
                                   p.y >= box->origin.y && p.y < box->origin.y + box->height;
            }
        }
        return;
    }

    if (abs((int)sample.x - gesture->down.x) + abs((int)sample.y - gesture->down.y) >= HUD_DRAG_THRESHOLD) {
        gesture->moved = true;
    }
    if (gesture->grabbed && gesture->moved) {
        const hud_placement_t *box = &gesture->placement;
        const hud_point_t start = touch_to_video(gesture->down, &box->view);
        const hud_point_t now = touch_to_video(sample, &box->view);
        portENTER_CRITICAL(&placement_lock);
        requested_origin = (hud_point_t){
            .x = clamp_origin(box->origin.x + now.x - start.x, box->view.width, box->width),
            .y = clamp_origin(box->origin.y + now.y - start.y, box->view.height, box->height),
        };
        portEXIT_CRITICAL(&placement_lock);
    }
}

static void hud_task(void *arg)
{
    (void)arg;
    hud_gesture_t gesture = {0};
    int64_t last = esp_timer_get_time();
    uint32_t previous_bytes = atomic_load_explicit(&total_jpeg_bytes, memory_order_relaxed);
    uint32_t previous_frames = panel_video_frames_presented();
    p4_touch_sample_t last_touch = {0};
    for (;;) {
        if (!p4_standby_busy()) {
            p4_touch_sample_t sample;
            const esp_err_t status = p4_touch_read(&sample);
            if (status == ESP_OK) last_touch = sample;
            // A stationary finger can be held even between GT911 reports.
            if ((status == ESP_OK || (status == ESP_ERR_NOT_FINISHED && last_touch.pressed)) &&
                !p4_launcher_touch(last_touch)) {
                handle_touch(&gesture, last_touch);
            }
        } else {
            last_touch.pressed = false;
        }

        p4_rss_refresh_ui();
        const int64_t now = esp_timer_get_time();
        const uint64_t elapsed = now - last;
        if (elapsed >= 1000000) {
            const uint32_t bytes = atomic_load_explicit(&total_jpeg_bytes, memory_order_relaxed);
            const uint32_t frames = panel_video_frames_presented();
            atomic_store_explicit(&megabits_tenths, (uint64_t)(bytes - previous_bytes) * 80 / elapsed,
                                  memory_order_relaxed);
            atomic_store_explicit(&fps_tenths, (uint64_t)(frames - previous_frames) * 10000000 / elapsed,
                                  memory_order_relaxed);
            last = now;
            previous_bytes = bytes;
            previous_frames = frames;
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

static void draw_camera_controls(uint16_t *pixels, const panel_video_view_t *view)
{
    draw_overlay(pixels, view);
    p4_launcher_draw_navigation(pixels, view);
}

void p4_video_hud_start(void)
{
    const esp_err_t err = p4_touch_init();
    if (err != ESP_OK) {
        ESP_LOGW("video_hud", "Touch unavailable: %s", esp_err_to_name(err));
        return;
    }
    const size_t font_size = hud_font_end - hud_font_start;
    if (mu_font_add(hud_font_start, font_size, HUD_FONT_PX, &hud_font) != ESP_OK ||
        !mu_text_width(hud_font, "0123456789. Mbpsf")) {
        ESP_LOGW("video_hud", "Could not initialize the mu HUD font");
        return;
    }
#ifdef GUITION_PANEL_LAUNCHER
    p4_rss_init(hud_font);
#endif
    line_height = mu_font_line_h(hud_font);
    tile_height = 2 * (HUD_PADDING + line_height);
    tile = heap_caps_malloc(HUD_TILE_CAPACITY * tile_height * sizeof(*tile),
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!tile) {
        tile = heap_caps_malloc(HUD_TILE_CAPACITY * tile_height * sizeof(*tile), MALLOC_CAP_8BIT);
    }
    if (!tile) {
        ESP_LOGW("video_hud", "Could not allocate the mu overlay tile");
        return;
    }
    if (xTaskCreate(hud_task, "video_hud", 3072, NULL, 2, NULL) != pdPASS) {
        heap_caps_free(tile);
        ESP_LOGW("video_hud", "Could not start bandwidth display task");
        return;
    }
    panel_video_set_overlay(draw_camera_controls);
#ifdef GUITION_PANEL_LAUNCHER
    p4_launcher_start(hud_font);
#endif
    uint32_t glyphs, cache_bytes, misses;
    mu_font_stats(&glyphs, &cache_bytes, &misses);
    ESP_LOGI("video_hud", "mu font=%zu bytes glyphs=%" PRIu32 " cache=%" PRIu32 " bytes; overlay hidden",
             font_size, glyphs, cache_bytes);
}
