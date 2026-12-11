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
#include "offload_wire.h"
#include "p4_launcher.h"
#include "p4_panel.h"
#include "p4_sdio_socket.h"
#include "p4_settings.h"
#include "p4_touch.h"
#include "p4_touch_lp.h"

enum { TOUCH_WAKE_PIN = GPIO_NUM_21 };
#ifndef GUITION_NO_C6
enum { C6_WAKE_PIN = GPIO_NUM_6, C6_RESET_PIN = GPIO_NUM_54 };
#endif

static const char *const TAG = "p4_standby";
static _Atomic bool requested;
static _Atomic uint32_t activity_ms;
static _Atomic bool busy;
static _Atomic(const char *) status;
static esp_sleep_wakeup_cause_t last_wake_cause;

static bool resume_deep;
static const uint32_t resume_magic = UINT32_C(0x6c340702);
RTC_NOINIT_ATTR static uint32_t resume_cookie;

void p4_standby_request(void)
{
    atomic_store(&requested, true);
}

void p4_standby_note_activity(void)
{
    atomic_store(&activity_ms, (uint32_t)(esp_timer_get_time() / 1000));
}

bool guition_deep_resume_preserve_c6(void)
{
    return resume_deep;
}

void p4_standby_prepare_boot(void)
{
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    resume_deep = resume_cookie == resume_magic &&
                  (cause == ESP_SLEEP_WAKEUP_EXT1 || cause == ESP_SLEEP_WAKEUP_TIMER ||
                   cause == ESP_SLEEP_WAKEUP_ULP);
    if (!resume_deep) {
        resume_cookie = 0;
        return;
    }

#ifndef GUITION_NO_C6
    gpio_set_level(C6_RESET_PIN, 1);
    gpio_set_direction(C6_RESET_PIN, GPIO_MODE_OUTPUT);
    gpio_hold_dis(C6_RESET_PIN);
#endif
    resume_cookie = 0;
    const unsigned touch_result = p4_touch_lp_stop();
    atomic_store(&status, cause == ESP_SLEEP_WAKEUP_ULP ?
                         (touch_result == 1 ? "Deep sleep: touch" : "Deep sleep: touch bus error") :
#ifndef GUITION_NO_C6
                         cause == ESP_SLEEP_WAKEUP_EXT1 ? "Deep sleep: C6" :
#endif
                         "Deep sleep: timer");
    ESP_LOGI(TAG, "Deep resume cause=%d ext1=0x%llx touch=%u", cause,
             (unsigned long long)esp_sleep_get_ext1_wakeup_status(), touch_result);
}

static esp_err_t deep_after_lock(void)
{
    esp_err_t err = p4_touch_lp_start(p4_touch_address());
    if (err == ESP_OK) {
        err = esp_sleep_enable_ulp_wakeup();
    }
#ifndef GUITION_NO_C6
    if (err == ESP_OK) {
        err = esp_sleep_enable_ext1_wakeup_io(UINT64_C(1) << C6_WAKE_PIN,
                                             ESP_EXT1_WAKEUP_ANY_HIGH);
    }
#endif
    if (err == ESP_OK) {
        err = esp_sleep_enable_timer_wakeup(UINT64_C(900000000));
    }
#ifndef GUITION_NO_C6
    if (err == ESP_OK) {
        err = gpio_hold_en(C6_RESET_PIN);
    }
#endif
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "P4 entering timed Deep-sleep, LP touch ready");
        resume_cookie = resume_magic;
        p4_touch_lp_arm();
        err = esp_deep_sleep_try_to_start();
        resume_cookie = 0;
#ifndef GUITION_NO_C6
        gpio_hold_dis(C6_RESET_PIN);
#endif
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ULP);
#ifndef GUITION_NO_C6
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
#endif
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    p4_touch_lp_stop();
    ESP_LOGW(TAG, "Deep sleep unavailable: %s", esp_err_to_name(err));
    return err;
}

bool p4_standby_busy(void)
{
    return atomic_load(&busy);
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

static esp_err_t light_sleep(bool timed_wake, uint64_t *gpio_wake, bool *touch_polled)
{
    *gpio_wake = 0;
    *touch_polled = false;
    last_wake_cause = ESP_SLEEP_WAKEUP_UNDEFINED;
#ifndef GUITION_NO_C6
    ESP_RETURN_ON_ERROR(configure_wake_pin(C6_WAKE_PIN, true), TAG, "C6 wake line");
    bool reset_held = false;
#endif
    esp_err_t err = ESP_OK;
    bool touch_enabled = false, touch_high = false;
    if (!timed_wake) {
        err = p4_touch_wake_level(&touch_high);
        if (err == ESP_OK) {
            err = configure_wake_pin(TOUCH_WAKE_PIN, touch_high);
            touch_enabled = err == ESP_OK;
        }
        if (err == ESP_OK) {
            err = wait_touch_idle(touch_high);
        }
    }
#ifndef GUITION_NO_C6
    if (err == ESP_OK) {
        err = gpio_hold_en(C6_RESET_PIN);
        reset_held = err == ESP_OK;
    }
#endif
    if (err == ESP_OK) {
        err = esp_sleep_enable_gpio_wakeup();
    }
#ifndef GUITION_NO_C6
    if (err == ESP_OK && timed_wake) {
        const uint32_t delay_ms = 1800;
        if (p4_sdio_configure(OFFLOAD_WAKE_ARM, &delay_ms, sizeof(delay_ms)) != 0) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
#endif
    if (err == ESP_OK) {
#ifndef GUITION_NO_C6
        ESP_LOGI(TAG, "P4 entering light sleep: C6=%d touch=%d active=%d test=%d",
                 gpio_get_level(C6_WAKE_PIN), touch_enabled ? gpio_get_level(TOUCH_WAKE_PIN) : -1,
                 touch_enabled ? touch_high : -1, timed_wake);
#else
        ESP_LOGI(TAG, "P4 entering light sleep: touch=%d active=%d",
                 touch_enabled ? gpio_get_level(TOUCH_WAKE_PIN) : -1,
                 touch_enabled ? touch_high : -1);
#endif
        enum { TOUCH_POLL_US = 100000 };
        const int64_t deep_after_us = (int64_t)p4_settings_power_seconds(true) * 1000000;
        const int64_t start = esp_timer_get_time();
        do {
            if (!timed_wake && usb_serial_jtag_is_connected()) {
                break;
            }
            err = esp_sleep_enable_timer_wakeup(timed_wake ? 6000000 : TOUCH_POLL_US);
            if (err == ESP_OK) {
                err = esp_light_sleep_start();
            }
            if (err != ESP_OK) {
                break;
            }
            last_wake_cause = esp_sleep_get_wakeup_cause();
            if (last_wake_cause == ESP_SLEEP_WAKEUP_GPIO) {
                *gpio_wake = esp_sleep_get_gpio_wakeup_status();
#ifndef GUITION_NO_C6
                if (!*gpio_wake && gpio_get_level(C6_WAKE_PIN)) {
                    *gpio_wake = UINT64_C(1) << C6_WAKE_PIN;
                }
#endif
                if (!*gpio_wake && touch_enabled && gpio_get_level(TOUCH_WAKE_PIN) == touch_high) {
                    *gpio_wake = UINT64_C(1) << TOUCH_WAKE_PIN;
                }
            }
            if (timed_wake || last_wake_cause != ESP_SLEEP_WAKEUP_TIMER) {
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
#ifndef GUITION_NO_C6
    if (reset_held) {
        gpio_hold_dis(C6_RESET_PIN);
    }
    gpio_wakeup_disable(C6_WAKE_PIN);
#endif
    if (touch_enabled) {
        gpio_wakeup_disable(TOUCH_WAKE_PIN);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    return err;
}

static esp_err_t wait_with_usb(uint64_t *gpio_wake, bool *touch_polled)
{
    enum { POLL_MS = 25, DISCONNECT_SAMPLES = 20 };
#ifndef GUITION_NO_C6
    ESP_RETURN_ON_ERROR(configure_wake_pin(C6_WAKE_PIN, true), TAG, "C6 wake line");
#else
    (void)gpio_wake;
#endif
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
#ifndef GUITION_NO_C6
        if (gpio_get_level(C6_WAKE_PIN)) {
            *gpio_wake = UINT64_C(1) << C6_WAKE_PIN;
            break;
        }
#endif
        if (read != ESP_OK && read != ESP_ERR_NOT_FINISHED) {
            result = read;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
#ifndef GUITION_NO_C6
    gpio_wakeup_disable(C6_WAKE_PIN);
#endif
    return result;
}

static esp_err_t displayed_sleep(bool timed_wake, uint64_t *gpio_wake, bool *touch_polled)
{
    const bool blanked_for_usb = !timed_wake && usb_serial_jtag_is_connected();
    if (blanked_for_usb) {
        ESP_RETURN_ON_ERROR(panel_display_blank(true), TAG, "Blank LCD for USB standby");
        const esp_err_t waited = wait_with_usb(gpio_wake, touch_polled);
        if (waited != ESP_OK || *touch_polled || *gpio_wake) {
            ESP_RETURN_ON_ERROR(panel_display_blank(false), TAG, "Restore backlight");
            return waited;
        }
    }
    const esp_err_t suspended = panel_display_suspend();
    esp_err_t slept = suspended == ESP_OK ? light_sleep(timed_wake, gpio_wake, touch_polled) : suspended;
    if (slept == ESP_OK && !timed_wake && !*touch_polled && !usb_serial_jtag_is_connected() &&
        last_wake_cause == ESP_SLEEP_WAKEUP_TIMER) {
        slept = deep_after_lock();
    }
    ESP_RETURN_ON_ERROR(panel_display_resume(), TAG, "Resume LCD");
    p4_launcher_redraw();
    ESP_RETURN_ON_ERROR(panel_display_idle(), TAG, "Redraw after wake");
    if (blanked_for_usb && suspended != ESP_OK) {
        ESP_RETURN_ON_ERROR(panel_display_blank(false), TAG, "Restore backlight");
    }
    return slept;
}

void p4_standby_service(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const bool idle = p4_launcher_can_auto_lock() &&
                      now - atomic_load(&activity_ms) >= p4_settings_power_seconds(false) * 1000;
    if (!atomic_exchange(&requested, false) && !idle) {
        return;
    }
    atomic_store(&busy, true);
    last_wake_cause = ESP_SLEEP_WAKEUP_UNDEFINED;
    uint64_t gpio = 0;
    bool touch_polled = false;
    const esp_err_t err = displayed_sleep(false, &gpio, &touch_polled);
    p4_standby_note_activity();
    atomic_store(&status, err != ESP_OK ? "Standby unavailable" :
#ifndef GUITION_NO_C6
                         gpio & (UINT64_C(1) << C6_WAKE_PIN) ? "Woke from C6" :
#endif
                         gpio & (UINT64_C(1) << TOUCH_WAKE_PIN) ? "Woke by touch IRQ" :
                         touch_polled ? "Woke by touch" :
                         last_wake_cause == ESP_SLEEP_WAKEUP_TIMER ? "Woke by timer" :
                         "Other wake source");
    ESP_LOG_LEVEL(err == ESP_OK ? ESP_LOG_INFO : ESP_LOG_WARN, TAG,
                  "%s, cause=%d gpio=0x%llx err=%s", p4_standby_status(),
                  (int)last_wake_cause, (unsigned long long)gpio, esp_err_to_name(err));
    p4_launcher_redraw();
    atomic_store(&busy, false);
}

#ifdef GUITION_STANDBY_BENCH
static bool gpio_passed;
RTC_NOINIT_ATTR static int before_deep;

static int await_tailnet(void)
{
    for (unsigned i = 0; i < 100; ++i) {
        if (p4_sdio_configure(OFFLOAD_AUTH_STATUS, NULL, 0) == OFFLOAD_CONFIG_CONNECTED) {
            return p4_sdio_configure(OFFLOAD_WAKE_UPTIME, NULL, 0);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return -1;
}

static bool check_link(int before)
{
    const int after = p4_sdio_configure(OFFLOAD_WAKE_UPTIME, NULL, 0);
    const int auth = p4_sdio_configure(OFFLOAD_AUTH_STATUS, NULL, 0);
    const bool kept = before >= 0 && after >= 0 && ((after - before) & 0x7fff) < 18 &&
                      auth == OFFLOAD_CONFIG_CONNECTED;
    ESP_LOGI(TAG, "SDIO round-trip before=%d after=%d tailnet=%d kept=%d", before, after, auth, kept);
    return kept;
}

void p4_standby_bench_gpio(void)
{
    if (resume_deep) {
        const bool correct_pin = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1 &&
            (esp_sleep_get_ext1_wakeup_status() & (UINT64_C(1) << C6_WAKE_PIN));
        const bool kept = check_link(before_deep);
        ESP_LOGI(TAG, "STAGE deep %s", correct_pin && kept ? "PASS ESP_SLEEP_WAKEUP_EXT1" : "FAIL");
        return;
    }
    const int before = await_tailnet();
    uint64_t wake = 0;
    bool touch_polled;
    gpio_passed = before >= 0 && light_sleep(true, &wake, &touch_polled) == ESP_OK &&
        (wake & (UINT64_C(1) << C6_WAKE_PIN)) && check_link(before);
    ESP_LOGI(TAG, "STAGE GPIO light %s", gpio_passed ? "PASS ESP_SLEEP_WAKEUP_GPIO" : "FAIL");
}

static esp_err_t bench_deep(void)
{
    before_deep = p4_sdio_configure(OFFLOAD_WAKE_UPTIME, NULL, 0);
    ESP_RETURN_ON_FALSE(before_deep >= 0, ESP_ERR_INVALID_RESPONSE, TAG, "C6 uptime before deep sleep");
    ESP_RETURN_ON_ERROR(panel_display_suspend(), TAG, "Panel suspend before deep sleep");
    ESP_RETURN_ON_ERROR(esp_sleep_enable_ext1_wakeup_io(UINT64_C(1) << C6_WAKE_PIN,
                                                        ESP_EXT1_WAKEUP_ANY_HIGH), TAG, "C6 EXT1");
    ESP_RETURN_ON_ERROR(esp_sleep_enable_timer_wakeup(9000000), TAG, "Deep fallback timer");
    ESP_RETURN_ON_ERROR(gpio_hold_en(C6_RESET_PIN), TAG, "Hold C6 reset during deep sleep");
    const uint32_t delay = 2300;
    if (p4_sdio_configure(OFFLOAD_WAKE_ARM, &delay, sizeof(delay)) != 0) {
        gpio_hold_dis(C6_RESET_PIN);
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        return ESP_ERR_INVALID_RESPONSE;
    }
    resume_cookie = resume_magic;
    ESP_LOGI(TAG, "Entering P4 deep sleep; C6 uptime=%d", before_deep);
    esp_deep_sleep_start();
    return ESP_FAIL;
}

void p4_standby_bench_display(void)
{
    if (resume_deep) {
        return;
    }
    if (!gpio_passed) {
        ESP_LOGI(TAG, "STAGE deep SKIPPED after GPIO failure");
        return;
    }
    atomic_store(&busy, true);
    for (unsigned i = 1; i <= 3; ++i) {
        const int before = p4_sdio_configure(OFFLOAD_WAKE_UPTIME, NULL, 0);
        uint64_t wake = 0;
        bool touch_polled;
        const esp_err_t result = displayed_sleep(true, &wake, &touch_polled);
        const bool pass = result == ESP_OK && (wake & (UINT64_C(1) << C6_WAKE_PIN)) && check_link(before);
        ESP_LOGI(TAG, "STAGE display %u %s", i, pass ? "PASS" : "FAIL");
        if (!pass) {
            ESP_LOGI(TAG, "STAGE deep SKIPPED after display failure");
            atomic_store(&busy, false);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(600));
    }
    const esp_err_t deep = bench_deep();
    ESP_LOGE(TAG, "STAGE deep FAIL: %s", esp_err_to_name(deep));
    if (panel_display_resume() == ESP_OK) {
        p4_launcher_redraw();
    }
    atomic_store(&busy, false);
}
#endif
