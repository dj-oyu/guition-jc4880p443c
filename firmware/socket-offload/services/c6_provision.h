#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "microlink.h"

esp_err_t c6_provision_init(void);
int c6_provision_command(microlink_t *tailnet, uint16_t op, const uint8_t *data, size_t size);
bool c6_provision_take_key(char *out, size_t size);
void c6_provision_auth_waiting(bool waiting);
