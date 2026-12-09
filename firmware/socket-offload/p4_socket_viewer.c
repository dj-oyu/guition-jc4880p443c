#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_check.h"
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#include "esp_http_client.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "frame_wire.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "p4_panel.h"
#include "p4_sdio_socket.h"
#include "p4_socket_transport.h"
#include "usb_config_line.h"

static const char *TAG = "mjpeg_viewer";

typedef struct {
    esp_http_client_handle_t http;
    size_t next;
    size_t used;
    uint64_t http_read_us;
    uint8_t chunk[4096];
} reader_t;

static bool fill(reader_t *reader)
{
    if (reader->next == reader->used) {
        int64_t start = esp_timer_get_time();
        int count = esp_http_client_read(reader->http, (char *)reader->chunk, sizeof(reader->chunk));
        reader->http_read_us += esp_timer_get_time() - start;
        if (count <= 0) {
            return false;
        }
        reader->next = 0;
        reader->used = count;
    }
    return true;
}

static bool line_read(reader_t *reader, char *line, size_t capacity)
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

static bool parse_frame_length(reader_t *reader, const char *boundary, size_t *length)
{
    char line[256];
    do {
        if (!line_read(reader, line, sizeof(line))) {
            return false;
        }
    } while (!line[0]);
    if (strcmp(line, boundary)) {
        return false;
    }
    *length = 0;
    while (line_read(reader, line, sizeof(line))) {
        if (!line[0]) {
            return *length >= 2 && *length <= MAX_JPEG;
        }
        if (!strncasecmp(line, "Content-Length:", 15)) {
            char *end;
            unsigned long size = strtoul(line + 15, &end, 10);
            if (*end || size > MAX_JPEG) {
                return false;
            }
            *length = size;
        }
    }
    return false;
}

static esp_err_t on_header(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER || strcasecmp(event->header_key, "Content-Type")) {
        return ESP_OK;
    }
    char *boundary = event->user_data;
    const char *header = event->header_value;
    if (strncasecmp(header, "multipart/x-mixed-replace", 25)) {
        return ESP_OK;
    }
    const char *marker = strstr(header + 25, "boundary=");
    if (!marker) {
        return ESP_OK;
    }
    marker += sizeof("boundary=") - 1;
    size_t length = *marker == '"' ? strcspn(++marker, "\"") : strcspn(marker, "; \t");
    if (!length || length > 77) {
        return ESP_OK;
    }
    boundary[0] = '-';
    boundary[1] = '-';
    memcpy(boundary + 2, marker, length);
    boundary[length + 2] = '\0';
    return ESP_OK;
}

static esp_err_t show_stream(const char *url)
{
    static reader_t reader;
    char boundary[80] = { 0 };
    esp_transport_handle_t transport = p4_socket_transport_init(!strncmp(url, "https://", 8));
    if (!transport) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_config_t config = {
        .url = url,
        .transport = transport,
        .event_handler = on_header,
        .user_data = boundary,
        .timeout_ms = 15000,
        .disable_auto_redirect = true,
    };
    reader.http = esp_http_client_init(&config);
    if (!reader.http) {
        esp_transport_destroy(transport);
        return ESP_ERR_NO_MEM;
    }
    reader.next = reader.used = 0;
    esp_err_t result = esp_http_client_open(reader.http, 0);
    if (result == ESP_OK) {
        esp_http_client_fetch_headers(reader.http);
        if (esp_http_client_get_status_code(reader.http) != 200 || !boundary[0]) {
            result = ESP_ERR_INVALID_RESPONSE;
        }
    }
    unsigned interval_frames = 0;
    size_t interval_bytes = 0;
    uint64_t jpeg_wait_us = 0;
    uint64_t submit_us = 0;
    reader.http_read_us = 0;
    p4_sdio_socket_take_stats();
    int64_t interval_start = esp_timer_get_time();
    size_t length;
    while (result == ESP_OK && parse_frame_length(&reader, boundary, &length)) {
        uint8_t *image;
        int64_t start = esp_timer_get_time();
        result = panel_video_acquire(&image);
        jpeg_wait_us += esp_timer_get_time() - start;
        if (result != ESP_OK) {
            break;
        }
        size_t offset = 0;
        while (offset < length && fill(&reader)) {
            size_t count = reader.used - reader.next;
            if (count > length - offset) {
                count = length - offset;
            }
            memcpy(image + offset, reader.chunk + reader.next, count);
            reader.next += count;
            offset += count;
        }
        if (offset != length) {
            panel_video_discard(image);
            break;
        }
        start = esp_timer_get_time();
        panel_video_submit(image, length);
        int64_t now = esp_timer_get_time();
        submit_us += now - start;
        ++interval_frames;
        interval_bytes += length;
        if (now - interval_start >= 5000000) {
            p4_sdio_socket_stats_t socket = p4_sdio_socket_take_stats();
            ESP_LOGI(TAG, "Pipeline dt_ms=%" PRId64 " frames=%u jpeg_bytes=%zu http_us=%" PRIu64
                     " sdio_read_us=%" PRIu64 " credit_us=%" PRIu64 " credit_calls=%" PRIu32
                     " credit_repeats=%" PRIu32 " credit_errors=%" PRIu32 " queued=%zu jpeg_wait_us=%" PRIu64 " submit_us=%" PRIu64,
                     (now - interval_start) / 1000, interval_frames, interval_bytes, reader.http_read_us,
                     socket.receive_us, socket.credit_us, socket.credit_calls, socket.credit_repeats, socket.credit_failures,
                     socket.queued, jpeg_wait_us, submit_us);
            interval_start = now;
            interval_frames = 0;
            interval_bytes = 0;
            reader.http_read_us = 0;
            jpeg_wait_us = 0;
            submit_us = 0;
        }
    }
    esp_http_client_cleanup(reader.http);
    esp_transport_destroy(transport);
    return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;
}

static esp_err_t load_url(char *url, size_t size)
{
    nvs_handle_t settings;
    ESP_RETURN_ON_ERROR(nvs_open("viewer", NVS_READWRITE, &settings), TAG, "Open viewer settings");
    size_t length = size;
    esp_err_t err = nvs_get_str(settings, "url", url, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = usb_config_line("Waiting for an MJPEG stream URL", url, size, 300000);
        if (err == ESP_OK && strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) {
            err = ESP_ERR_INVALID_ARG;
        }
        if (err == ESP_OK) {
            err = nvs_set_str(settings, "url", url);
        }
        if (err == ESP_OK) {
            err = nvs_commit(settings);
        }
    }
    nvs_close(settings);
    return err;
}

void app_main(void)
{
    static char url[384];
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(panel_video_init());
    ESP_ERROR_CHECK(esp_hosted_init());
    ESP_ERROR_CHECK(esp_hosted_connect_to_slave());
    ESP_ERROR_CHECK(esp_hosted_send_custom_data(MSG_START, NULL, 0));
    ESP_ERROR_CHECK(load_url(url, sizeof(url)));
    for (;;) {
        esp_err_t result = show_stream(url);
        ESP_LOGW(TAG, "Stream ended: %s. Retrying.", esp_err_to_name(result));
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
}
