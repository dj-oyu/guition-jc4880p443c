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
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_panel.h"
#ifdef GUITION_SIGNAGE_BENCH
#include "esp_timer.h"
#include "p4_svg_draw.h"
#endif

enum { WIDTH = P4_UI_HEIGHT, HEIGHT = P4_UI_WIDTH, FRAME_BYTES = WIDTH * HEIGHT * 2, QUEUE_SIZE = 3,
       RESET_PIN = 5, BACKLIGHT_PIN = 23,
       STRIP = 32,       /* rows per event bit; see whole_ppa_units */
       ROTATE_ROWS = 96, /* per PPA operation: 32 and 160 are as fast, all at once is slower */
       REST_EVERY_MS = 1000, REST_MS = 2, /* see render_task */
       ALL_STRIPS = (1 << P4_UI_HEIGHT / STRIP) - 1 };
_Static_assert(ROTATE_ROWS % STRIP == 0 && P4_UI_HEIGHT % STRIP == 0, "whole strips");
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
/* The rotate task turns a frame for the LCD while the panel task draws the next one into the same
 * pixels, below the rows that are done. Between handed and presented the LCD state is the rotate task's. */
static SemaphoreHandle_t handed, presented;
static EventGroupHandle_t free_rows; /* a bit for each STRIP rows that may be drawn */
static panel_ui_rect_t rotating;     /* the region of pixels to rotate */
static bool turned;                  /* the frame in rotating is upside down */
static bool frame_handed;            /* panel task: presented was not taken yet */
static StaticSemaphore_t refresh_storage;
static void *framebuffer[2];
static uint16_t *pixels;
static unsigned front;
static unsigned refresh_remaining;
static panel_ui_rect_t previous_ui_change;
static bool partial_ui_active;
static _Atomic unsigned brightness = 100;
static _Atomic bool backlight_on;
static _Atomic bool flipped;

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

void panel_set_flipped(bool on)
{
    atomic_store(&flipped, on);
}

bool panel_flipped(void)
{
    return atomic_load(&flipped);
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

void panel_ui_wait_rows(unsigned y, unsigned height)
{
    if (height && y < P4_UI_HEIGHT) {
        const unsigned last = height < P4_UI_HEIGHT - y ? y + height : P4_UI_HEIGHT, end = (last + STRIP - 1) / STRIP;
        xEventGroupWaitBits(free_rows, ((1u << end) - 1) & ~((1u << y / STRIP) - 1), pdFALSE, pdTRUE, portMAX_DELAY);
    }
}

/* Waits until the frame given to the rotate task was submitted. */
static void finish_frame(void)
{
    if (frame_handed) {
        xSemaphoreTake(presented, portMAX_DELAY);
        frame_handed = false;
        if (atomic_load(&ui_result) != ESP_OK) {
            partial_ui_active = false;
        }
    }
}

static esp_err_t present_ui_change(panel_ui_rect_t changed)
{
#ifdef GUITION_SIGNAGE_BENCH
    const int64_t timed = esp_timer_get_time();
#endif
    finish_frame();
    ESP_RETURN_ON_ERROR(wait_for_scanout(), TAG, "Previous LCD frame");
#ifdef GUITION_SIGNAGE_BENCH
    p4_svg_draw_bench.scanout += (unsigned)(esp_timer_get_time() - timed);
#endif
    const panel_ui_rect_t full = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    const bool turn = atomic_load(&flipped);
    if (turn != turned) { /* neither scanout buffer has anything of use */
        turned = turn;
        partial_ui_active = false;
        changed = full;
    }
    /* Each scanout buffer last held a different UI frame. Reapply the prior change too. */
    rotating = partial_ui_active ? whole_ppa_units(merge_ui_change(previous_ui_change, changed)) : full;
    // Even a full catch-up leaves only this change missing from the old front buffer.
    previous_ui_change = changed;
    partial_ui_active = true;
    xEventGroupClearBits(free_rows, ALL_STRIPS);
    frame_handed = true;
    xSemaphoreGive(handed);
    return ESP_OK;
}

/* The first LCD row of these columns of the picture. */
static unsigned lcd_row(panel_ui_rect_t part)
{
    return turned ? part.x : P4_UI_WIDTH - part.x - part.width;
}

static esp_err_t rotate(unsigned back, panel_ui_rect_t part)
{
    const ppa_srm_oper_config_t transform = {
        .in = { .buffer = pixels, .pic_w = P4_UI_WIDTH, .pic_h = P4_UI_HEIGHT,
                .block_offset_x = part.x, .block_offset_y = part.y,
                .block_w = part.width, .block_h = part.height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .out = { .buffer = framebuffer[back], .buffer_size = FRAME_BYTES, .pic_w = WIDTH, .pic_h = HEIGHT,
                 .block_offset_x = turned ? P4_UI_HEIGHT - part.y - part.height : part.y,
                 .block_offset_y = lcd_row(part),
                 .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .scale_x = 1, .scale_y = 1,
        .rotation_angle = turned ? PPA_SRM_ROTATION_ANGLE_270 : PPA_SRM_ROTATION_ANGLE_90,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(ppa, &transform);
}

static void rotate_task(void *arg)
{
    (void)arg;
    while (xSemaphoreTake(handed, portMAX_DELAY) == pdTRUE) {
#ifdef GUITION_SIGNAGE_BENCH
        const int64_t timed = esp_timer_get_time();
#endif
        const unsigned back = 1 - front, end = rotating.y + rotating.height;
        esp_err_t result = ESP_OK;
        /* The rows outside the region are not read. */
        xEventGroupSetBits(free_rows, ALL_STRIPS & ~(((1u << (end + STRIP - 1) / STRIP) - 1) & ~((1u << rotating.y / STRIP) - 1)));
        for (unsigned y = rotating.y; y < end && result == ESP_OK; y += ROTATE_ROWS) {
            const unsigned rows = end - y < ROTATE_ROWS ? end - y : ROTATE_ROWS;
            result = rotate(back, (panel_ui_rect_t){ rotating.x, y, rotating.width, rows });
            xEventGroupSetBits(free_rows, (1u << (y + rows) / STRIP) - 1);
        }
        xEventGroupSetBits(free_rows, ALL_STRIPS);
#ifdef GUITION_SIGNAGE_BENCH
        p4_svg_draw_bench.rotate += (unsigned)(esp_timer_get_time() - timed);
#endif
        if (result == ESP_OK) {
            const unsigned y = lcd_row(rotating);
            result = submit_frame(back, y, y + rotating.width);
        }
        atomic_store(&ui_result, result);
        ESP_ERROR_CHECK_WITHOUT_ABORT(result);
        xSemaphoreGive(presented);
    }
    vTaskDelete(NULL);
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
    TickType_t rested = xTaskGetTickCount();
    while (xQueueReceive(pending, &job, portMAX_DELAY) == pdTRUE) {
        /* While a frame takes longer to draw than to show, nothing here waits: the last frame is shown and the
         * next job is there already. Then the tasks below this one, the idle task too, would never run on this core. */
        if (xTaskGetTickCount() - rested >= pdMS_TO_TICKS(REST_EVERY_MS)) {
            vTaskDelay(pdMS_TO_TICKS(REST_MS));
            rested = xTaskGetTickCount();
        }
        if (!job.draw && !job.update) {
            finish_frame();
            ESP_ERROR_CHECK_WITHOUT_ABORT(wait_for_scanout());
            xSemaphoreGive(finished);
            continue;
        }
        panel_ui_rect_t changed = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
        if (job.draw) {
            partial_ui_active = false;
            panel_ui_wait_rows(0, P4_UI_HEIGHT);
            job.draw(pixels);
        } else if (!job.update(pixels, &changed)) {
            continue;
        }
        const esp_err_t waited = present_ui_change(changed);
        if (waited != ESP_OK) { /* otherwise the rotate task has the result */
            partial_ui_active = false;
            atomic_store(&ui_result, waited);
            ESP_ERROR_CHECK_WITHOUT_ABORT(waited);
        }
    }
    vTaskDelete(NULL);
}

esp_err_t panel_init(void)
{
    pending = xQueueCreate(QUEUE_SIZE, sizeof(job_t));
    /* Counts both refreshes of a frame even if they pass while the next one is being drawn. */
    refresh = xSemaphoreCreateCountingStatic(2, 0, &refresh_storage);
    finished = xSemaphoreCreateBinary();
    handed = xSemaphoreCreateBinary();
    presented = xSemaphoreCreateBinary();
    free_rows = xEventGroupCreate();
    pixels = heap_caps_aligned_calloc(64, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(pending && refresh && finished && handed && presented && free_rows && pixels, ESP_ERR_NO_MEM, TAG, "Panel memory");
    ESP_RETURN_ON_ERROR(start_panel(), TAG, "LCD initialization");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "Backlight duty service");
    const ppa_client_config_t config = { .oper_type = PPA_OPERATION_SRM, .data_burst_length = PPA_DATA_BURST_LENGTH_64 };
    ESP_RETURN_ON_ERROR(ppa_register_client(&config, &ppa), TAG, "PPA engine");
    xEventGroupSetBits(free_rows, ALL_STRIPS);
    /* Above the tasks that draw: it mostly waits for the PPA, and they wait for it. */
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(rotate_task, "rotate", 4096, NULL, 6, NULL, 0, MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "Rotate task");
    return xTaskCreatePinnedToCoreWithCaps(render_task, "panel", 12 * 1024 /* drawings: see HELP_STACK in p4_svg_draw.c */, NULL, 5, NULL, 1, MALLOC_CAP_SPIRAM) == pdPASS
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
