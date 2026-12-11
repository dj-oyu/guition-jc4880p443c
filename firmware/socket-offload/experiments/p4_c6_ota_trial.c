#include <stdint.h>
#include <string.h>

#include "esp_hosted_ota.h"
#include "esp_log.h"
#include "p4_sdio_socket.h"
#include "usb_config_line.h"

static const char *const tag = "c6_ota_trial";
extern uint8_t c6_app_start[] asm("_binary_c6_ota_trial_bin_start");
extern uint8_t c6_app_end[] asm("_binary_c6_ota_trial_bin_end");

void p4_c6_ota_trial(void)
{
    esp_err_t result = p4_sdio_link_start();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "C6 SDIO link failed: %s", esp_err_to_name(result));
        return;
    }

    char line[40];
    result = usb_config_line("C6 OTA trial ready", line, sizeof(line), 90000);
    if (result != ESP_OK || strcmp(line, "C6_OTA_TRIAL_GO")) {
        ESP_LOGW(tag, "C6 OTA trial did not start");
        return;
    }

    enum { CHUNK_SIZE = 1480 };
    const size_t size = c6_app_end - c6_app_start;
    result = esp_hosted_slave_ota_begin();
    for (size_t offset = 0; result == ESP_OK && offset < size;) {
        const size_t remaining = size - offset;
        const size_t chunk = remaining < CHUNK_SIZE ? remaining : CHUNK_SIZE;
        result = esp_hosted_slave_ota_write(c6_app_start + offset, chunk);
        offset += chunk;
    }
    if (result == ESP_OK) result = esp_hosted_slave_ota_end();
    if (result == ESP_OK) result = esp_hosted_slave_ota_activate();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "C6 OTA failed: %s", esp_err_to_name(result));
    } else {
        ESP_LOGI(tag, "C6 OTA activated: %zu bytes", size);
    }
}
