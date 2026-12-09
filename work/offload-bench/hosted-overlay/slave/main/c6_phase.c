#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "lwip/sockets.h"

#include "frame_wire.h"
#include "mjpeg_probe.h"

#define SERVER "192.168.4.1"
#define PORT 18083
#define URL "http://" SERVER ":18083"

static const char *TAG = "c6_phase";
esp_err_t guition_bulk_send(uint8_t *data, size_t length);

static struct {
    jpeg_chunk_t header;
    uint8_t bytes[1460];
} wire;

static int read_phase(void)
{
    esp_http_client_config_t config = { .url = URL "/phase", .timeout_ms = 5000 };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    if (!http) {
        return -1;
    }
    int phase = -1;
    if (esp_http_client_open(http, 0) == ESP_OK &&
        esp_http_client_fetch_headers(http) == 1 && esp_http_client_get_status_code(http) == 200) {
        char digit;
        if (esp_http_client_read(http, &digit, 1) == 1) {
            phase = digit - '0';
        }
    }
    esp_http_client_cleanup(http);
    return phase;
}

static int open_tcp(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = inet_addr(SERVER),
    };
    struct timeval timeout = { .tv_sec = 8 };
    static const char request[] = "GET /stream HTTP/1.0\r\nHost: " SERVER "\r\nConnection: close\r\n\r\n";
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        send(fd, request, sizeof(request) - 1, 0) != sizeof(request) - 1) {
        close(fd);
        return -1;
    }
    return fd;
}

static esp_err_t relay(bool remove_http_headers)
{
    const esp_http_client_config_t config = { .url = URL "/stream", .timeout_ms = 8000 };
    esp_http_client_handle_t http = NULL;
    int fd = -1;
    esp_err_t result = ESP_FAIL;
    if (remove_http_headers) {
        http = esp_http_client_init(&config);
        if (!http || esp_http_client_open(http, 0) != ESP_OK ||
            esp_http_client_fetch_headers(http) < 0 || esp_http_client_get_status_code(http) != 200) {
            // The fixture uses Content-Length so that successful header parsing is observable.
            goto done;
        }
    } else {
        fd = open_tcp();
        if (fd < 0) {
            goto done;
        }
    }

    uint32_t offset = 0;
    for (;;) {
        int count = http ? esp_http_client_read(http, (char *)wire.bytes, sizeof(wire.bytes))
                         : recv(fd, wire.bytes, sizeof(wire.bytes), 0);
        if (count <= 0) {
            if (count == 0 && offset != 0) {
                ESP_LOGI(TAG, "RELAY DONE bytes=%" PRIu32 " heap_min=%u", offset,
                         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
                result = ESP_OK;
            }
            break;
        }
        wire.header = (jpeg_chunk_t){0, 0, offset, esp_rom_crc32_le(0, wire.bytes, count)};
        if (guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + count) != ESP_OK) {
            break;
        }
        offset += count;
    }
done:
    if (http) {
        esp_http_client_cleanup(http);
    }
    if (fd >= 0) {
        close(fd);
    }
    return result;
}

esp_err_t phase_bench_start(void)
{
    int phase = read_phase();
    ESP_RETURN_ON_FALSE(phase >= 1 && phase <= 3, ESP_ERR_INVALID_ARG, TAG, "Missing benchmark phase");
    wire.header = (jpeg_chunk_t){0, (uint32_t)phase, UINT32_MAX, 0};
    wire.bytes[0] = 0;
    ESP_LOGI(TAG, "BEGIN phase=%d heap_free=%u", phase,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    ESP_RETURN_ON_ERROR(guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + 1), TAG, "Phase marker failed");
    if (phase == 3) {
        return mjpeg_probe(URL "/stream");
    }
    return relay(phase == 2);
}
