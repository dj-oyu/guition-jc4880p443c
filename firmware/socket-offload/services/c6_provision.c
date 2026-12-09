#include "c6_provision.h"

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "offload_wire.h"

static _Atomic int wifi_status;
static _Atomic bool got_ip, auth_waiting, key_ready;
static wifi_config_t candidate;
static char pending_key[OFFLOAD_AUTH_MAX + 1];

static void on_ip(void *context, esp_event_base_t base, int32_t id, void *data)
{
    atomic_store(&got_ip, true);
}

esp_err_t c6_provision_init(void)
{
    return esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL);
}

static bool wait_for_ip(void)
{
    for (unsigned i = 0; i < 150; ++i) {
        if (atomic_load(&got_ip)) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

static void apply_wifi(void *unused)
{
    wifi_config_t previous = {0};
    const esp_err_t saved = esp_wifi_get_config(WIFI_IF_STA, &previous);
    bool connected = false;
    if (saved == ESP_OK && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK) {
        if (esp_wifi_stop() == ESP_OK) {
            atomic_store(&got_ip, false);
            if (esp_wifi_set_config(WIFI_IF_STA, &candidate) == ESP_OK &&
                esp_wifi_start() == ESP_OK) {
                esp_wifi_connect();
                if (wait_for_ip() && esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK &&
                    esp_wifi_set_config(WIFI_IF_STA, &candidate) == ESP_OK) {
                    connected = true;
                }
            }
        }
        if (!connected) {
            esp_wifi_stop();
            esp_wifi_set_storage(WIFI_STORAGE_FLASH);
            esp_wifi_set_config(WIFI_IF_STA, &previous);
            if (esp_wifi_start() == ESP_OK && previous.sta.ssid[0]) {
                esp_wifi_connect();
            }
        }
    }
    mbedtls_platform_zeroize(&previous, sizeof(previous));
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    atomic_store(&wifi_status, connected ? OFFLOAD_CONFIG_CONNECTED : OFFLOAD_CONFIG_FAILED);
    vTaskDelete(NULL);
}

static int submit_wifi(const uint8_t *data, size_t size)
{
    if (size != sizeof(offload_wifi_config_t)) {
        return -EINVAL;
    }
    const offload_wifi_config_t *input = (const offload_wifi_config_t *)data;
    const size_t ssid = strnlen(input->ssid, sizeof(input->ssid));
    const size_t password = strnlen(input->password, sizeof(input->password));
    if (!ssid || ssid > 32 || password > 64 || (password && password < 8)) {
        return -EINVAL;
    }
    if (password == 64) {
        for (size_t i = 0; i < password; ++i) {
            if (!isxdigit((unsigned char)input->password[i])) {
                return -EINVAL;
            }
        }
    }
    if (atomic_load(&wifi_status) == OFFLOAD_CONFIG_WORKING) {
        return -EBUSY;
    }
    candidate = (wifi_config_t){0};
    memcpy(candidate.sta.ssid, input->ssid, ssid);
    memcpy(candidate.sta.password, input->password, password);
    candidate.sta.threshold.authmode = password ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    atomic_store(&wifi_status, OFFLOAD_CONFIG_WORKING);
    if (xTaskCreate(apply_wifi, "wifi_settings", 3072, NULL, 4, NULL) != pdPASS) {
        mbedtls_platform_zeroize(&candidate, sizeof(candidate));
        atomic_store(&wifi_status, OFFLOAD_CONFIG_FAILED);
        return -ENOMEM;
    }
    return 0;
}

int c6_provision_command(microlink_t *tailnet, uint16_t op, const uint8_t *data, size_t size)
{
    switch (op) {
    case OFFLOAD_WIFI_CONFIG:
        return submit_wifi(data, size);
    case OFFLOAD_AUTH_KEY:
        if (size <= 11 || size > OFFLOAD_AUTH_MAX || memcmp(data, "tskey-auth-", 11)) {
            return -EINVAL;
        }
        for (size_t i = 11; i < size; ++i) {
            if (data[i] <= 32 || data[i] > 126) {
                return -EINVAL;
            }
        }
        if (!tailnet) {
            return -ENODEV;
        }
        if (microlink_is_connected(tailnet)) {
            return -EALREADY;
        }
        if (!atomic_load(&auth_waiting)) {
            return -EAGAIN;
        }
        if (atomic_load(&key_ready)) {
            return -EBUSY;
        }
        memcpy(pending_key, data, size);
        pending_key[size] = 0;
        atomic_store(&key_ready, true);
        return 0;
    case OFFLOAD_WIFI_STATUS: {
        const int status = atomic_load(&wifi_status);
        if (status == OFFLOAD_CONFIG_FAILED || status == OFFLOAD_CONFIG_WORKING) {
            return status;
        }
        wifi_ap_record_t ap;
        return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? OFFLOAD_CONFIG_CONNECTED : OFFLOAD_CONFIG_IDLE;
    }
    case OFFLOAD_AUTH_STATUS:
        return tailnet && microlink_is_connected(tailnet) ? OFFLOAD_CONFIG_CONNECTED :
            atomic_load(&auth_waiting) && !atomic_load(&key_ready) ? OFFLOAD_CONFIG_KEY_NEEDED :
            OFFLOAD_CONFIG_WORKING;
    default:
        return -EINVAL;
    }
}

bool c6_provision_take_key(char *out, size_t size)
{
    if (size < sizeof(pending_key) || !atomic_load(&key_ready)) {
        return false;
    }
    memcpy(out, pending_key, sizeof(pending_key));
    mbedtls_platform_zeroize(pending_key, sizeof(pending_key));
    atomic_store(&key_ready, false);
    return true;
}

void c6_provision_auth_waiting(bool waiting)
{
    atomic_store(&auth_waiting, waiting);
}
