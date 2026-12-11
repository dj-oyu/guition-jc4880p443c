#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_check.h"
#include "esp_http_client.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mjpeg_multipart.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "p4_panel.h"
#include "p4_launcher.h"
#ifdef GUITION_PANEL_LAUNCHER
#include "p4_agent_view.h"
#include "p4_workspace.h"
#endif
#ifdef GUITION_PROBE_SFTP
#include "p4_probe.h"
#endif
#include "p4_rss.h"
#include "p4_standby.h"
#include "p4_sdio_socket.h"
#include "p4_socket_transport.h"
#include "p4_video_hud.h"
#include "usb_config_line.h"

#ifdef GUITION_C6_OTA_TRIAL
void p4_c6_ota_trial(void);
#endif

static const char *TAG = "mjpeg_viewer";

typedef struct {
    esp_http_client_handle_t http;
    uint64_t http_read_us;
    unsigned page;
} http_reader_t;

static int read_http(void *context, void *data, size_t capacity)
{
    http_reader_t *http = context;
    if (http->page != p4_launcher_epoch()) {
        return -1;
    }
    const int64_t start = esp_timer_get_time();
    const int count = esp_http_client_read(http->http, data, capacity);
    http->http_read_us += esp_timer_get_time() - start;
    return count;
}

enum { BOUNDARY_CAPACITY = 80 };

static esp_err_t on_header(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(event->header_key, "Content-Type")) {
        mjpeg_boundary_from_content_type(event->header_value, event->user_data, BOUNDARY_CAPACITY);
    }
    return ESP_OK;
}

static esp_err_t show_stream(const char *url)
{
    static mjpeg_reader_t reader;
    http_reader_t http = { .page = p4_launcher_epoch() };
    char boundary[BOUNDARY_CAPACITY] = {0};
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
    http.http = esp_http_client_init(&config);
    if (!http.http) {
        esp_transport_destroy(transport);
        return ESP_ERR_NO_MEM;
    }
    mjpeg_reader_init(&reader, read_http, &http);
    esp_err_t result = esp_http_client_open(http.http, 0);
    if (result == ESP_OK) {
        esp_http_client_fetch_headers(http.http);
        if (esp_http_client_get_status_code(http.http) != 200 || !boundary[0]) {
            result = ESP_ERR_INVALID_RESPONSE;
        }
    }
    unsigned interval_frames = 0;
    size_t interval_bytes = 0;
    uint64_t jpeg_wait_us = 0;
    uint64_t submit_us = 0;
    http.http_read_us = 0;
    p4_sdio_socket_take_stats();
    int64_t interval_start = esp_timer_get_time();
    size_t length;
    while (result == ESP_OK && mjpeg_read_frame_header(&reader, boundary, P4_PANEL_JPEG_CAPACITY, &length)) {
        uint8_t *image;
        int64_t start = esp_timer_get_time();
        result = panel_video_acquire(&image);
        jpeg_wait_us += esp_timer_get_time() - start;
        if (result != ESP_OK) {
            break;
        }
        if (!mjpeg_read_bytes(&reader, image, length)) {
            panel_video_discard(image);
            break;
        }
        if (http.page != p4_launcher_epoch()) {
            panel_video_discard(image);
            break;
        }
        start = esp_timer_get_time();
        p4_video_hud_received(length);
        panel_video_submit(image, length);
        int64_t now = esp_timer_get_time();
        submit_us += now - start;
        ++interval_frames;
        interval_bytes += length;
#ifdef GUITION_FRAME_TIMING
        if (now - interval_start >= 5000000) {
            p4_sdio_socket_stats_t socket = p4_sdio_socket_take_stats();
            ESP_LOGI(TAG, "Pipeline dt_ms=%" PRId64 " frames=%u jpeg_bytes=%zu http_us=%" PRIu64
                     " sdio_read_us=%" PRIu64 " credit_us=%" PRIu64 " credit_calls=%" PRIu32
                     " credit_repeats=%" PRIu32 " credit_errors=%" PRIu32 " queued=%zu jpeg_wait_us=%" PRIu64 " submit_us=%" PRIu64,
                     (now - interval_start) / 1000, interval_frames, interval_bytes, http.http_read_us,
                     socket.receive_us, socket.credit_us, socket.credit_calls, socket.credit_repeats, socket.credit_failures,
                     socket.queued, jpeg_wait_us, submit_us);
            interval_start = now;
            interval_frames = 0;
            interval_bytes = 0;
            http.http_read_us = 0;
            jpeg_wait_us = 0;
            submit_us = 0;
        }
#else
        (void)now;
        (void)interval_start;
        (void)interval_frames;
        (void)interval_bytes;
        (void)jpeg_wait_us;
        (void)submit_us;
#endif
    }
    esp_http_client_cleanup(http.http);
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
#ifdef GUITION_C6_OTA_TRIAL
    p4_c6_ota_trial();
    return;
#endif
    p4_standby_prepare_boot();
#if defined(GUITION_PANEL_LAUNCHER) && !defined(GUITION_STANDBY_BENCH)
    p4_workspace_mount();
#endif
#ifdef GUITION_PROBE_SFTP
    const bool probe = p4_probe_prepare();
#endif
#ifdef GUITION_STANDBY_BENCH
    const esp_err_t bench_link = p4_sdio_link_start();
    if (bench_link != ESP_OK) {
        ESP_LOGE(TAG, "STAGE deep FAIL: SDIO recovery: %s", esp_err_to_name(bench_link));
        return;
    }
    p4_standby_bench_gpio();
#endif
    ESP_ERROR_CHECK(panel_video_init());
    p4_video_hud_start();
#ifdef GUITION_STANDBY_BENCH
    p4_standby_bench_display();
#elif !defined(GUITION_NO_C6)
    const esp_err_t link = p4_sdio_link_start();
    if (link != ESP_OK) {
        ESP_LOGW(TAG, "C6 unavailable at startup; P4 is running offline");
    }
#endif
#ifdef GUITION_PROBE_SFTP
    if (probe && p4_sdio_link_ready()) {
        p4_launcher_show_probe();
    }
#endif
    for (;;) {
#ifdef GUITION_PANEL_LAUNCHER
        const unsigned page = p4_launcher_epoch();
        if (!(page & 1)) {
            if (!p4_launcher_probe_service()) {
                p4_agent_service();
                if (!p4_agent_turn_pending()) {
                    p4_standby_service();
                    p4_rss_service();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
        if (p4_agent_turn_pending()) {
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
#endif
        if (!p4_sdio_link_ready()) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (!url[0] && load_url(url, sizeof(url)) != ESP_OK) {
            url[0] = '\0';
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
#ifdef GUITION_PANEL_LAUNCHER
        if (page != p4_launcher_epoch()) {
            continue;
        }
#endif
        esp_err_t result = show_stream(url);
#ifdef GUITION_PANEL_LAUNCHER
        if (page != p4_launcher_epoch()) {
            continue;
        }
#endif
        ESP_LOGW(TAG, "Stream ended: %s. Retrying.", esp_err_to_name(result));
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
}
