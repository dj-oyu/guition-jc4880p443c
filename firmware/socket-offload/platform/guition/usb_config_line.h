#include <stdbool.h>
#pragma once

#include <stddef.h>

#include "esp_err.h"

esp_err_t usb_config_line(const char *prompt, char *line, size_t capacity, unsigned timeout_ms);
esp_err_t usb_config_pc_setup(char *line, size_t capacity, unsigned timeout_ms);

typedef bool (*usb_config_poll_fn)(char *line, size_t capacity);
esp_err_t usb_config_line_poll(const char *prompt, char *line, size_t capacity, unsigned timeout_ms, usb_config_poll_fn poll);
