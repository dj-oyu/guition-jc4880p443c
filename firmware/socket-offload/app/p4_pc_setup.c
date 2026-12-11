#include "p4_pc_setup.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "offload_wire.h"
#include "p4_agent_runtime.h"
#include "p4_agent_view.h"
#include "p4_launcher.h"
#ifdef GUITION_PROBE_SFTP
#include "p4_probe.h"
#endif
#include "p4_sdio_socket.h"
#include "usb_config_line.h"

enum { LINE_SIZE = 4096, JSON_SIZE = 3072 };
static const char *const tag = "pc_setup";
static _Atomic bool busy;
static _Atomic(const char *) status = "Connect the P4 USB port and run the PC wizard.";

static const char *field(const cJSON *object, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

static int setup_wifi(const cJSON *wifi)
{
#ifdef GUITION_NO_C6
    (void)wifi;
    return ENOTSUP;
#else
    const char *ssid = field(wifi, "ssid");
    const char *password = field(wifi, "password");
    offload_wifi_config_t config = {0};
    if (!ssid || !*ssid || strlen(ssid) >= sizeof(config.ssid) ||
        !password || strlen(password) >= sizeof(config.password)) {
        return EINVAL;
    }
    strcpy(config.ssid, ssid);
    strcpy(config.password, password);
    const int submitted = p4_sdio_configure(OFFLOAD_WIFI_CONFIG, &config, sizeof(config));
    mbedtls_platform_zeroize(&config, sizeof(config));
    if (submitted) {
        return -submitted;
    }
    const int64_t deadline = esp_timer_get_time() + 20000000;
    while (esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(250));
        const int current = p4_sdio_configure(OFFLOAD_WIFI_STATUS, NULL, 0);
        if (current == OFFLOAD_CONFIG_CONNECTED) {
            return 0;
        }
        if (current == OFFLOAD_CONFIG_FAILED) {
            return EHOSTUNREACH;
        }
    }
    return ETIMEDOUT;
#endif
}

static void wipe_field(cJSON *object, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (cJSON_IsString(item)) {
        mbedtls_platform_zeroize(item->valuestring, strlen(item->valuestring));
    }
}

static int setup_relay(const cJSON *relay)
{
#ifdef GUITION_PROBE_SFTP
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(relay, "port");
    const cJSON *tools = cJSON_GetObjectItemCaseSensitive(relay, "tools");
    if (!cJSON_IsNumber(port) || port->valueint < 1 || port->valueint > UINT16_MAX ||
        port->valuedouble != port->valueint || (tools && !cJSON_IsBool(tools))) return EINVAL;
    return p4_probe_save_relay(field(relay, "host"), (unsigned)port->valueint, field(relay, "token"),
                               cJSON_IsTrue(tools));
#else
    (void)relay;
    return ENOTSUP;
#endif
}

static void setup(void *context)
{
    (void)context;
    char *line = malloc(LINE_SIZE);
    unsigned char *json = malloc(JSON_SIZE);
    size_t size = 0;
    cJSON *root = NULL;
    if (line && json && usb_config_pc_setup(line, LINE_SIZE, 90000) == ESP_OK &&
        !mbedtls_base64_decode(json, JSON_SIZE - 1, &size, (const unsigned char *)line, strlen(line))) {
        json[size] = 0;
        root = cJSON_ParseWithLengthOpts((const char *)json, size + 1, NULL, true);
    }
    if (line) {
        mbedtls_platform_zeroize(line, LINE_SIZE);
        free(line);
    }
    if (json) {
        mbedtls_platform_zeroize(json, JSON_SIZE);
        free(json);
    }

    cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    cJSON *model = cJSON_GetObjectItemCaseSensitive(root, "model");
    cJSON *relay = cJSON_GetObjectItemCaseSensitive(root, "relay");
    const cJSON *check = cJSON_GetObjectItemCaseSensitive(root, "verify_model");
    if (cJSON_IsTrue(check) && !wifi && !model && !relay) {
        atomic_store(&status, "Checking the saved model...");
        p4_launcher_redraw();
        const int result = p4_agent_turn_pending() ? EBUSY : p4_agent_check_model();
        ESP_LOGI(tag, "GUITION PC SETUP V1 VERIFY code=%d", result);
        atomic_store(&status, result ? "Model check failed. See the PC wizard." : "Model connection verified.");
    } else if (!cJSON_IsObject(root) || check || (!wifi && !model && !relay) ||
        (wifi && !cJSON_IsObject(wifi)) || (model && !cJSON_IsObject(model)) ||
        (relay && !cJSON_IsObject(relay))) {
        ESP_LOGW(tag, "GUITION PC SETUP V1 INVALID");
        atomic_store(&status, "Setup timed out or received invalid data.");
    } else {
        atomic_store(&status, "Applying settings...");
        p4_launcher_redraw();
        const int wifi_result = wifi ? setup_wifi(wifi) : -1;
        const int model_result = model ? p4_agent_save_model(
            field(model, "provider"), field(model, "name"), field(model, "key"),
            field(model, "endpoint")) : -1;
        const int relay_result = relay ? setup_relay(relay) : -1;
        if (relay) {
            ESP_LOGI(tag, "GUITION PC SETUP V1 RESULT wifi=%d model=%d relay=%d",
                     wifi_result, model_result, relay_result);
        } else {
            ESP_LOGI(tag, "GUITION PC SETUP V1 RESULT wifi=%d model=%d", wifi_result, model_result);
        }
        atomic_store(&status, wifi_result > 0 || model_result > 0 || relay_result > 0 ?
                     "Check the result in the PC wizard." : model || relay ?
                     "Saved. Restart the GUITION." : "Wi-Fi connected.");
    }
    wipe_field(wifi, "password");
    wipe_field(model, "key");
    wipe_field(relay, "token");
    cJSON_Delete(root);
    atomic_store(&busy, false);
    p4_launcher_redraw();
    vTaskDelete(NULL);
}

bool p4_pc_setup_busy(void)
{
    return atomic_load(&busy);
}

const char *p4_pc_setup_status(void)
{
    return atomic_load(&status);
}

void p4_pc_setup_start(void)
{
    if (atomic_exchange(&busy, true)) {
        return;
    }
    atomic_store(&status, "Waiting for the PC wizard...");
    if (xTaskCreate(setup, "pc_setup", 12288, NULL, 3, NULL) != pdPASS) {
        atomic_store(&status, "Could not start PC Setup.");
        atomic_store(&busy, false);
    }
}
