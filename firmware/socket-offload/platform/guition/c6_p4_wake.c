#include "c6_p4_wake.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "offload_wire.h"

enum { WAKE_OUTPUT = GPIO_NUM_2, WAKE_PULSE_US = 400000 };
static esp_timer_handle_t timer;
static bool asserted;

static void pulse(void *unused)
{
    (void)unused;
    asserted = !asserted;
    gpio_set_level(WAKE_OUTPUT, asserted);
    if (asserted) {
        ESP_LOGI("p4_wake", "GPIO2 asserted");
        if (esp_timer_start_once(timer, WAKE_PULSE_US) != ESP_OK) {
            asserted = false;
            gpio_set_level(WAKE_OUTPUT, 0);
        }
    }
}

esp_err_t c6_p4_wake_init(void)
{
    if (timer) {
        return ESP_OK;
    }
    const gpio_config_t gpio = { .pin_bit_mask = UINT64_C(1) << WAKE_OUTPUT, .mode = GPIO_MODE_OUTPUT };
    esp_err_t result = gpio_config(&gpio);
    if (result == ESP_OK) {
        result = gpio_set_level(WAKE_OUTPUT, 0);
    }
    if (result == ESP_OK) {
        const esp_timer_create_args_t args = { .callback = pulse, .name = "p4_wake" };
        result = esp_timer_create(&args, &timer);
    }
    return result;
}

int c6_p4_wake_command(uint16_t op, const uint8_t *data, size_t length)
{
    if (op == OFFLOAD_WAKE_UPTIME && !length) {
        /* A signed, positive 15-bit value fits in the existing SDIO reply. */
        return (esp_timer_get_time() / 1000000) & 0x7fff;
    }
    if (op != OFFLOAD_WAKE_ARM || length != sizeof(uint32_t)) {
        return -EINVAL;
    }
    uint32_t delay_ms;
    memcpy(&delay_ms, data, sizeof(delay_ms));
    if (delay_ms < OFFLOAD_WAKE_DELAY_MIN_MS || delay_ms > OFFLOAD_WAKE_DELAY_MAX_MS) {
        return -EINVAL;
    }
    if (!timer) {
        return -ENODEV;
    }
    if (esp_timer_is_active(timer)) {
        return -EBUSY;
    }
    return esp_timer_start_once(timer, delay_ms * UINT64_C(1000)) == ESP_OK ? 0 : -EIO;
}
