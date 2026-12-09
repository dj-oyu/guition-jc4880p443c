#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int (*mjpeg_read_fn)(void *context, void *buffer, size_t capacity);

typedef struct {
    mjpeg_read_fn read;
    void *context;
    size_t next;
    size_t used;
    uint8_t chunk[4096];
} mjpeg_reader_t;

void mjpeg_reader_init(mjpeg_reader_t *reader, mjpeg_read_fn read, void *context);
bool mjpeg_read_line(mjpeg_reader_t *reader, char *line, size_t capacity);
bool mjpeg_read_bytes(mjpeg_reader_t *reader, void *dest, size_t size);
bool mjpeg_boundary_from_content_type(const char *content_type, char *boundary, size_t capacity);
bool mjpeg_read_frame_header(mjpeg_reader_t *reader, const char *boundary, size_t max_size, size_t *size);
