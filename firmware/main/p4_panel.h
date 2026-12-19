#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { P4_UI_WIDTH = 800, P4_UI_HEIGHT = 480 };

/* A screen is drawn by the panel task into one 800x480 RGB565 picture that keeps its pixels. */
typedef void (*panel_ui_draw_fn)(uint16_t *pixels);
typedef struct { unsigned x, y, width, height; } panel_ui_rect_t;
/* Returns false when nothing changed. The last frame may still be on its way to the LCD, so
 * panel_ui_wait_rows comes before anything is written. */
typedef bool (*panel_ui_update_fn)(uint16_t *pixels, panel_ui_rect_t *changed);

esp_err_t panel_init(void);
void panel_ui_show(panel_ui_draw_fn draw);
void panel_ui_update(panel_ui_update_fn draw);
/* From an update function or a task that helps it: waits until these rows were copied for the LCD.
 * The copy goes from top to bottom. */
void panel_ui_wait_rows(unsigned y, unsigned height);
void panel_set_brightness(unsigned percent);
/* Turns the picture by 180 degrees, for a board mounted upside down. From the next frame on. */
void panel_set_flipped(bool on);
bool panel_flipped(void);
/* Waits for what was queued. */
esp_err_t panel_display_idle(void);
esp_err_t panel_display_blank(bool blank);
esp_err_t panel_display_suspend(void);
esp_err_t panel_display_resume(void);
