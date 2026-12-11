#include "usb_config_line.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if !CONFIG_IDF_TARGET_ESP32C6
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void reply(const char *message)
{
#if CONFIG_IDF_TARGET_ESP32C6
    fputs(message, stdout);
    fflush(stdout);
#else
    usb_serial_jtag_write_bytes(message, strlen(message), pdMS_TO_TICKS(500));
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(500));
#endif
}

static esp_err_t read_line(const char *prompt, char *line, size_t capacity, unsigned timeout_ms,
                           usb_config_poll_fn poll, bool pc_setup)
{
#if CONFIG_IDF_TARGET_ESP32C6
    /* The board's CH340 connects the PC to the primary UART0 console. */
    esp_err_t err;
#else
    usb_serial_jtag_driver_config_t usb = { .tx_buffer_size = 256, .rx_buffer_size = 256 };
    esp_err_t err = usb_serial_jtag_driver_install(&usb);
    if (err != ESP_OK) {
        return err;
    }
    usb_serial_jtag_vfs_use_driver();
#endif
    ESP_LOGI("usb_config", "%s", prompt);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    size_t used = 0;
    err = ESP_ERR_TIMEOUT;
    while (esp_timer_get_time() < deadline) {
        if (poll && poll(line, capacity)) {
            err = ESP_OK;
            break;
        }
        uint8_t ch;
#if CONFIG_IDF_TARGET_ESP32C6
        if (read(STDIN_FILENO, &ch, 1) != 1) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
#else
        if (usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(100)) != 1) {
            continue;
        }
#endif
        if (ch == '\n') {
            line[used] = '\0';
            const char *probe = pc_setup ? "GUITION_PC_SETUP_V1" : "GUITION_USB_PROBE";
            if (!strcmp(line, probe)) {
                reply(pc_setup ? "GUITION PC SETUP V1 READY\r\n" : "GUITION USB RX OK\r\n");
                used = 0;
                continue;
            }
            err = used ? ESP_OK : ESP_ERR_INVALID_ARG;
            if (err == ESP_OK) {
                reply("GUITION USB INPUT RECEIVED\r\n");
            }
            break;
        }
        if (ch == '\r') {
            continue;
        }
        if (used == capacity - 1 || ch < '!' || ch > '~') {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        line[used++] = ch;
    }
#if !CONFIG_IDF_TARGET_ESP32C6
    usb_serial_jtag_vfs_use_nonblocking();
    usb_serial_jtag_driver_uninstall();
#endif
    if (err != ESP_OK) {
        line[0] = '\0';
    }
    return err;
}

esp_err_t usb_config_line_poll(const char *prompt, char *line, size_t capacity, unsigned timeout_ms,
                               usb_config_poll_fn poll)
{
    return read_line(prompt, line, capacity, timeout_ms, poll, false);
}

esp_err_t usb_config_pc_setup(char *line, size_t capacity, unsigned timeout_ms)
{
    return read_line("Waiting for the PC setup wizard", line, capacity, timeout_ms, NULL, true);
}

esp_err_t usb_config_line(const char *prompt, char *line, size_t capacity, unsigned timeout_ms)
{
    return usb_config_line_poll(prompt, line, capacity, timeout_ms, NULL);
}
