#pragma once
#include <stdint.h>

enum {
    MSG_START = 0x4d4a5001,
    MSG_JPEG = 0x4d4a5002,
    MSG_ACK = 0x4d4a5003,
    CHUNK_BYTES = 8000,
    MAX_JPEG = 64 * 1024,
    RUN_FRAMES = 30,
};

typedef struct {
    uint32_t sequence;
    uint32_t length;
    uint32_t offset;
    uint32_t crc;
} jpeg_chunk_t;
