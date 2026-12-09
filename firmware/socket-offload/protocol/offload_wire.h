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
    OFFLOAD_WIFI_CONFIG,
    OFFLOAD_AUTH_KEY,
    OFFLOAD_WIFI_STATUS,
    OFFLOAD_AUTH_STATUS,
    OFFLOAD_CONFIG_REPLY,
    OFFLOAD_WAKE_ARM,
    OFFLOAD_WAKE_UPTIME,
};

enum {
    OFFLOAD_AUTH_MAX = 191,
    OFFLOAD_WAKE_DELAY_MIN_MS = 250,
    OFFLOAD_WAKE_DELAY_MAX_MS = 10000,
};

typedef struct {
    char ssid[33];
    char password[65];
} offload_wifi_config_t;

enum offload_config_status {
    OFFLOAD_CONFIG_IDLE,
    OFFLOAD_CONFIG_WORKING,
    OFFLOAD_CONFIG_CONNECTED,
    OFFLOAD_CONFIG_FAILED,
    OFFLOAD_CONFIG_KEY_NEEDED,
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
