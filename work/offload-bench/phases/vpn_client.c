#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "microlink.h"

static const char *TAG = "vpn_phase";
static microlink_t *client;
static microlink_tcp_socket_t *tunnel;
static uint32_t fixture_peer;
static char auth[192];
static uint8_t noise_key[32];

static uint32_t load_config(void)
{
    esp_http_client_config_t config = {
        .url = "http://192.168.4.1:18083/vpn-config", .timeout_ms = 5000,
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    if (!http) {
        return 0;
    }
    char raw[320];
    char noise_hex[65];
    char peer[16];
    long epoch = 0;
    int bytes = 0;
    if (esp_http_client_open(http, 0) == ESP_OK) {
        int64_t length = esp_http_client_fetch_headers(http);
        if (length > 0 && length < sizeof(raw) && esp_http_client_get_status_code(http) == 200) {
            bytes = esp_http_client_read(http, raw, length);
        }
    }
    esp_http_client_cleanup(http);
    if (bytes <= 0 || bytes >= sizeof(raw)) {
        return 0;
    }
    raw[bytes] = 0;
    if (sscanf(raw, "%64s %191s %15s %ld", noise_hex, auth, peer, &epoch) < 3 || strlen(noise_hex) != 64) {
        return 0;
    }
    if (epoch > 0) {
        const struct timeval fixture_clock = { .tv_sec = epoch };
        settimeofday(&fixture_clock, NULL);
    }
    for (unsigned i = 0; i < 32; ++i) {
        unsigned byte;
        if (sscanf(noise_hex + 2 * i, "%2x", &byte) != 1) {
            return 0;
        }
        noise_key[i] = byte;
    }
    return microlink_parse_ip(peer);
}

esp_err_t vpn_open(void)
{
    uint32_t peer = load_config();
    if (!peer) {
        ESP_LOGE(TAG, "Missing local control configuration");
        return ESP_FAIL;
    }
    fixture_peer = peer;
    const microlink_config_t config = {
        .device_name = "c6-offload-lab",
        .auth_key = auth,
        .ctrl_host = "192.168.4.1",
        .ctrl_noise_pubkey = noise_key,
        .streaming_map_fetch = true,
        .max_peers = 2,
        .priority_peer_ip = peer,
        .enable_disco = true,
    };
    ESP_LOGI(TAG, "HEAP before_init=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    client = microlink_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "C6 MicroLink initialization failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "INIT heap_free=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    esp_err_t err = microlink_start(client);
    if (err != ESP_OK) {
        return err;
    }
    int64_t deadline = esp_timer_get_time() + 60000000;
    while (!microlink_is_connected(client)) {
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGE(TAG, "Registration timeout state=%d", microlink_get_state(client));
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    ESP_LOGI(TAG, "ENROLLED peers=%u heap_free=%u heap_min=%u", (unsigned)microlink_get_peer_count(client),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        tunnel = microlink_tcp_connect(client, peer, 18083, 9000);
        if (tunnel) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (!tunnel) {
        ESP_LOGE(TAG, "No Tailnet TCP connection to fixture");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t vpn_request(void)
{
    static const char request[] = "GET /stream HTTP/1.0\r\nHost: fixture:18083\r\nConnection: close\r\n\r\n";
    return microlink_tcp_send(tunnel, request, sizeof(request) - 1);
}

esp_err_t vpn_wait_direct(void)
{
    const int64_t start = esp_timer_get_time();
    ESP_LOGI(TAG, "Waiting for the automatic UDP upgrade");
    while (esp_timer_get_time() - start < 45000000) {
        for (int i = 0; i < microlink_get_peer_count(client); ++i) {
            microlink_peer_info_t info;
            if (microlink_get_peer_info(client, i, &info) == ESP_OK && info.direct_path) {
                ESP_LOGI(TAG, "Automatic direct UDP ready; wait_ms=%lld",
                         (long long)((esp_timer_get_time() - start) / 1000));
                return ESP_OK;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t vpn_prime_direct(void)
{
    static const char request[] = "GET /warm-up HTTP/1.0\r\nHost: fixture:18083\r\nConnection: close\r\n\r\n";
    esp_err_t result = microlink_tcp_send(tunnel, request, sizeof(request) - 1);
    if (result != ESP_OK) {
        return result;
    }
    uint8_t buffer[1024];
    size_t received = 0;
    int count;
    while ((count = microlink_tcp_recv(tunnel, buffer, sizeof(buffer), 8000)) > 0) {
        received += count;
    }
    microlink_tcp_close(tunnel);
    tunnel = NULL;
    if (received < 65536) {
        return ESP_FAIL;
    }
    tunnel = microlink_tcp_connect(client, fixture_peer, 18083, 9000);
    return tunnel ? ESP_OK : ESP_FAIL;
}

int vpn_read(uint8_t *buffer, size_t size)
{
    return microlink_tcp_recv(tunnel, buffer, size, 8000);
}

void vpn_close(void)
{
    if (tunnel) {
        microlink_tcp_close(tunnel);
        tunnel = NULL;
    }
}
