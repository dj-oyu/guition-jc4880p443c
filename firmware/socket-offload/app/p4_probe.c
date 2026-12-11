#include "p4_probe.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "p4_agent_runtime.h"
#include "p4_sdio_socket.h"
#include "p4_socket_transport.h"
#include "p4_workspace.h"
#include "probe_sftp.h"

#define CONFIG_PATH P4_SD_ROOT "/probe.cfg"
enum {
    TOKEN_LENGTH = 64, CONNECT_MS = 8000, WAIT_MS = 60000, SESSION_MS = 180000,
    READ_SLICE_MS = 250, RETRY_MS = 1000
};

static const char *const tag = "probe_sftp";
static const probe_workspace_t *workspace;
typedef struct {
    uint32_t version;
    uint16_t port;
    uint8_t tools;
    char host[254];
    char token[TOKEN_LENGTH + 1];
} relay_settings_t;
static relay_settings_t relay;
static bool configured;
static atomic_bool requested, running;
static _Atomic p4_probe_state_t state;

static bool valid_relay(const char *host, unsigned port, const char *token)
{
    if (!host || !token || !port || port > UINT16_MAX) return false;
    const size_t length = strnlen(host, sizeof(relay.host));
    return length > 7 && length < sizeof(relay.host) && !strcmp(host + length - 7, ".ts.net") &&
           strspn(host, "abcdefghijklmnopqrstuvwxyz0123456789.-") == length &&
           strnlen(token, sizeof(relay.token)) == TOKEN_LENGTH &&
           strspn(token, "0123456789abcdef") == TOKEN_LENGTH;
}

esp_err_t p4_probe_save_relay(const char *host, unsigned port, const char *token, bool tools)
{
    if (!valid_relay(host, port, token)) return ESP_ERR_INVALID_ARG;
    relay_settings_t saved = { .version = 1, .port = (uint16_t)port, .tools = tools };
    strcpy(saved.host, host);
    strcpy(saved.token, token);
    nvs_handle_t handle;
    esp_err_t error = nvs_open("probe", NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_blob(handle, "relay", &saved, sizeof(saved));
        if (error == ESP_OK) error = nvs_commit(handle);
        nvs_close(handle);
    }
    mbedtls_platform_zeroize(&saved, sizeof(saved));
    return error;
}

static bool load_card_config(void)
{
    FILE *file = fopen(CONFIG_PATH, "rb");
    if (!file) {
        return false;
    }
    char port[10], host[sizeof(relay.host) + 2], token[sizeof(relay.token) + 2];
    const bool loaded = p4_workspace_config_line(file, host, sizeof(host)) &&
                        p4_workspace_config_line(file, port, sizeof(port)) &&
                        p4_workspace_config_line(file, token, sizeof(token));
    char mode[16];
    const bool tools = loaded && p4_workspace_config_line(file, mode, sizeof(mode)) &&
                       !strcmp(mode, "tools");
    fclose(file);
    const unsigned long number = loaded && strspn(port, "0123456789") == strlen(port) ?
        strtoul(port, NULL, 10) : 0;
    const bool valid = loaded && number <= UINT16_MAX && valid_relay(host, (unsigned)number, token);
    if (valid) {
        strcpy(relay.host, host);
        strcpy(relay.token, token);
        relay.port = (uint16_t)number;
        relay.tools = tools;
    }
    mbedtls_platform_zeroize(token, sizeof(token));
    return valid;
}

static bool load_config(void)
{
    size_t size = sizeof(relay);
    nvs_handle_t handle;
    esp_err_t error = nvs_open("probe", NVS_READONLY, &handle);
    if (error == ESP_OK) {
        error = nvs_get_blob(handle, "relay", &relay, &size);
        nvs_close(handle);
    }
    if (error == ESP_ERR_NVS_NOT_FOUND) return load_card_config();
    if (error == ESP_OK && size == sizeof(relay) && relay.version == 1 && relay.tools <= 1 &&
        valid_relay(relay.host, relay.port, relay.token)) return true;
    mbedtls_platform_zeroize(&relay, sizeof(relay));
    return false;
}

bool p4_probe_prepare(void)
{
    workspace = p4_workspace();
    if (!workspace || !load_config()) {
        atomic_store(&state, P4_PROBE_UNCONFIGURED);
        return false;
    }
    configured = true;
    ESP_LOGI(tag, "SFTP workspace %s, relay %s:%u", workspace->root, relay.host, relay.port);
    return true;
}

static int relay_read(esp_transport_handle_t transport, void *buffer, size_t size, int timeout_ms)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&requested)) {
        const int64_t left_us = deadline - esp_timer_get_time();
        if (left_us <= 0) {
            break;
        }
        const int slice = left_us > READ_SLICE_MS * 1000 ? READ_SLICE_MS : (int)((left_us + 999) / 1000);
        const int count = esp_transport_read(transport, buffer, size, slice);
        if (count != ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT) {
            return count;
        }
    }
    return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
}

static int tunnel_read(void *context, void *buffer, size_t size)
{
    return relay_read(context, buffer, size, SESSION_MS);
}

static int tunnel_write(void *context, void *buffer, size_t size)
{
    return atomic_load(&requested) ? esp_transport_write(context, buffer, size, CONNECT_MS) : -1;
}

static bool send_token(esp_transport_handle_t transport)
{
    for (int sent = 0; sent < TOKEN_LENGTH;) {
        const int count = tunnel_write(transport, relay.token + sent, TOKEN_LENGTH - sent);
        if (count <= 0) {
            return false;
        }
        sent += count;
    }
    return true;
}

static void serve(void *context)
{
    (void)context;
    while (atomic_load(&requested)) {
        atomic_store(&state, P4_PROBE_CONNECTING);
        esp_transport_handle_t transport = p4_socket_transport_init(true);
        if (transport) {
            if (esp_transport_connect(transport, relay.host, relay.port, CONNECT_MS) >= 0 && send_token(transport)) {
                char signal;
                if (relay_read(transport, &signal, 1, CONNECT_MS) == 1 && signal == 'R') {
                    atomic_store(&state, P4_PROBE_WAITING);
                    const int received = relay_read(transport, &signal, 1, WAIT_MS);
                    if (received == 1 && signal == 'S') {
                        atomic_store(&state, P4_PROBE_SFTP);
                        const int error = probe_sftp_serve(workspace, tunnel_read, tunnel_write, transport);
                        ESP_LOGI(tag, "SFTP session ended (%d)", error);
                    } else if (received == 1 && signal == 'T' && relay.tools) {
                        atomic_store(&state, P4_PROBE_TOOLS);
                        const zclaw_registry_t *registry = p4_agent_tools();
                        if (registry) {
                            const int error = zclaw_tool_stream(registry, tunnel_read, tunnel_write, transport);
                            ESP_LOGI(tag, "Tool session ended (%d)", error);
                        }
                    }
                }
            }
            esp_transport_destroy(transport);
        }
        atomic_store(&state, P4_PROBE_CONNECTING);
        for (int waited = 0; waited < RETRY_MS && atomic_load(&requested); waited += READ_SLICE_MS) {
            vTaskDelay(pdMS_TO_TICKS(READ_SLICE_MS));
        }
    }
    atomic_store(&state, P4_PROBE_OFF);
    atomic_store(&running, false);
    vTaskDelete(NULL);
}

bool p4_probe_start(void)
{
    if (!configured) {
        atomic_store(&state, P4_PROBE_UNCONFIGURED);
        return false;
    }
    if (!p4_sdio_link_ready()) {
        atomic_store(&state, P4_PROBE_LINK_UNAVAILABLE);
        return false;
    }
    if (atomic_exchange(&running, true)) {
        return true;
    }
    atomic_store(&requested, true);
    atomic_store(&state, P4_PROBE_CONNECTING);
    if (xTaskCreate(serve, "probe_relay", 12288, NULL, 3, NULL) == pdPASS) {
        return true;
    }
    atomic_store(&requested, false);
    atomic_store(&running, false);
    atomic_store(&state, P4_PROBE_START_FAILED);
    return false;
}

void p4_probe_stop(void)
{
    atomic_store(&requested, false);
}

bool p4_probe_running(void)
{
    return atomic_load(&running);
}

p4_probe_state_t p4_probe_state(void)
{
    return p4_probe_running() && !atomic_load(&requested) ? P4_PROBE_STOPPING : atomic_load(&state);
}
