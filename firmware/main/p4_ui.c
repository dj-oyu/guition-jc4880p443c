#include "p4_ui.h"

#include <stdlib.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mu.h"
#include "p4_drawing.h"
#include "p4_panel.h"
#include "p4_settings.h"
#include "p4_standby.h"
#include "p4_touch.h"

enum { FONT_PX = 24, POLL_MS = 25, MOVED_PX = 12, QUIET_US = 300000 };

extern const uint8_t font_start[] asm("_binary_hud_sans_ttf_start");
extern const uint8_t font_end[] asm("_binary_hud_sans_ttf_end");

static const char *const tag = "ui";
static mu_font_t font;
static bool settings_open;

void p4_ui_show_drawing(void)
{
    settings_open = false;
    p4_drawing_open(font);
}

static void touch_settings(int x, int y, bool pressed)
{
    static bool down, moved;
    static int start_x, start_y;
    if (pressed && !down) {
        start_x = x;
        start_y = y;
        moved = false;
    } else if (pressed && abs(x - start_x) + abs(y - start_y) >= MOVED_PX) {
        moved = true;
    }
    if (!pressed && down && !moved) {
        if (p4_settings_close_hit(start_x, start_y)) {
            p4_ui_show_drawing();
        } else if (p4_settings_click(start_x, start_y)) {
            panel_ui_show(p4_settings_draw);
        }
    }
    down = pressed;
}

static void touch(p4_touch_sample_t sample)
{
    const bool flipped = panel_flipped();
    const int x = flipped ? sample.y : P4_UI_WIDTH - 1 - sample.y;
    const int y = flipped ? P4_UI_HEIGHT - 1 - sample.x : sample.x;
    if (settings_open) {
        touch_settings(x, y, sample.pressed);
    } else if (p4_drawing_touch(x, y, sample.pressed)) {
        p4_drawing_close();
        settings_open = true;
        panel_ui_show(p4_settings_draw);
    }
}

void p4_ui_run(void)
{
    ESP_ERROR_CHECK(mu_font_add(font_start, font_end - font_start, FONT_PX, &font));
    p4_settings_init(font);
    const esp_err_t err = p4_touch_init(); /* first: sound needs its I2C bus */
    p4_ui_show_drawing();
    if (err != ESP_OK) { /* the drawings do not need it */
        ESP_LOGW(tag, "Touch unavailable: %s", esp_err_to_name(err));
        vTaskSuspend(NULL);
    }
    p4_touch_sample_t last = {0};
    bool waking = false; /* the touch that ended the standby does nothing else */
    int64_t sampled_at = 0;
    for (;;) {
        p4_touch_sample_t sample;
        const esp_err_t status = p4_touch_read(&sample);
        if (status == ESP_OK) {
            last = sample;
            sampled_at = esp_timer_get_time();
        }
        waking &= last.pressed || esp_timer_get_time() - sampled_at < QUIET_US;
        /* A stationary finger can be held even between GT911 reports. */
        if (!waking && (status == ESP_OK || (status == ESP_ERR_NOT_FINISHED && last.pressed))) {
            touch(last);
        }
        if (p4_standby_service()) {
            last.pressed = false;
            waking = true;
            sampled_at = esp_timer_get_time();
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}
