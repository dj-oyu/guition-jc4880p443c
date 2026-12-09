#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mjpeg_multipart.h"
#include "mjpeg_probe.h"

enum { FRAME_COUNT = CONFIG_GUITION_PLAIN_MJPEG_FRAMES, MAX_FRAME_BYTES = 8 * 1024 * 1024 };

typedef struct {
    esp_http_client_handle_t client;
    unsigned int reads;
    int64_t read_us;
    int64_t max_read_us;
} http_reader_t;

static int read_http(void *context, void *buffer, size_t capacity)
{
    http_reader_t *http = context;
    const int64_t start = esp_timer_get_time();
    const int count = esp_http_client_read(http->client, buffer, capacity);
    const int64_t elapsed = esp_timer_get_time() - start;
    ++http->reads;
    http->read_us += elapsed;
    if (elapsed > http->max_read_us) {
        http->max_read_us = elapsed;
    }
    return count;
}

static bool read_frame(mjpeg_reader_t *reader, size_t *length)
{
    char line[128];
    do {
        if (!mjpeg_read_line(reader, line, sizeof(line))) {
            return false;
        }
    } while (!line[0]);
    if (strcmp(line, "--frame") != 0) {
        return false;
    }

    *length = 0;
    do {
        if (!mjpeg_read_line(reader, line, sizeof(line))) {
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
        uint8_t value;
        if (!mjpeg_read_bytes(reader, &value, sizeof(value)) || value != (marker ? 0xd8 : 0xff)) {
            return false;
        }
    }
    return mjpeg_read_bytes(reader, NULL, *length - 2);
}

esp_err_t mjpeg_probe(const char *url)
{
    static mjpeg_reader_t reader;
    http_reader_t http = {0};
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 5000,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    http.client = esp_http_client_init(&config);
    if (!http.client) {
        return ESP_ERR_NO_MEM;
    }
    mjpeg_reader_init(&reader, read_http, &http);

    int64_t start = esp_timer_get_time();
    esp_err_t result = esp_http_client_open(http.client, 0);
    if (result == ESP_OK) {
        esp_http_client_fetch_headers(http.client);
        if (esp_http_client_get_status_code(http.client) != 200) {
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
    esp_http_client_cleanup(http.client);
    if (result == ESP_OK) {
        ESP_LOGI("plain_mjpeg",
                 "PASS frames=%d jpeg_bytes=%zu elapsed_ms=%" PRId64 " first_ms=%" PRId64 " max_gap_ms=%" PRId64,
                 FRAME_COUNT, bytes, (previous_frame - start) / 1000,
                 (first_frame - start) / 1000, max_gap / 1000);
        ESP_LOGI("plain_mjpeg",
                 "PROFILE body_us=%" PRId64 " http_read_us=%" PRId64 " max_http_read_us=%" PRId64 " reads=%u",
                 previous_frame - body_start, http.read_us, http.max_read_us, http.reads);
    }
    return result;
}
