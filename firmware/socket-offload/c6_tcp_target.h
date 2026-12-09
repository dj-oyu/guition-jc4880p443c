#pragma once

#include <stddef.h>
#include <stdint.h>

#include "microlink.h"

typedef struct {
    int lan_fd;
    microlink_tcp_socket_t *tailnet;
    unsigned rx_timeout_ms;
} c6_tcp_target_t;

#define C6_TCP_TARGET_INIT { .lan_fd = -1 }

/* Returns 0 or an errno value. The caller owns the resulting stream. */
int c6_tcp_target_open(c6_tcp_target_t *target, microlink_t *tailnet,
                       const char *host, uint16_t port, unsigned timeout_ms);
/* Positive is data, 0 is EOF, -1 is an error, and -2 is a receive timeout. */
int c6_tcp_target_read(c6_tcp_target_t *target, void *data, size_t size, unsigned timeout_ms);
int c6_tcp_target_write(c6_tcp_target_t *target, const void *data, size_t size);
void c6_tcp_target_close(c6_tcp_target_t *target);
