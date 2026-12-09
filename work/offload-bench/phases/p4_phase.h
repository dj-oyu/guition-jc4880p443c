#pragma once

#include <stdbool.h>
#include <stdlib.h>
#include "freertos/stream_buffer.h"

static StreamBufferHandle_t phase_stream;
static QueueHandle_t phase_queue;
static uint32_t relay_offset;
static uint32_t sequence_crc;
static bool relay_error;
static uint8_t stream_read_buffer[2048];
static size_t read_pos;
static size_t read_count;

static void phase_add_frame(uint32_t checksum)
{
    sequence_crc = esp_rom_crc32_le(sequence_crc, (const uint8_t *)&checksum, sizeof(checksum));
}

static void phase_pass(unsigned phase, size_t length, int64_t start)
{
    ESP_LOGI("phase_bench", "PASS phase=%u frames=%u jpeg_bytes=%zu crc=%08" PRIx32
             " guest_us=%" PRId64 " heap_min=%u", phase, RUN_FRAMES, length, sequence_crc,
             esp_timer_get_time() - start,
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

static bool phase_bulk_receive(const uint8_t *bytes, size_t length)
{
    jpeg_chunk_t header;
    if (length <= sizeof(header)) {
        return false;
    }
    memcpy(&header, bytes, sizeof(header));
    if (header.sequence != 0) {
        return false;
    }
    if (header.offset == UINT32_MAX) {
        xQueueOverwrite(phase_queue, &header.length);
        return true;
    }
    const uint8_t *payload = bytes + sizeof(header);
    size_t size = length - sizeof(header);
    if (header.offset != relay_offset ||
        esp_rom_crc32_le(0, payload, size) != header.crc ||
        xStreamBufferSend(phase_stream, payload, size, 0) != size) {
        ESP_LOGE("phase_bench", "Relay offset, CRC, or queue capacity error");
        relay_error = true;
    }
    relay_offset += size;
    return true;
}

static bool phase_fill(void)
{
    if (read_pos == read_count) {
        read_count = xStreamBufferReceive(phase_stream, stream_read_buffer, sizeof(stream_read_buffer),
                                          pdMS_TO_TICKS(15000));
        read_pos = 0;
    }
    return read_count != 0;
}

static bool phase_line(char *line, size_t capacity)
{
    for (size_t pos = 0; pos + 1 < capacity && phase_fill(); ++pos) {
        uint8_t ch = stream_read_buffer[read_pos++];
        if (ch == '\n') {
            line[pos && line[pos - 1] == '\r' ? pos - 1 : pos] = 0;
            return true;
        }
        line[pos] = ch;
    }
    return false;
}

static esp_err_t phase_parse_relay(unsigned phase, int64_t start)
{
    char line[256];
    if (phase == 1) {
        if (!phase_line(line, sizeof(line)) ||
            (strncmp(line, "HTTP/1.0 200 ", 13) && strncmp(line, "HTTP/1.1 200 ", 13))) {
            return ESP_FAIL;
        }
        do {
            if (!phase_line(line, sizeof(line))) {
                return ESP_FAIL;
            }
        } while (*line);
    }

    size_t total = 0;
    for (unsigned frame = 0; frame < RUN_FRAMES; ++frame) {
        do {
            if (!phase_line(line, sizeof(line))) {
                return ESP_FAIL;
            }
        } while (!*line);
        if (strcmp(line, "--frame")) {
            return ESP_FAIL;
        }
        size_t frame_length = 0;
        do {
            if (!phase_line(line, sizeof(line))) {
                return ESP_FAIL;
            }
            if (!strncmp(line, "Content-Length:", 15)) {
                frame_length = strtoul(line + 15, NULL, 10);
            }
        } while (*line);
        if (frame_length < 2 || frame_length > MAX_JPEG) {
            return ESP_ERR_INVALID_SIZE;
        }
        uint32_t checksum = 0;
        for (size_t remaining = frame_length; remaining > 0;) {
            if (!phase_fill()) {
                return ESP_ERR_TIMEOUT;
            }
            size_t size = read_count - read_pos;
            if (size > remaining) {
                size = remaining;
            }
            checksum = esp_rom_crc32_le(checksum, stream_read_buffer + read_pos, size);
            read_pos += size;
            remaining -= size;
        }
        phase_add_frame(checksum);
        total += frame_length;
    }
    if (relay_error) {
        return ESP_ERR_INVALID_CRC;
    }
    phase_pass(phase, total, start);
    return ESP_OK;
}
