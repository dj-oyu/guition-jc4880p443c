#include <string.h>

#include "c6_socket_service.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "usb_config_line.h"
#ifdef GUITION_LP_POLY
#include "lp_poly.h"
#endif

static const char *TAG = "socket_offload";
static char auth_key[192];
const void *vpn_probe_tls;

/* The coordinator calls this after the control server authorizes the saved
 * identity. The one-time key is no longer needed on subsequent connections. */
void c6_registration_accepted(void)
{
    mbedtls_platform_zeroize(auth_key, sizeof(auth_key));
}

static esp_err_t start_registration(microlink_t *tailnet, bool enrolled)
{
    esp_err_t err = microlink_start(tailnet);
    if (err != ESP_OK || enrolled) {
        return err;
    }
    /* A node can already be registered even if the initial netmap failed
     * and the previous application never wrote its local enrollment marker. */
    for (unsigned seconds = 0; seconds < 30 && !microlink_is_connected(tailnet); ++seconds) {
        microlink_state_t state = microlink_get_state(tailnet);
        if (state == ML_STATE_NEEDS_LOGIN || state == ML_STATE_AUTH_FAILED) {
            err = microlink_stop(tailnet);
            if (err != ESP_OK) {
                return err;
            }
            err = usb_config_line("Waiting for Tailscale auth key", auth_key, sizeof(auth_key), 300000);
            if (err != ESP_OK || strncmp(auth_key, "tskey-auth-", 11)) {
                mbedtls_platform_zeroize(auth_key, sizeof(auth_key));
                return err != ESP_OK ? err : ESP_ERR_INVALID_ARG;
            }
            return microlink_start(tailnet);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return ESP_OK;
}

static void register_tailnet(void *arg)
{
    microlink_t *tailnet = arg;
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("time.cloudflare.com");
    if (esp_netif_sntp_init(&sntp) != ESP_OK || esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000)) != ESP_OK) {
        ESP_LOGE(TAG, "Time synchronization failed");
        vTaskDelete(NULL);
        return;
    }
    nvs_handle_t storage;
    uint8_t enrolled = 0;
    bool have_storage = nvs_open("offload", NVS_READWRITE, &storage) == ESP_OK;
    if (have_storage) {
        nvs_get_u8(storage, "tailnet", &enrolled);
    }
    esp_err_t registration = start_registration(tailnet, enrolled != 0);
    if (registration != ESP_OK) {
        ESP_LOGW(TAG, "No Tailscale enrollment: %s", esp_err_to_name(registration));
    } else {
        for (int i = 0; i < 90 && !microlink_is_connected(tailnet); ++i) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (microlink_is_connected(tailnet)) {
            ESP_LOGI(TAG, "Tailscale connected");
            if (have_storage && !enrolled &&
                (nvs_set_u8(storage, "tailnet", 1) != ESP_OK || nvs_commit(storage) != ESP_OK)) {
                ESP_LOGW(TAG, "Could not save enrollment marker");
            }
        } else {
            ESP_LOGE(TAG, "Tailscale registration did not complete");
        }
    }
    if (have_storage) {
        nvs_close(storage);
    }
    vTaskDelete(NULL);
}

esp_err_t c6_socket_app_start(void)
{
#ifdef GUITION_LP_POLY
    lp_poly_start();
#endif
    const microlink_config_t config = {
        .device_name = "guition-c6",
        .auth_key = auth_key,
        .enable_derp = true,
        .enable_stun = true,
        .enable_disco = true,
        .streaming_map_fetch = true,
    };
    microlink_t *tailnet = microlink_init(&config);
    esp_err_t err = c6_socket_service_start(tailnet);
    if (err == ESP_OK && tailnet &&
        xTaskCreate(register_tailnet, "tailnet_setup", 4096, tailnet, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start Tailscale setup; LAN is available");
    }
    return err;
}
