#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/jpeg_decode.h"
#include "driver/ledc.h"
#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_ipc.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_panel.h"

enum { WIDTH = P4_UI_HEIGHT, HEIGHT = P4_UI_WIDTH, FRAME_BYTES = WIDTH * HEIGHT * 2, BUFFER_COUNT = 3,
       RGB_BYTES = 1280 * 720 * 2, RESET_PIN = 5, BACKLIGHT_PIN = 23 };
typedef struct { int command; const uint8_t *data; size_t size; unsigned delay_ms; } panel_command_t;
#include "guition_st7701_init.inc"

typedef struct {
    uint8_t *jpeg;
    size_t length;
    panel_ui_draw_fn draw_ui;
    panel_ui_update_fn update_ui;
} video_frame_t;
static const char *TAG = "panel_video";
static esp_lcd_panel_handle_t panel;
static esp_lcd_dsi_bus_handle_t panel_bus;
static esp_lcd_panel_io_handle_t panel_io;
static esp_ldo_channel_handle_t panel_supply;
static _Atomic esp_err_t ui_result;
static ppa_client_handle_t ppa, ui_ppa;
static jpeg_decoder_handle_t decoder;
static QueueHandle_t available, pending;
static SemaphoreHandle_t refresh, finished;
static StaticSemaphore_t refresh_storage;
static void *framebuffer[2];
static uint8_t *pixels;
static size_t pixels_capacity;
static unsigned front, changes;
static unsigned refresh_remaining;
static unsigned output_w[2], output_h[2];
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
static _Atomic uint32_t shown;
static _Atomic(panel_video_overlay_fn) overlay;
static _Atomic bool video_enabled = true;
static uint32_t picture_crc;
static esp_err_t video_error;
static uint64_t decode_us, rotate_us;
static int64_t load_start;
static uint32_t idle_start[2];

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

#ifdef GUITION_FRAME_TIMING
static void record_display_interval(void)
{
    enum { INTERVAL_COUNT = 8 };
    static int64_t last;
    static int64_t intervals[INTERVAL_COUNT];
    static unsigned count;
    const int64_t now = esp_timer_get_time();

    if (last) {
        intervals[count++] = now - last;
        if (count == INTERVAL_COUNT) {
            ESP_LOGI("frame_timing", "end_us=%" PRIi64 " gaps_us=%" PRIi64 ",%" PRIi64
                     ",%" PRIi64 ",%" PRIi64 ",%" PRIi64 ",%" PRIi64 ",%" PRIi64 ",%" PRIi64,
                     now, intervals[0], intervals[1], intervals[2], intervals[3],
                     intervals[4], intervals[5], intervals[6], intervals[7]);
            count = 0;
        }
    }
    last = now;
}
#endif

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

static esp_err_t present_video(unsigned width, unsigned height, unsigned stride, unsigned rows)
{
    const bool rotate = width > height;
    unsigned w = rotate ? height : width;
    unsigned h = rotate ? width : height;
    unsigned scale = WIDTH * 16 / w;
    unsigned height_scale = HEIGHT * 16 / h;
    if (scale > height_scale) { scale = height_scale; }
    if (scale > 16) { scale = 16; }
    ESP_RETURN_ON_FALSE(scale, ESP_ERR_INVALID_SIZE, TAG, "JPEG dimensions exceed PPA scale range");
    ESP_RETURN_ON_ERROR(wait_for_scanout(), TAG, "Previous LCD frame");
    const unsigned back = 1 - front;
    unsigned rotated_w = w * scale / 16, rotated_h = h * scale / 16;
    if (output_w[back] != rotated_w || output_h[back] != rotated_h) {
        memset(framebuffer[back], 0, FRAME_BYTES);
        ESP_RETURN_ON_ERROR(esp_cache_msync(framebuffer[back], FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M),
                            TAG, "Black border sync");
        output_w[back] = rotated_w;
        output_h[back] = rotated_h;
    }
    const panel_video_view_t view = {
        .width = width,
        .height = height,
        .stride = stride,
        .panel_x = (WIDTH - rotated_w) / 2,
        .panel_y = (HEIGHT - rotated_h) / 2,
        .scale_sixteenths = scale,
        .rotate_ccw = rotate,
    };

    panel_video_overlay_fn draw = atomic_load_explicit(&overlay, memory_order_acquire);
    if (draw) {
        draw((uint16_t *)pixels, &view);
    }
    const ppa_srm_oper_config_t transform = {
        .in = { .buffer = pixels, .pic_w = view.stride, .pic_h = rows,
                .block_w = width, .block_h = height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .out = { .buffer = framebuffer[back], .buffer_size = FRAME_BYTES, .pic_w = WIDTH, .pic_h = HEIGHT,
                 .block_offset_x = view.panel_x, .block_offset_y = view.panel_y,
                 .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
        .scale_x = scale / 16.0f, .scale_y = scale / 16.0f,
        .rotation_angle = rotate ? PPA_SRM_ROTATION_ANGLE_90 : PPA_SRM_ROTATION_ANGLE_0,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    const int64_t start = esp_timer_get_time();
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(ppa, &transform), TAG, "PPA transform");
    rotate_us += esp_timer_get_time() - start;
    ESP_RETURN_ON_ERROR(submit_frame(back, 0, HEIGHT), TAG, "Present video");
    return wait_for_scanout();
}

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
    ESP_RETURN_ON_ERROR(wait_for_scanout(), TAG, "Previous LCD frame");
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
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(ui_ppa, &transform), TAG, "PPA UI region");
    ESP_RETURN_ON_ERROR(submit_frame(back, y, y + region.width), TAG, "Present UI");
    output_w[back] = WIDTH;
    output_h[back] = HEIGHT;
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

static esp_err_t render_frame(const video_frame_t *frame)
{
    jpeg_decode_picture_info_t info;
    ESP_RETURN_ON_ERROR(jpeg_decoder_get_info(frame->jpeg, frame->length, &info), TAG, "JPEG header");
    const bool chroma_wide = info.sample_method == JPEG_DOWN_SAMPLING_YUV420 ||
                             info.sample_method == JPEG_DOWN_SAMPLING_YUV422;
    unsigned align_x = chroma_wide ? 16 : 8;
    unsigned align_y = info.sample_method == JPEG_DOWN_SAMPLING_YUV420 ? 16 : 8;
    unsigned stride = (info.width + align_x - 1) / align_x * align_x;
    unsigned rows = (info.height + align_y - 1) / align_y * align_y;
    ESP_RETURN_ON_FALSE(info.width && info.height && stride * (size_t)rows * 2 <= pixels_capacity,
                        ESP_ERR_INVALID_SIZE, TAG, "JPEG exceeds decoder buffer");
    const jpeg_decode_cfg_t fmt = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        // The JPEG driver names its little-endian RGB565 output BGR.
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
    };
    uint32_t output_size;
    int64_t start = esp_timer_get_time();
    ESP_RETURN_ON_ERROR(jpeg_decoder_process(decoder, &fmt, frame->jpeg, frame->length,
                                           pixels, pixels_capacity, &output_size), TAG, "JPEG decode");
    decode_us += esp_timer_get_time() - start;
    ESP_RETURN_ON_FALSE(output_size == stride * rows * 2, ESP_ERR_INVALID_SIZE, TAG, "Unexpected JPEG stride");

    uint32_t sample = 0;
    for (unsigned row = 1; row <= 3; ++row) {
        sample = esp_rom_crc32_le(sample, pixels + (info.height * row / 4 * stride + info.width / 4) * 2,
                                 info.width / 2);
    }
    ESP_RETURN_ON_ERROR(present_video(info.width, info.height, stride, rows), TAG, "Present video");
#ifdef GUITION_FRAME_TIMING
    record_display_interval();
#endif
    if (!atomic_load_explicit(&shown, memory_order_relaxed)) {
        ESP_LOGI(TAG, "First frame displayed %ux%u RGB565 sample=%08" PRIx32, info.width, info.height, sample);
    } else if (sample != picture_crc) {
        ++changes;
    }
    picture_crc = sample;
    atomic_fetch_add_explicit(&shown, 1, memory_order_relaxed);
    return ESP_OK;
}

static void render_task(void *arg)
{
    video_frame_t frame;
    while (xQueueReceive(pending, &frame, portMAX_DELAY) == pdTRUE) {
        if (frame.update_ui) {
            panel_ui_rect_t changed;
            if (frame.update_ui((uint16_t *)pixels, &changed)) {
                const esp_err_t rendered = present_ui_change(changed);
                if (rendered != ESP_OK) {
                    partial_ui_active = false;
                }
                atomic_store(&ui_result, rendered);
                ESP_ERROR_CHECK_WITHOUT_ABORT(rendered);
            }
            continue;
        }
        if (frame.draw_ui) {
            partial_ui_active = false;
            frame.draw_ui((uint16_t *)pixels);
            const esp_err_t rendered = present_ui_change((panel_ui_rect_t){0, 0, P4_UI_WIDTH, P4_UI_HEIGHT});
            atomic_store(&ui_result, rendered);
            ESP_ERROR_CHECK_WITHOUT_ABORT(rendered);
            continue;
        }
        if (!frame.jpeg) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(wait_for_scanout());
            xSemaphoreGive(finished);
            continue;
        }
        if (video_error == ESP_OK && atomic_load_explicit(&video_enabled, memory_order_relaxed)) {
            partial_ui_active = false;
            video_error = render_frame(&frame);
        }
        xQueueSend(available, &frame.jpeg, portMAX_DELAY);
    }
    vTaskDelete(NULL);
}

esp_err_t panel_video_init(void)
{
    available = xQueueCreate(BUFFER_COUNT, sizeof(uint8_t *));
    pending = xQueueCreate(BUFFER_COUNT, sizeof(video_frame_t));
    /* Counts both refreshes of a frame even if they pass while the next one is being drawn. */
    refresh = xSemaphoreCreateCountingStatic(2, 0, &refresh_storage);
    finished = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(available && pending && refresh && finished, ESP_ERR_NO_MEM, TAG, "Video queues");
    ESP_RETURN_ON_ERROR(start_panel(), TAG, "LCD initialization");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "Backlight duty service");
    const jpeg_decode_engine_cfg_t engine = { .timeout_ms = 300 };
    const jpeg_decode_memory_alloc_cfg_t input = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
    const jpeg_decode_memory_alloc_cfg_t output = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
    const ppa_client_config_t ppa_cfg = { .oper_type = PPA_OPERATION_SRM, .data_burst_length = PPA_DATA_BURST_LENGTH_64 };
#if CONFIG_SPIRAM_SPEED >= 200
    const ppa_data_burst_length_t ui_burst = PPA_DATA_BURST_LENGTH_64;
#else
    const ppa_data_burst_length_t ui_burst = PPA_DATA_BURST_LENGTH_16;
#endif
    const ppa_client_config_t ui_ppa_cfg = { .oper_type = PPA_OPERATION_SRM, .data_burst_length = ui_burst };
    ESP_RETURN_ON_ERROR(jpeg_new_decoder_engine(&engine, &decoder), TAG, "JPEG engine");
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa_cfg, &ppa), TAG, "PPA engine");
    ESP_RETURN_ON_ERROR(ppa_register_client(&ui_ppa_cfg, &ui_ppa), TAG, "UI PPA engine");
    pixels = jpeg_alloc_decoder_mem(RGB_BYTES, &output, &pixels_capacity);
    ESP_RETURN_ON_FALSE(pixels, ESP_ERR_NO_MEM, TAG, "JPEG pixel buffer");
    for (unsigned i = 0; i < BUFFER_COUNT; ++i) {
        size_t capacity;
        uint8_t *buffer = jpeg_alloc_decoder_mem(P4_PANEL_JPEG_CAPACITY, &input, &capacity);
        ESP_RETURN_ON_FALSE(buffer && capacity >= P4_PANEL_JPEG_CAPACITY, ESP_ERR_NO_MEM, TAG, "JPEG input buffer");
        xQueueSend(available, &buffer, 0);
    }
    return xTaskCreatePinnedToCore(render_task, "mjpeg_lcd", 12 * 1024 /* drawings: see HELP_STACK in p4_svg_draw.c */, NULL, 5, NULL, 1) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t panel_video_acquire(uint8_t **buffer)
{
    return xQueueReceive(available, buffer, pdMS_TO_TICKS(15000)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t panel_display_idle(void)
{
    panel_video_submit(NULL, 0);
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
    memset(output_w, 0, sizeof(output_w));
    memset(output_h, 0, sizeof(output_h));
    return ESP_OK;
}

esp_err_t panel_display_resume(void)
{
    if (panel) {
        return ESP_OK;
    }
    return start_panel();
}

void panel_video_set_overlay(panel_video_overlay_fn draw)
{
    atomic_store_explicit(&overlay, draw, memory_order_release);
}

void panel_ui_show(panel_ui_draw_fn draw)
{
    const video_frame_t frame = { .draw_ui = draw };
    xQueueSend(pending, &frame, portMAX_DELAY);
}

void panel_ui_update(panel_ui_update_fn draw)
{
    const video_frame_t frame = { .update_ui = draw };
    xQueueSend(pending, &frame, portMAX_DELAY);
}

void panel_video_enable(bool enabled)
{
    atomic_store_explicit(&video_enabled, enabled, memory_order_relaxed);
}

uint32_t panel_video_frames_presented(void)
{
    return atomic_load_explicit(&shown, memory_order_relaxed);
}

void panel_video_submit(uint8_t *buffer, size_t length)
{
    const video_frame_t frame = { .jpeg = buffer, .length = length };
    xQueueSend(pending, &frame, portMAX_DELAY);
}

void panel_video_discard(uint8_t *buffer)
{
    xQueueSend(available, &buffer, portMAX_DELAY);
}

esp_err_t panel_video_finish(unsigned expected)
{
    panel_video_submit(NULL, 0);
    if (xSemaphoreTake(finished, pdMS_TO_TICKS(15000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    ESP_RETURN_ON_ERROR(video_error, TAG, "Render task failed");
    const uint32_t completed = panel_video_frames_presented();
    ESP_RETURN_ON_FALSE(completed == expected, ESP_FAIL, TAG, "Incomplete display");
    ESP_LOGI(TAG, "PASS rendered=%u changed=%u last_sample=%08" PRIx32 " decode_us=%" PRIu64 " ppa_us=%" PRIu64,
             completed, changes, picture_crc, decode_us, rotate_us);
    return ESP_OK;
}

static void close_idle_sample(void *arg) {}

static void read_idle(uint32_t ticks[2])
{
    ESP_ERROR_CHECK(esp_ipc_call_blocking(1, close_idle_sample, NULL));
    for (unsigned core = 0; core < 2; ++core) {
        TaskStatus_t status;
        vTaskGetInfo(xTaskGetIdleTaskHandleForCore(core), &status, pdFALSE, eInvalid);
        ticks[core] = status.ulRunTimeCounter;
    }
}

void p4_load_begin(void)
{
    read_idle(idle_start);
    load_start = esp_timer_get_time();
}

void p4_load_end(bool display)
{
    uint32_t idle[2];
    read_idle(idle);
    int64_t elapsed = esp_timer_get_time() - load_start;
    ESP_LOGI("p4_cpu", "display=%u period_us=%" PRId64 " idle0_us=%" PRIu32 " idle1_us=%" PRIu32,
             (unsigned)display, elapsed, idle[0] - idle_start[0], idle[1] - idle_start[1]);
}
