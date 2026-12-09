#pragma once

#include <stdint.h>

/* The P4 and C6 both use little-endian, 32-bit-aligned fields on SDIO. */
enum {
    OFFLOAD_START = 0x4d4a5001,
    OFFLOAD_CONTROL = 0x534f4301,
    OFFLOAD_HOST_MAX = 253,
    OFFLOAD_WINDOW = 32768,
    OFFLOAD_CREDIT_STEP = 8192,
    OFFLOAD_WRITE_MAX = 1024,
    OFFLOAD_FRAME_BYTES = 1536,
    OFFLOAD_HOSTED_HEADER_BYTES = 12,
    OFFLOAD_BULK_LIMIT = OFFLOAD_FRAME_BYTES - OFFLOAD_HOSTED_HEADER_BYTES,
};

enum offload_operation {
    OFFLOAD_CONNECT = 1,
    OFFLOAD_WRITE,
    OFFLOAD_CLOSE = 4,
    OFFLOAD_STATUS,
    OFFLOAD_OPENED,
    OFFLOAD_DATA,
    OFFLOAD_END,
};

typedef struct {
    uint32_t session;
    uint16_t op;
    uint16_t value;
} offload_header_t;

typedef struct {
    uint32_t session;
    uint32_t consumed;
} offload_credit_t;

_Static_assert(sizeof(offload_credit_t) == 8, "SDIO credit size");

enum { OFFLOAD_DATA_MAX = OFFLOAD_BULK_LIMIT - sizeof(offload_header_t) };

_Static_assert(sizeof(offload_header_t) == 8, "SDIO socket header size");
