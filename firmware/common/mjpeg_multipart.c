#include "mjpeg_multipart.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

void mjpeg_reader_init(mjpeg_reader_t *reader, mjpeg_read_fn read, void *context)
{
    reader->read = read;
    reader->context = context;
    reader->next = 0;
    reader->used = 0;
}

static bool fill(mjpeg_reader_t *reader)
{
    if (reader->next == reader->used) {
        int count = reader->read(reader->context, reader->chunk, sizeof(reader->chunk));
        if (count <= 0) {
            return false;
        }
        reader->next = 0;
        reader->used = count;
    }
    return true;
}

bool mjpeg_read_line(mjpeg_reader_t *reader, char *line, size_t capacity)
{
    for (size_t i = 0; i + 1 < capacity && fill(reader); ++i) {
        char ch = reader->chunk[reader->next++];
        if (ch == '\n') {
            line[i && line[i - 1] == '\r' ? i - 1 : i] = '\0';
            return true;
        }
        line[i] = ch;
    }
    return false;
}

/* A null destination consumes the bytes without copying them. */
bool mjpeg_read_bytes(mjpeg_reader_t *reader, void *dest, size_t size)
{
    for (size_t offset = 0; offset < size;) {
        if (!fill(reader)) {
            return false;
        }
        size_t count = reader->used - reader->next;
        if (count > size - offset) {
            count = size - offset;
        }
        if (dest) {
            memcpy((uint8_t *)dest + offset, reader->chunk + reader->next, count);
        }
        reader->next += count;
        offset += count;
    }
    return true;
}

bool mjpeg_boundary_from_content_type(const char *content_type, char *boundary, size_t capacity)
{
    static const char media_type[] = "multipart/x-mixed-replace";
    if (capacity < 4 || strncasecmp(content_type, media_type, sizeof(media_type) - 1)) {
        return false;
    }
    const char *marker = strstr(content_type + sizeof(media_type) - 1, "boundary=");
    if (!marker) {
        return false;
    }
    marker += sizeof("boundary=") - 1;
    size_t length = *marker == '"' ? strcspn(++marker, "\"") : strcspn(marker, "; \t");
    if (!length || length > capacity - 3) {
        return false;
    }
    boundary[0] = '-';
    boundary[1] = '-';
    memcpy(boundary + 2, marker, length);
    boundary[length + 2] = '\0';
    return true;
}

bool mjpeg_read_frame_header(mjpeg_reader_t *reader, const char *boundary, size_t max_size, size_t *size)
{
    char line[256];
    do {
        if (!mjpeg_read_line(reader, line, sizeof(line))) {
            return false;
        }
    } while (!line[0]);
    if (strcmp(line, boundary)) {
        return false;
    }
    *size = 0;
    while (mjpeg_read_line(reader, line, sizeof(line))) {
        if (!line[0]) {
            return *size >= 2 && *size <= max_size;
        }
        if (!strncasecmp(line, "Content-Length:", 15)) {
            char *end;
            unsigned long length = strtoul(line + 15, &end, 10);
            if (*end || length > max_size) {
                return false;
            }
            *size = length;
        }
    }
    return false;
}
