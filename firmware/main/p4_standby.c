#include "p4_standby.h"

#include <inttypes.h>
#include <stdatomic.h>

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_music.h"
#include "p4_panel.h"
#include "p4_settings.h"
#include "p4_touch.h"
#include "p4_touch_lp.h"
#include "p4_ui.h"
#include "p4_video.h"

enum { TOUCH_WAKE_PIN = GPIO_NUM_21 };

static const char *const TAG = "p4_standby";
static bool requested;
static _Atomic(const char *) status;
static esp_sleep_wakeup_cause_t last_wake_cause;

static const uint32_t resume_magic = UINT32_C(0x6c340702);
RTC_NOINIT_ATTR static uint32_t resume_cookie;

void p4_standby_request(void)
{
    requested = true;
}

void p4_standby_prepare_boot(void)
{
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    const bool resume_deep = resume_cookie == resume_magic &&
                             cause == ESP_SLEEP_WAKEUP_ULP;
    resume_cookie = 0;
    if (!resume_deep) {
        return;
    }
    const unsigned touch_result = p4_touch_lp_stop();
    atomic_store(&status, touch_result == 1 ? "Deep sleep: touch" : "Deep sleep: touch bus error");
    ESP_LOGI(TAG, "Deep resume cause=%d touch=%u", cause, touch_result);
}

/* Only a touch ends it, with a restart: after a timer the screen would stay on. */
static esp_err_t deep_sleep(void)
{
    esp_err_t err = p4_touch_lp_start(p4_touch_address());
    if (err == ESP_OK) {
        err = esp_sleep_enable_ulp_wakeup();
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "P4 entering Deep-sleep, LP touch ready");
        resume_cookie = resume_magic;
        p4_touch_lp_arm();
        err = esp_deep_sleep_try_to_start();
        resume_cookie = 0;
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ULP);
    p4_touch_lp_stop();
    ESP_LOGW(TAG, "Deep sleep unavailable: %s", esp_err_to_name(err));
    return err;
}

const char *p4_standby_status(void)
{
    return atomic_load(&status);
}

static esp_err_t configure_wake_pin(gpio_num_t pin, bool high)
{
    const gpio_config_t gpio = {
        .pin_bit_mask = UINT64_C(1) << pin, .mode = GPIO_MODE_INPUT,
        .pull_up_en = high ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE,
        .pull_down_en = high ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&gpio), TAG, "Configure wake pin");
    return gpio_wakeup_enable(pin, high ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL);
}

static esp_err_t wait_touch_idle(bool active)
{
    enum { QUIET_US = 150000, TIMEOUT_US = 1500000 };
    int64_t idle_since = esp_timer_get_time();
    const int64_t deadline = idle_since + TIMEOUT_US;
    while (esp_timer_get_time() < deadline) {
        p4_touch_sample_t point;
        const esp_err_t read = p4_touch_read(&point);
        if (read != ESP_OK && read != ESP_ERR_NOT_FINISHED) {
            return read;
        }
        const int64_t now = esp_timer_get_time();
        if ((read == ESP_OK && point.pressed) || gpio_get_level(TOUCH_WAKE_PIN) == active) {
            idle_since = now;
        } else if (now - idle_since >= QUIET_US) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t light_sleep(uint64_t *gpio_wake, bool *touch_polled)
{
    *gpio_wake = 0;
    *touch_polled = false;
    last_wake_cause = ESP_SLEEP_WAKEUP_UNDEFINED;
    bool touch_enabled = false, touch_high = false;
    esp_err_t err = p4_touch_wake_level(&touch_high);
    if (err == ESP_OK) {
        err = configure_wake_pin(TOUCH_WAKE_PIN, touch_high);
        touch_enabled = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = wait_touch_idle(touch_high);
    }
    if (err == ESP_OK) {
        err = esp_sleep_enable_gpio_wakeup();
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "P4 entering light sleep: touch=%d active=%d",
                 gpio_get_level(TOUCH_WAKE_PIN), touch_high);
        enum { TOUCH_POLL_US = 100000 };
        const int64_t deep_after_us = (int64_t)p4_settings_deep_sleep_seconds() * 1000000;
        const int64_t start = esp_timer_get_time();
        do {
            if (usb_serial_jtag_is_connected()) {
                break;
            }
            err = esp_sleep_enable_timer_wakeup(TOUCH_POLL_US);
            if (err == ESP_OK) {
                err = esp_light_sleep_start();
            }
            if (err != ESP_OK) {
                break;
            }
            last_wake_cause = esp_sleep_get_wakeup_cause();
            if (last_wake_cause == ESP_SLEEP_WAKEUP_GPIO) {
                *gpio_wake = esp_sleep_get_gpio_wakeup_status();
                if (!*gpio_wake && gpio_get_level(TOUCH_WAKE_PIN) == touch_high) {
                    *gpio_wake = UINT64_C(1) << TOUCH_WAKE_PIN;
                }
            }
            if (last_wake_cause != ESP_SLEEP_WAKEUP_TIMER) {
                break;
            }
            p4_touch_sample_t point;
            const esp_err_t read = p4_touch_read(&point);
            if (read == ESP_OK && point.pressed) {
                *touch_polled = true;
                break;
            }
            if (read != ESP_OK && read != ESP_ERR_NOT_FINISHED) {
                err = read;
                break;
            }
        } while (esp_timer_get_time() - start < deep_after_us);
        ESP_LOGI(TAG, "P4 woke cause=%d gpio=0x%llx touch_poll=%d slept_ms=%" PRIi64,
                 last_wake_cause, (unsigned long long)*gpio_wake, *touch_polled,
                 (esp_timer_get_time() - start) / 1000);
    }
    if (touch_enabled) {
        gpio_wakeup_disable(TOUCH_WAKE_PIN);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    return err;
}

static esp_err_t wait_with_usb(bool *touch_polled)
{
    enum { POLL_MS = 25, DISCONNECT_SAMPLES = 20 };
    ESP_LOGI(TAG, "Display locked; keeping P4 USB active");
    esp_err_t result = ESP_OK;
    unsigned disconnected = 0;
    while (disconnected < DISCONNECT_SAMPLES) {
        disconnected = usb_serial_jtag_is_connected() ? 0 : disconnected + 1;
        p4_touch_sample_t point;
        const esp_err_t read = p4_touch_read(&point);
        if (read == ESP_OK && point.pressed) {
            *touch_polled = true;
            break;
        }
        if (read != ESP_OK && read != ESP_ERR_NOT_FINISHED) {
            result = read;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    return result;
}

static esp_err_t sleep_until_touched(uint64_t *gpio_wake, bool *touch_polled)
{
    const bool blanked_for_usb = usb_serial_jtag_is_connected();
    if (blanked_for_usb) {
        ESP_RETURN_ON_ERROR(panel_display_blank(true), TAG, "Blank LCD for USB standby");
        const esp_err_t waited = wait_with_usb(touch_polled);
        if (waited != ESP_OK || *touch_polled) {
            p4_ui_show_drawing();
            const esp_err_t drawn = panel_display_idle();
            ESP_RETURN_ON_ERROR(panel_display_blank(false), TAG, "Restore backlight");
            return waited != ESP_OK ? waited : drawn;
        }
    }
    const esp_err_t suspended = panel_display_suspend();
    esp_err_t slept = suspended == ESP_OK ? light_sleep(gpio_wake, touch_polled) : suspended;
    if (slept == ESP_OK && !*touch_polled && !usb_serial_jtag_is_connected() &&
        last_wake_cause == ESP_SLEEP_WAKEUP_TIMER) {
        slept = deep_sleep();
    }
    ESP_RETURN_ON_ERROR(panel_display_resume(), TAG, "Resume LCD");
    p4_ui_show_drawing();
    ESP_RETURN_ON_ERROR(panel_display_idle(), TAG, "Redraw after wake");
    if (blanked_for_usb && suspended != ESP_OK) {
        ESP_RETURN_ON_ERROR(panel_display_blank(false), TAG, "Restore backlight");
    }
    return slept;
}

bool p4_standby_service(void)
{
    if (!requested) {
        return false;
    }
    requested = false;
    p4_music_stop();
    p4_video_stop();
    last_wake_cause = ESP_SLEEP_WAKEUP_UNDEFINED;
    uint64_t gpio = 0;
    bool touch_polled = false;
    const esp_err_t err = sleep_until_touched(&gpio, &touch_polled);
    atomic_store(&status, err != ESP_OK ? "Standby unavailable" :
                         gpio & (UINT64_C(1) << TOUCH_WAKE_PIN) ? "Woke by touch IRQ" :
                         touch_polled ? "Woke by touch" :
                         last_wake_cause == ESP_SLEEP_WAKEUP_TIMER ? "Woke by timer" :
                         "Other wake source");
    ESP_LOG_LEVEL(err == ESP_OK ? ESP_LOG_INFO : ESP_LOG_WARN, TAG,
                  "%s, cause=%d gpio=0x%llx err=%s", p4_standby_status(),
                  (int)last_wake_cause, (unsigned long long)gpio, esp_err_to_name(err));
    return true;
}
