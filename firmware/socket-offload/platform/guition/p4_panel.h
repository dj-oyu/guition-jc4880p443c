#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

enum { P4_PANEL_JPEG_CAPACITY = 64 * 1024, P4_UI_WIDTH = 800, P4_UI_HEIGHT = 480 };

esp_err_t panel_video_init(void);
esp_err_t panel_video_acquire(uint8_t **buffer);
void panel_video_discard(uint8_t *buffer);
typedef struct {
    unsigned width;
    unsigned height;
    unsigned stride;
    unsigned panel_x;
    unsigned panel_y;
    unsigned scale_sixteenths;
    bool rotate_ccw;
} panel_video_view_t;

typedef void (*panel_video_overlay_fn)(uint16_t *pixels, const panel_video_view_t *view);
void panel_video_set_overlay(panel_video_overlay_fn draw);
typedef void (*panel_ui_draw_fn)(uint16_t *pixels);
void panel_ui_show(panel_ui_draw_fn draw);
typedef struct { unsigned x, y, width, height; } panel_ui_rect_t;
typedef bool (*panel_ui_update_fn)(uint16_t *pixels, panel_ui_rect_t *changed);
void panel_ui_update(panel_ui_update_fn draw);
void panel_video_enable(bool enabled);
void panel_set_brightness(unsigned percent);
esp_err_t panel_display_idle(void);
esp_err_t panel_display_blank(bool blank);
esp_err_t panel_display_suspend(void);
esp_err_t panel_display_resume(void);
uint32_t panel_video_frames_presented(void);
void panel_video_submit(uint8_t *buffer, size_t length);
esp_err_t panel_video_finish(unsigned expected);
void p4_load_begin(void);
void p4_load_end(bool display);
