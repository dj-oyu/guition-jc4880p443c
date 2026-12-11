#include <string.h>

#include "c6_socket_service.h"
#include "c6_provision.h"
#include "c6_p4_wake.h"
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

#ifdef GUITION_TAILNET_ACCEPT_PROBE
void c6_tailnet_probe_update(uint32_t vpn_ip);
#endif
#ifdef GUITION_TAILNET_ACCEPT_OTA_TRIAL
void c6_tailnet_probe_schedule_restore(void);
#endif

/* The coordinator calls this after the control server authorizes the saved
 * identity. The one-time key is no longer needed on subsequent connections. */
void c6_registration_accepted(void)
{
    mbedtls_platform_zeroize(auth_key, sizeof(auth_key));
}

static void register_tailnet(void *arg)
{
    microlink_t *tailnet = arg;
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("time.cloudflare.com");
    if (esp_netif_sntp_init(&sntp) != ESP_OK) {
        ESP_LOGE(TAG, "Time synchronization setup failed");
        vTaskDelete(NULL);
        return;
    }
    while (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) != ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    bool logged_in = false;
    for (;;) {
        if (microlink_start(tailnet) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        bool needs_key = false;
        for (;;) {
            const microlink_state_t state = microlink_get_state(tailnet);
            needs_key = state == ML_STATE_NEEDS_LOGIN || state == ML_STATE_AUTH_FAILED;
            if (needs_key || state == ML_STATE_ERROR) {
                break;
            }
            if (microlink_is_connected(tailnet) && !logged_in) {
                ESP_LOGI(TAG, "Tailscale connected");
                logged_in = true;
            }
#ifdef GUITION_TAILNET_ACCEPT_PROBE
            c6_tailnet_probe_update(microlink_is_connected(tailnet) ?
                                    microlink_get_vpn_ip(tailnet) : 0);
#endif
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
#ifdef GUITION_TAILNET_ACCEPT_PROBE
        c6_tailnet_probe_update(0);
#endif
        while (microlink_stop(tailnet) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        logged_in = false;
        mbedtls_platform_zeroize(auth_key, sizeof(auth_key));
        if (!needs_key) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        c6_provision_auth_waiting(true);
        do {
            if (usb_config_line_poll("Waiting for Tailscale auth key", auth_key, sizeof(auth_key),
                                     300000, c6_provision_take_key) == ESP_OK &&
                !strncmp(auth_key, "tskey-auth-", 11) && auth_key[11]) {
                break;
            }
            mbedtls_platform_zeroize(auth_key, sizeof(auth_key));
        } while (true);
        c6_provision_auth_waiting(false);
    }
}

esp_err_t c6_socket_app_start(void)
{
#ifdef GUITION_TAILNET_ACCEPT_OTA_TRIAL
    c6_tailnet_probe_schedule_restore();
#endif
#ifdef GUITION_LP_POLY
    lp_poly_start();
#endif
    const esp_err_t wake = c6_p4_wake_init();
    if (wake != ESP_OK) {
        return wake;
    }
    const esp_err_t provision = c6_provision_init();
    if (provision != ESP_OK) {
        return provision;
    }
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
