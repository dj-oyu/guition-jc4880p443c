#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef void (*c6_sdio_control_fn)(uint32_t id, const uint8_t *data, size_t size, void *context);

typedef void (*c6_sdio_credit_fn)(const uint8_t *data, size_t size);

esp_err_t c6_sdio_register(c6_sdio_control_fn receive, c6_sdio_credit_fn receive_credit);
esp_err_t c6_sdio_send_control(void *data, size_t size);

/* Allocates space for an offload frame. ESP-Hosted's DMA header stays private.
 * Release returns an unused buffer. Commit transfers ownership even on error. */
void *c6_sdio_tx_acquire(void);
void c6_sdio_tx_release(void *frame);
esp_err_t c6_sdio_tx_commit(void *frame, size_t size);
