#include <stdatomic.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_panel.h"
#ifdef GUITION_SIGNAGE_BENCH
#include "esp_timer.h"
#include "p4_svg_draw.h"
#endif

enum { WIDTH = P4_UI_HEIGHT, HEIGHT = P4_UI_WIDTH, FRAME_BYTES = WIDTH * HEIGHT * 2, QUEUE_SIZE = 3,
       RESET_PIN = 5, BACKLIGHT_PIN = 23 };
typedef struct { int command; const uint8_t *data; size_t size; unsigned delay_ms; } panel_command_t;
#include "guition_st7701_init.inc"

/* At most one is set. With none, the panel task only reports that it is idle. */
typedef struct {
    panel_ui_draw_fn draw;
    panel_ui_update_fn update;
} job_t;
static const char *TAG = "panel";
static esp_lcd_panel_handle_t panel;
static esp_lcd_dsi_bus_handle_t panel_bus;
static esp_lcd_panel_io_handle_t panel_io;
static esp_ldo_channel_handle_t panel_supply;
static _Atomic esp_err_t ui_result;
static ppa_client_handle_t ppa;
static QueueHandle_t pending;
static SemaphoreHandle_t refresh, finished;
static StaticSemaphore_t refresh_storage;
static void *framebuffer[2];
static uint16_t *pixels;
static unsigned front;
static unsigned refresh_remaining;
static panel_ui_rect_t previous_ui_change;
static bool partial_ui_active;
static _Atomic unsigned brightness = 100;
static _Atomic bool backlight_on;

static esp_err_t set_backlight_duty(unsigned percent)
{
    const unsigned duty = ((1u << LEDC_TIMER_10_BIT) - 1) * percent / 100;
    return ledc_set_duty_and_update(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty, 0);
}

void panel_set_brightness(unsigned percent)
{
    atomic_store(&brightness, percent);
    if (atomic_load(&backlight_on)) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(set_backlight_duty(percent));
    }
}

static bool IRAM_ATTR on_refresh(esp_lcd_panel_handle_t handle, esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(ctx, &woken);
    return woken == pdTRUE;
}

static esp_err_t start_panel(void)
{
    const esp_ldo_channel_config_t ldo = { .chan_id = 3, .voltage_mv = 2500 };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &panel_supply), TAG, "DSI supply");
    const gpio_config_t pins = { .pin_bit_mask = (1ULL << RESET_PIN) | (1ULL << BACKLIGHT_PIN),
                                  .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&pins), TAG, "LCD pins");
    gpio_set_level(BACKLIGHT_PIN, 0);
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = BACKLIGHT_PIN, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "Backlight timer");
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "Backlight channel");
    gpio_set_level(RESET_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(RESET_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    const esp_lcd_dsi_bus_config_t dsi = { .bus_id = 0, .num_data_lanes = 2, .lane_bit_rate_mbps = 500 };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&dsi, &panel_bus), TAG, "DSI bus");
    const esp_lcd_dbi_io_config_t dbi = { .virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8 };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(panel_bus, &dbi, &panel_io), TAG, "LCD command interface");
    const uint8_t page_zero[] = {0x77, 0x01, 0, 0, 0};
    const uint8_t madctl = 0, rgb565 = 0x55;
    uint8_t id[3] = {0};
    if (esp_lcd_panel_io_rx_param(panel_io, 0x04, id, sizeof(id)) == ESP_OK) {
        ESP_LOGI(TAG, "ST7701 ID %02x %02x %02x", id[0], id[1], id[2]);
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(panel_io, 0xff, page_zero, sizeof(page_zero)), TAG, "LCD page");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(panel_io, 0x36, &madctl, 1), TAG, "LCD orientation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(panel_io, 0x3a, &rgb565, 1), TAG, "LCD format");
    for (size_t i = 0; i < sizeof(guition_lcd_commands) / sizeof(guition_lcd_commands[0]); ++i) {
        const panel_command_t *cmd = &guition_lcd_commands[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(panel_io, cmd->command, cmd->data, cmd->size), TAG, "LCD setup");
        if (cmd->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
        }
    }
    const esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clock_freq_mhz = 34, .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565, .num_fbs = 2,
        .video_timing = {
            .h_size = WIDTH, .v_size = HEIGHT,
            .hsync_back_porch = 42, .hsync_pulse_width = 12, .hsync_front_porch = 42,
            .vsync_back_porch = 8, .vsync_pulse_width = 2, .vsync_front_porch = 166,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(panel_bus, &dpi, &panel), TAG, "LCD scanout");
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &framebuffer[0], &framebuffer[1]),
                        TAG, "LCD framebuffers");
    const esp_lcd_dpi_panel_event_callbacks_t cb = { .on_refresh_done = on_refresh };
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &cb, refresh), TAG, "LCD refresh callback");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "LCD scanout startup");
    ESP_LOGI(TAG, "ST7701 ready 480x800 RGB565");
    return ESP_OK;
}

static esp_err_t wait_for_scanout(void)
{
    while (refresh_remaining) {
        ESP_RETURN_ON_FALSE(xSemaphoreTake(refresh, pdMS_TO_TICKS(500)) == pdTRUE,
                            ESP_ERR_TIMEOUT, TAG, "LCD refresh");
        --refresh_remaining;
    }
    return ESP_OK;
}

static esp_err_t submit_frame(unsigned back, unsigned y_start, unsigned y_end);

static panel_ui_rect_t merge_ui_change(panel_ui_rect_t a, panel_ui_rect_t b)
{
    if (!a.width) {
        return b;
    }
    const unsigned x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    const unsigned a_right = a.x + a.width, b_right = b.x + b.width;
    const unsigned a_bottom = a.y + a.height, b_bottom = b.y + b.height;
    return (panel_ui_rect_t){ x, y, (a_right > b_right ? a_right : b_right) - x,
                             (a_bottom > b_bottom ? a_bottom : b_bottom) - y };
}

/* The PPA can stop for good when the last unit it cuts a block into is small (DIG-734). ESP-IDF
 * 5.5.4 works around most sizes, but not 621x195. Whole units never leave such a remainder. */
static panel_ui_rect_t whole_ppa_units(panel_ui_rect_t area)
{
    const unsigned x = area.x / 64 * 64, y = area.y / 32 * 32;
    const unsigned right = (area.x + area.width + 63) / 64 * 64, bottom = (area.y + area.height + 31) / 32 * 32;
    return (panel_ui_rect_t){ x, y, (right < P4_UI_WIDTH ? right : P4_UI_WIDTH) - x,
                             (bottom < P4_UI_HEIGHT ? bottom : P4_UI_HEIGHT) - y };
}

static esp_err_t present_ui_change(panel_ui_rect_t changed)
{
#ifdef GUITION_SIGNAGE_BENCH
    int64_t timed = esp_timer_get_time();
#endif
    ESP_RETURN_ON_ERROR(wait_for_scanout(), TAG, "Previous LCD frame");
#ifdef GUITION_SIGNAGE_BENCH
    p4_svg_draw_bench.scanout += (unsigned)(esp_timer_get_time() - timed);
    timed = esp_timer_get_time();
#endif
    const panel_ui_rect_t full = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    /* Each scanout buffer last held a different UI frame. Reapply the prior change too. */
    const panel_ui_rect_t region = partial_ui_active ?
        whole_ppa_units(merge_ui_change(previous_ui_change, changed)) : full;
    const unsigned back = 1 - front;
    const unsigned y = P4_UI_WIDTH - region.x - region.width;
    const ppa_srm_oper_config_t transform = {
        .in = { .buffer = pixels, .pic_w = P4_UI_WIDTH, .pic_h = P4_UI_HEIGHT,
                .block_offset_x = region.x, .block_offset_y = region.y,
                .block_w = region.width, .block_h = region.height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .out = { .buffer = framebuffer[back], .buffer_size = FRAME_BYTES, .pic_w = WIDTH, .pic_h = HEIGHT,
                 .block_offset_x = region.y, .block_offset_y = y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .scale_x = 1, .scale_y = 1, .rotation_angle = PPA_SRM_ROTATION_ANGLE_90,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(ppa, &transform), TAG, "PPA UI region");
#ifdef GUITION_SIGNAGE_BENCH
    p4_svg_draw_bench.rotate += (unsigned)(esp_timer_get_time() - timed);
#endif
    ESP_RETURN_ON_ERROR(submit_frame(back, y, y + region.width), TAG, "Present UI");
    // Even a full catch-up leaves only this change missing from the old front buffer.
    previous_ui_change = changed;
    partial_ui_active = true;
    return ESP_OK;
}

static esp_err_t submit_frame(unsigned back, unsigned y_start, unsigned y_end)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(panel, 0, y_start, WIDTH, y_end, framebuffer[back]),
                        TAG, "LCD frame submit");
    // The driver has queued this buffer even if a subsequent refresh wait times out.
    front = back;
    while (xSemaphoreTake(refresh, 0) == pdTRUE) {
    }
    // The next frame waits before it touches the other buffer, so the caller can draw it meanwhile.
    refresh_remaining = 2;
    if (!atomic_load(&backlight_on)) {
        ESP_RETURN_ON_ERROR(wait_for_scanout(), TAG, "Submitted LCD frame");
        const unsigned level = atomic_load(&brightness);
        ESP_RETURN_ON_ERROR(set_backlight_duty(level), TAG, "Turn on backlight");
        atomic_store(&backlight_on, true);
        ESP_LOGI(TAG, "Backlight on at %u%%", level);
    }
    return ESP_OK;
}

static void render_task(void *arg)
{
    (void)arg;
    job_t job;
    while (xQueueReceive(pending, &job, portMAX_DELAY) == pdTRUE) {
        if (!job.draw && !job.update) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(wait_for_scanout());
            xSemaphoreGive(finished);
            continue;
        }
        panel_ui_rect_t changed = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
        if (job.draw) {
            partial_ui_active = false;
            job.draw(pixels);
        } else if (!job.update(pixels, &changed)) {
            continue;
        }
        const esp_err_t rendered = present_ui_change(changed);
        if (rendered != ESP_OK) {
            partial_ui_active = false;
        }
        atomic_store(&ui_result, rendered);
        ESP_ERROR_CHECK_WITHOUT_ABORT(rendered);
    }
    vTaskDelete(NULL);
}

esp_err_t panel_init(void)
{
    pending = xQueueCreate(QUEUE_SIZE, sizeof(job_t));
    /* Counts both refreshes of a frame even if they pass while the next one is being drawn. */
    refresh = xSemaphoreCreateCountingStatic(2, 0, &refresh_storage);
    finished = xSemaphoreCreateBinary();
    pixels = heap_caps_aligned_calloc(64, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(pending && refresh && finished && pixels, ESP_ERR_NO_MEM, TAG, "Panel memory");
    ESP_RETURN_ON_ERROR(start_panel(), TAG, "LCD initialization");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "Backlight duty service");
    const ppa_client_config_t config = { .oper_type = PPA_OPERATION_SRM, .data_burst_length = PPA_DATA_BURST_LENGTH_64 };
    ESP_RETURN_ON_ERROR(ppa_register_client(&config, &ppa), TAG, "PPA engine");
    return xTaskCreatePinnedToCore(render_task, "panel", 12 * 1024 /* drawings: see HELP_STACK in p4_svg_draw.c */, NULL, 5, NULL, 1) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t panel_display_idle(void)
{
    const job_t none = {0};
    xQueueSend(pending, &none, portMAX_DELAY);
    return xSemaphoreTake(finished, pdMS_TO_TICKS(2500)) == pdTRUE
        ? atomic_load(&ui_result) : ESP_ERR_TIMEOUT;
}

esp_err_t panel_display_blank(bool blank)
{
    return set_backlight_duty(blank ? 0 : atomic_load(&brightness));
}

esp_err_t panel_display_suspend(void)
{
    ESP_RETURN_ON_ERROR(panel_display_idle(), TAG, "Drain panel queue");
    ESP_RETURN_ON_ERROR(set_backlight_duty(0), TAG, "Turn off backlight");
    atomic_store(&backlight_on, false);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_del(panel), TAG, "Stop DPI scanout");
    panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_del(panel_io), TAG, "Stop display commands");
    panel_io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_del_dsi_bus(panel_bus), TAG, "Stop DSI bus");
    panel_bus = NULL;
    ESP_RETURN_ON_ERROR(esp_ldo_release_channel(panel_supply), TAG, "Release DSI supply");
    panel_supply = NULL;
    front = 0;
    refresh_remaining = 0;
    partial_ui_active = false;
    return ESP_OK;
}

esp_err_t panel_display_resume(void)
{
    if (panel) {
        return ESP_OK;
    }
    return start_panel();
}

void panel_ui_show(panel_ui_draw_fn draw)
{
    const job_t job = { .draw = draw };
    xQueueSend(pending, &job, portMAX_DELAY);
}

void panel_ui_update(panel_ui_update_fn draw)
{
    const job_t job = { .update = draw };
    xQueueSend(pending, &job, portMAX_DELAY);
}
