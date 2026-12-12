#include "p4_drawing.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/jpeg_encode.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "p4_launcher.h"
#include "p4_panel.h"
#include "renderer.h"

/* One packet per line, {"svg":"<base64>"}. Once a second the P4 answers
 * "svglink <id> <width> <height>", where id is the CRC32 of the scene on screen
 * (0 for none) and the size is that of the screen in pixels. The sender repeats
 * the scene if the id differs.
 * "svgtap <x> <y>" tells where a finger tapped; the sender turns pages with it.
 * {"shot":<offset>} asks for the picture on screen, as the base64 text of a JPEG.
 * Offset 0 takes a new one. The answer is "svgshot <offset> <length> <crc32> <text>",
 * where length and crc32 are of the whole text (length 0: no picture), and the
 * sender asks again from where that part ends. */
enum {
    PACKET_SIZE = IR_MAX_BUFFER_BYTES + sizeof(ir_packet_header_t),
    LINE_SIZE = (PACKET_SIZE + 2) / 3 * 4 + 32,
    RX_SIZE = 8192,
    SHOT_SIZE = 64 * 1024, /* base64 with its NUL */
    SHOT_PART = 440,       /* StackChan reads lines of up to 511 bytes */
    READ_MS = 20,
    LINK_US = 1000000,
    REPORT_US = 5000000,
};

typedef struct {
    svg_renderer_ctx_t renderer;
    uint8_t slots[2][IR_MAX_BUFFER_BYTES];
    uint8_t packet[PACKET_SIZE];
    char line[LINE_SIZE];
    char shot[SHOT_SIZE];
} drawing_t;

static const char *const tag = "drawing";
static const mu_area_t back = { 740, 420, 787, 467 };
static drawing_t *drawing;
static SemaphoreHandle_t lock;
static TaskHandle_t receiver;
static mu_font_t font;
static const char *notice;
static _Atomic bool opened, dirty, queued, shot_wanted; /* shot belongs to the panel task while wanted */
static size_t shot_length;
static uint32_t shot_crc;
static _Atomic unsigned frames, render_us;
static _Atomic int tapped = -1; /* y * width + x, or -1 */

static void take_lock(void *arg)
{
    xSemaphoreTake(arg, portMAX_DELAY);
}

static void give_lock(void *arg)
{
    xSemaphoreGive(arg);
}

/* Draws what moved since the last call into pixels, which still hold that frame. */
static svg_rect_t draw_changes(uint16_t *pixels)
{
    const mu_area_t area = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    mu_dc_t dc = { .buf = pixels, .buf_area = area, .clip = area };
    svg_rect_t changed = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    const int64_t start = esp_timer_get_time();
    bool drawn = false;
    if (drawing) {
        drawing->renderer.framebuffer = pixels;
        drawn = svg_renderer_render_changes(&drawing->renderer, 0, &changed);
    }
    if (drawn) {
        atomic_fetch_add(&render_us, (unsigned)(esp_timer_get_time() - start));
        atomic_fetch_add(&frames, 1);
        dc.clip = mu_rect(changed.x, changed.y, changed.w, changed.h); /* the rest of the button is still there */
    } else {
        changed = (svg_rect_t){ 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
        const char *text = notice ? notice : "Waiting for a drawing from StackChan...";
        mu_fill(&dc, &area, MU_RGB(0x101a2a));
        mu_draw_text(&dc, (P4_UI_WIDTH - mu_text_width(font, text)) / 2, 220, font, MU_RGB(0xdfeaf7), text);
    }
    if (changed.w && changed.h) {
        p4_launcher_draw_back(&dc, back);
    }
    return changed;
}

void p4_drawing_draw(uint16_t *pixels)
{
    if (drawing) {
        drawing->renderer.has_last_frame = false; /* another screen was in pixels */
    }
    draw_changes(pixels);
}

static void take_shot(const uint16_t *pixels)
{
    static const jpeg_encode_engine_cfg_t engine = { .timeout_ms = 300 };
    static const jpeg_encode_memory_alloc_cfg_t memory = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };
    jpeg_encode_cfg_t config = {
        .width = P4_UI_WIDTH, .height = P4_UI_HEIGHT, .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV422,
    };
    const uint32_t bytes = P4_UI_WIDTH * P4_UI_HEIGHT * sizeof(*pixels);
    const int64_t start = esp_timer_get_time();
    jpeg_encoder_handle_t encoder = NULL;
    size_t capacity = 0;
    uint32_t size = 0;
    uint8_t *const jpeg = jpeg_alloc_encoder_mem(bytes, &memory, &capacity);
    shot_length = 0;
    if (jpeg && jpeg_new_encoder_engine(&engine, &encoder) == ESP_OK) {
        for (config.image_quality = 60; config.image_quality && !shot_length; config.image_quality -= 20) {
            if (jpeg_encoder_process(encoder, &config, (const uint8_t *)pixels, bytes, jpeg, capacity, &size) != ESP_OK ||
                mbedtls_base64_encode((unsigned char *)drawing->shot, SHOT_SIZE, &shot_length, jpeg, size)) {
                shot_length = 0; /* too large: try again with a lower quality */
            }
        }
        jpeg_del_encoder_engine(encoder);
    }
    free(jpeg);
    shot_crc = esp_rom_crc32_le(0, (const uint8_t *)drawing->shot, shot_length);
    ESP_LOGI(tag, "shot jpeg=%" PRIu32 " bytes, %lld ms", size, (esp_timer_get_time() - start) / 1000);
}

static bool update(uint16_t *pixels, panel_ui_rect_t *changed)
{
    atomic_store(&queued, false);
    if (!atomic_load(&opened)) {
        return false;
    }
    atomic_store(&dirty, false);
    const bool shot = atomic_load(&shot_wanted); /* before drawing, so that it has all that came before the request */
    const svg_rect_t area = draw_changes(pixels);
    if (shot) {
        take_shot(pixels);
        atomic_store(&shot_wanted, false);
    }
    *changed = (panel_ui_rect_t){ area.x, area.y, area.w, area.h };
    return area.w && area.h;
}

static void send_shot(size_t offset)
{
    char reply[SHOT_PART + 64];
    const size_t left = offset < shot_length ? shot_length - offset : 0;
    const int size = snprintf(reply, sizeof(reply), "\nsvgshot %u %u %" PRIu32 " %.*s\n", (unsigned)offset,
                              (unsigned)shot_length, shot_crc, (int)(left < SHOT_PART ? left : SHOT_PART),
                              drawing->shot + (left ? offset : 0));
    usb_serial_jtag_write_bytes(reply, size, pdMS_TO_TICKS(READ_MS));
}

/* Returns true when the sender waits for a new picture. */
static bool shot_line(size_t used)
{
    unsigned offset;
    drawing->line[used < LINE_SIZE ? used : LINE_SIZE - 1] = '\0';
    if (sscanf(drawing->line, "{\"shot\":%u}", &offset) != 1 || atomic_load(&shot_wanted)) {
        return false;
    }
    if (offset) {
        send_shot(offset);
        return false;
    }
    atomic_store(&shot_wanted, true);
    atomic_store(&dirty, true);
    return true;
}

static void apply_line(size_t used, uint32_t *next, uint32_t *shown)
{
    static const char head[] = "{\"svg\":\"";
    const size_t skip = sizeof(head) - 1;
    char *const end = memchr(drawing->line, '}', used);
    if (used < skip || memcmp(drawing->line, head, skip) || !end || end - drawing->line < (int)skip + 1) {
        return;
    }
    size_t size = 0;
    ir_packet_header_t header;
    if (mbedtls_base64_decode(drawing->packet, PACKET_SIZE, &size, (const unsigned char *)drawing->line + skip,
                              end - drawing->line - 1 - skip) ||
        !svg_renderer_apply_packet(&drawing->renderer, drawing->packet, size)) {
        ESP_LOGW(tag, "svg packet rejected");
        return;
    }
    memcpy(&header, drawing->packet, sizeof(header));
    if (header.pkt_type == IR_PKT_SCENE_FULL) {
        *next = header.crc32;
        return; /* shown after its commit */
    }
    if (header.pkt_type == IR_PKT_FRAME_COMMIT) {
        *shown = *next;
    }
    atomic_store(&dirty, true);
}

static void receive(void *context)
{
    (void)context;
    uint8_t chunk[256];
    uint32_t next = 0, shown = 0, told = 0;
    for (;;) {
        if (!atomic_load(&opened)) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        usb_serial_jtag_driver_config_t usb = { .tx_buffer_size = 1024, .rx_buffer_size = RX_SIZE };
        if (usb_serial_jtag_driver_install(&usb) != ESP_OK) { /* PC Setup is using the port */
            notice = "The USB port is busy with PC Setup.";
            atomic_store(&dirty, true);
            if (!atomic_exchange(&queued, true)) {
                panel_ui_update(update);
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        usb_serial_jtag_vfs_use_driver();
        if (notice) {
            notice = NULL;
            atomic_store(&dirty, true);
        }
        size_t used = 0;
        bool skipping = false, shot_waiting = false;
        int64_t link_at = 0, report_at = esp_timer_get_time() + REPORT_US;
        while (atomic_load(&opened)) {
            const int count = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(READ_MS));
            for (int i = 0; i < count; ++i) {
                if (chunk[i] == '\n') {
                    if (!skipping) {
                        apply_line(used, &next, &shown);
                        shot_waiting |= shot_line(used);
                    }
                    used = 0;
                    skipping = false;
                } else if (used == LINE_SIZE) {
                    skipping = true;
                } else {
                    drawing->line[used++] = (char)chunk[i];
                }
            }
            if (atomic_load(&dirty) && !atomic_exchange(&queued, true)) {
                panel_ui_update(update);
            }
            if (shot_waiting && !atomic_load(&shot_wanted)) {
                shot_waiting = false;
                send_shot(0);
            }
            const int64_t now = esp_timer_get_time();
            if (now >= link_at || shown != told) {
                char reply[48];
                const int size = snprintf(reply, sizeof(reply), "\nsvglink %" PRIu32 " %d %d\n", shown,
                                          P4_UI_WIDTH, P4_UI_HEIGHT);
                usb_serial_jtag_write_bytes(reply, size, pdMS_TO_TICKS(READ_MS));
                link_at = now + LINK_US;
                told = shown;
            }
            const int tap = atomic_exchange(&tapped, -1);
            if (tap >= 0) {
                char reply[32];
                const int size = snprintf(reply, sizeof(reply), "\nsvgtap %d %d\n", tap % P4_UI_WIDTH, tap / P4_UI_WIDTH);
                usb_serial_jtag_write_bytes(reply, size, pdMS_TO_TICKS(READ_MS));
            }
            if (now >= report_at) {
                const unsigned count_frames = atomic_exchange(&frames, 0), spent = atomic_exchange(&render_us, 0);
                if (count_frames) {
                    ESP_LOGI(tag, "svg frames=%u in 5 s, render=%u us each", count_frames, spent / count_frames);
                }
                report_at = now + REPORT_US;
            }
        }
        usb_serial_jtag_vfs_use_nonblocking();
        usb_serial_jtag_driver_uninstall();
    }
}

void p4_drawing_open(mu_font_t face)
{
    font = face;
    if (!drawing) {
        lock = xSemaphoreCreateMutex();
        drawing = heap_caps_calloc(1, sizeof(*drawing), MALLOC_CAP_SPIRAM);
        if (drawing && lock) {
            svg_renderer_init(&drawing->renderer, NULL, P4_UI_WIDTH, P4_UI_HEIGHT);
            svg_renderer_attach_ir_buffers(&drawing->renderer, drawing->slots[0], drawing->slots[1],
                                           IR_MAX_BUFFER_BYTES);
            svg_renderer_set_antialias(&drawing->renderer, true);
            svg_renderer_set_lock(&drawing->renderer, take_lock, give_lock, lock);
        }
        if (!drawing || !lock || xTaskCreate(receive, "drawing_rx", 6144, NULL, 4, &receiver) != pdPASS) {
            ESP_LOGE(tag, "Not enough memory");
            heap_caps_free(drawing);
            drawing = NULL;
            if (lock) {
                vSemaphoreDelete(lock);
                lock = NULL;
            }
            notice = "Not enough memory.";
        }
    }
    atomic_store(&opened, true);
    panel_ui_show(p4_drawing_draw);
    if (receiver) {
        xTaskNotifyGive(receiver);
    }
}

void p4_drawing_close(void)
{
    atomic_store(&opened, false);
}

bool p4_drawing_touch(int x, int y, bool pressed)
{
    static bool down, hit;
    static int at;
    bool leave = false;
    if (pressed) {
        if (!down) {
            at = y * P4_UI_WIDTH + x;
        }
        hit = (!down || hit) && mu_has_point(&back, x, y);
    } else {
        leave = down && hit;
        if (down && !mu_has_point(&back, at % P4_UI_WIDTH, at / P4_UI_WIDTH)) {
            atomic_store(&tapped, at);
        }
    }
    down = pressed;
    return leave;
}
