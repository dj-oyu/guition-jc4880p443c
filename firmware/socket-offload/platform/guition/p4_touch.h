#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t p4_touch_init(void);
/* Coordinates are in the physical panel's portrait orientation. */
typedef struct {
    uint16_t x;
    uint16_t y;
    bool pressed;
} p4_touch_sample_t;

/* ESP_ERR_NOT_FINISHED means the controller has no new sample. */
esp_err_t p4_touch_read(p4_touch_sample_t *sample);
esp_err_t p4_touch_wake_level(bool *high);
uint8_t p4_touch_address(void);
