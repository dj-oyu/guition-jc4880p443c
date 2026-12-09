#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "microlink.h"
#include "mjpeg_probe.h"
#include "nvs_flash.h"

#ifndef CONFIG_GUITION_TAILNET_CONNECT
#define CONFIG_GUITION_TAILNET_CONNECT 0
#endif
#ifndef CONFIG_GUITION_SHOW_LOGIN_URL
#define CONFIG_GUITION_SHOW_LOGIN_URL 0
#endif

_Static_assert(sizeof(CONFIG_GUITION_WIFI_SSID) <= 33, "Wi-Fi SSID must be at most 32 bytes");
_Static_assert(sizeof(CONFIG_GUITION_WIFI_PASSWORD) <= 65, "Wi-Fi password must be at most 64 bytes");

static const char *TAG = "guition_tailnet";
static const EventBits_t GOT_IP = BIT0;
static EventGroupHandle_t events;

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(events, GOT_IP);
    } else if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        xEventGroupClearBits(events, GOT_IP);
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi connect request: %s", esp_err_to_name(err));
        }
    }
}

static void sync_tls_clock(void)
{
    esp_sntp_config_t ntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("time.cloudflare.com");
    ESP_ERROR_CHECK(esp_netif_sntp_init(&ntp));
    while (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) != ESP_OK) {
        ESP_LOGW(TAG, "Waiting for SNTP before TLS");
    }
}

void app_main(void)
{
    if (!CONFIG_GUITION_WIFI_SSID[0]) {
        ESP_LOGI(TAG, "Configure Wi-Fi in the GUITION tailnet menu");
        return;
    }

    ESP_ERROR_CHECK(nvs_flash_init());
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    wifi_config_t wifi = {
        .sta = {
            .ssid = CONFIG_GUITION_WIFI_SSID,
            .password = CONFIG_GUITION_WIFI_PASSWORD,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
            .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
    xEventGroupWaitBits(events, GOT_IP, pdFALSE, pdFALSE, portMAX_DELAY);
    ESP_LOGI(TAG, "Underlay ready via ESP-Hosted");
    if (CONFIG_GUITION_PLAIN_MJPEG_URL[0]) {
        if (!strncmp(CONFIG_GUITION_PLAIN_MJPEG_URL, "https://", sizeof("https://") - 1)) {
            sync_tls_clock();
        }
        ESP_ERROR_CHECK(mjpeg_probe(CONFIG_GUITION_PLAIN_MJPEG_URL));
        return;
    }

    const microlink_config_t config = {
        .device_name = CONFIG_GUITION_TAILNET_HOSTNAME,
        .enable_derp = true,
        .enable_stun = true,
        .enable_disco = true,
        .max_peers = 8,
    };
    microlink_t *client = microlink_init(&config);
    ESP_ERROR_CHECK(client ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "Native client initialized; internal heap %u bytes; PSRAM heap %u bytes",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    if (!CONFIG_GUITION_TAILNET_CONNECT) {
        microlink_destroy(client);
        return;
    }

    sync_tls_clock();
    ESP_ERROR_CHECK(microlink_start(client));
    ESP_LOGI(TAG, "Waiting for tailnet registration");
    while (!microlink_is_connected(client)) {
        if (CONFIG_GUITION_SHOW_LOGIN_URL) {
            static char url[MICROLINK_AUTH_URL_MAX];
            static bool shown;
            if (!shown && microlink_get_auth_url(client, url, sizeof(url)) == ESP_OK) {
                ESP_LOGI(TAG, "Open on a trusted device: %s", url);
                shown = true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    char ip[16];
    microlink_ip_to_str(microlink_get_vpn_ip(client), ip);
    ESP_LOGI(TAG, "Tailnet connected: %s", ip);
}
