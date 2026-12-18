#pragma once
#include <stdint.h>
#include "esp_err.h"

esp_err_t p4_touch_lp_start(uint8_t address);
void p4_touch_lp_arm(void);
unsigned p4_touch_lp_stop(void);
