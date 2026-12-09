#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

enum { P4_PANEL_JPEG_CAPACITY = 64 * 1024 };

esp_err_t panel_video_init(void);
esp_err_t panel_video_acquire(uint8_t **buffer);
void panel_video_discard(uint8_t *buffer);
void panel_video_submit(uint8_t *buffer, size_t length);
esp_err_t panel_video_finish(unsigned expected);
void p4_load_begin(void);
void p4_load_end(bool display);
