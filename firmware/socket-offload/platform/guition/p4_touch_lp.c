#include "p4_touch_lp.h"

#include "driver/rtc_io.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_touch_wake_lp.h"
#include "ulp_lp_core.h"

static const gpio_num_t pins[] = { GPIO_NUM_7, GPIO_NUM_8 };
extern const uint8_t lp_binary_start[] asm("_binary_p4_touch_wake_lp_bin_start");
extern const uint8_t lp_binary_end[] asm("_binary_p4_touch_wake_lp_bin_end");

static esp_err_t prepare_pin(gpio_num_t pin)
{
    ESP_RETURN_ON_ERROR(rtc_gpio_init(pin), "touch_lp", "Select LP IO");
    ESP_RETURN_ON_ERROR(rtc_gpio_set_level(pin, 1), "touch_lp", "Release I2C line");
    return rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_OUTPUT_OD);
}

esp_err_t p4_touch_lp_start(uint8_t address)
{
    if (!address) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(ulp_lp_core_load_binary(lp_binary_start, lp_binary_end - lp_binary_start),
                        "touch_lp", "Load LP touch program");
    for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        ESP_RETURN_ON_ERROR(prepare_pin(pins[i]), "touch_lp", "Hand I2C over to LP");
    }
    ulp_touch_address = address;
    ulp_lp_core_cfg_t cfg = {
        .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER,
        .lp_timer_sleep_duration_us = 100000,
    };
    ESP_RETURN_ON_ERROR(ulp_lp_core_run(&cfg), "touch_lp", "Start LP touch polling");
    for (unsigned i = 0; i < 30; ++i) {
        if (*(volatile uint32_t *)&ulp_touch_ready) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_ERR_TIMEOUT;
}

void p4_touch_lp_arm(void)
{
    ulp_touch_armed = 1;
}

unsigned p4_touch_lp_stop(void)
{
    ulp_touch_armed = 0;
    ulp_lp_core_stop();
    for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        rtc_gpio_deinit(pins[i]);
    }
    return ulp_touch_result;
}
