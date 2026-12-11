#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint64_t receive_us;
    uint64_t credit_us;
    uint32_t credit_calls;
    uint32_t credit_repeats;
    uint32_t credit_failures;
    size_t queued;
} p4_sdio_socket_stats_t;

/* Called by the stream reader. Clears interval counters. */
p4_sdio_socket_stats_t p4_sdio_socket_take_stats(void);

esp_err_t p4_sdio_link_start(void);
bool p4_sdio_link_ready(void);
bool p4_sdio_link_retry(void);
int p4_sdio_configure(uint16_t op, const void *data, size_t size);

/* The host transport currently admits one open TCP stream. */
esp_err_t p4_sdio_socket_init(void);
int p4_sdio_socket_open(const char *host, uint16_t port, unsigned timeout_ms);
int p4_sdio_socket_read(void *data, size_t size, unsigned timeout_ms);
int p4_sdio_socket_write(const void *data, size_t size, unsigned timeout_ms);
void p4_sdio_socket_close(void);
void guition_bulk_rx(const uint8_t *data, size_t length);
