#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t c6_p4_wake_init(void);
int c6_p4_wake_command(uint16_t op, const uint8_t *data, size_t length);
