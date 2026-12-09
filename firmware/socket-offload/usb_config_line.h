#pragma once

#include <stddef.h>

#include "esp_err.h"

esp_err_t usb_config_line(const char *prompt, char *line, size_t capacity, unsigned timeout_ms);
