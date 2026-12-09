#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mjpeg_probe.h"

enum { FRAME_COUNT = CONFIG_GUITION_PLAIN_MJPEG_FRAMES, MAX_FRAME_BYTES = 8 * 1024 * 1024 };

typedef struct {
    esp_http_client_handle_t client;
    size_t next;
    size_t end;
    unsigned int reads;
    int64_t read_us;
    int64_t max_read_us;
    char buffer[4096];
} reader_t;

static bool fill(reader_t *reader)
{
    if (reader->next == reader->end) {
        int64_t start = esp_timer_get_time();
        int count = esp_http_client_read(reader->client, reader->buffer, sizeof(reader->buffer));
        int64_t elapsed = esp_timer_get_time() - start;
        ++reader->reads;
        reader->read_us += elapsed;
        if (elapsed > reader->max_read_us) {
            reader->max_read_us = elapsed;
        }
        if (count <= 0) {
            return false;
        }
        reader->next = 0;
        reader->end = count;
    }
    return true;
}

static bool read_line(reader_t *reader, char *line, size_t capacity)
{
    for (size_t i = 0; i + 1 < capacity && fill(reader); ++i) {
        char byte = reader->buffer[reader->next++];
        if (byte == '\n') {
            line[i && line[i - 1] == '\r' ? i - 1 : i] = '\0';
            return true;
        }
        line[i] = byte;
    }
    return false;
}

static bool read_frame(reader_t *reader, size_t *length)
{
    char line[128];
    do {
        if (!read_line(reader, line, sizeof(line))) {
            return false;
        }
    } while (!line[0]);
    if (strcmp(line, "--frame") != 0) {
        return false;
    }

    *length = 0;
    do {
        if (!read_line(reader, line, sizeof(line))) {
            return false;
        }
        if (strncmp(line, "Content-Length:", 15) == 0) {
            *length = strtoul(line + 15, NULL, 10);
        }
    } while (line[0]);
    if (*length < 2 || *length > MAX_FRAME_BYTES) {
        return false;
    }
    for (unsigned marker = 0; marker < 2; ++marker) {
        if (!fill(reader) || (unsigned char)reader->buffer[reader->next++] != (marker ? 0xd8 : 0xff)) {
            return false;
        }
    }
    for (size_t remaining = *length - 2; remaining > 0;) {
        if (!fill(reader)) {
            return false;
        }
        size_t available = reader->end - reader->next;
        size_t consumed = available < remaining ? available : remaining;
        reader->next += consumed;
        remaining -= consumed;
    }
    return true;
}

esp_err_t mjpeg_probe(const char *url)
{
    static reader_t reader;
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 5000,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    reader.next = 0;
    reader.end = 0;
    reader.reads = 0;
    reader.read_us = 0;
    reader.max_read_us = 0;
    reader.client = esp_http_client_init(&config);
    if (!reader.client) {
        return ESP_ERR_NO_MEM;
    }

    int64_t start = esp_timer_get_time();
    esp_err_t result = esp_http_client_open(reader.client, 0);
    if (result == ESP_OK) {
        esp_http_client_fetch_headers(reader.client);
        if (esp_http_client_get_status_code(reader.client) != 200) {
            result = ESP_FAIL;
        }
    }
    size_t bytes = 0;
    int64_t body_start = esp_timer_get_time();
    int64_t first_frame = 0;
    int64_t previous_frame = 0;
    int64_t max_gap = 0;
    for (int frame = 0; result == ESP_OK && frame < FRAME_COUNT; ++frame) {
        size_t length;
        if (!read_frame(&reader, &length)) {
            ESP_LOGE("plain_mjpeg", "Stream ended or invalid multipart frame %d", frame + 1);
            result = ESP_FAIL;
            break;
        }
        bytes += length;
        int64_t now = esp_timer_get_time();
        if (frame == 0) {
            first_frame = now;
        } else if (now - previous_frame > max_gap) {
            max_gap = now - previous_frame;
        }
        previous_frame = now;
        if (frame == 0 || (frame + 1) % 10 == 0) {
            ESP_LOGI("plain_mjpeg", "received=%d jpeg_bytes=%zu elapsed_ms=%" PRId64,
                     frame + 1, bytes, (now - start) / 1000);
        }
    }
    esp_http_client_cleanup(reader.client);
    if (result == ESP_OK) {
        ESP_LOGI("plain_mjpeg",
                 "PASS frames=%d jpeg_bytes=%zu elapsed_ms=%" PRId64 " first_ms=%" PRId64 " max_gap_ms=%" PRId64,
                 FRAME_COUNT, bytes, (previous_frame - start) / 1000,
                 (first_frame - start) / 1000, max_gap / 1000);
        ESP_LOGI("plain_mjpeg",
                 "PROFILE body_us=%" PRId64 " http_read_us=%" PRId64 " max_http_read_us=%" PRId64 " reads=%u",
                 previous_frame - body_start, reader.read_us, reader.max_read_us, reader.reads);
    }
    return result;
}
