#include <inttypes.h>
#include <string.h>
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "nvs_flash.h"
#include "frame_wire.h"

static const char *TAG = "mjpeg_sink";
static QueueHandle_t verified_lengths;
static unsigned sequence = 1;
static size_t offset;
static uint32_t crc;
static int64_t processing_us;

#include "p4_phase.h"

static void receive_frame(uint32_t id, const uint8_t *bytes, size_t size, void *context)
{
    int64_t start = esp_timer_get_time();
    jpeg_chunk_t header;
    if (size <= sizeof(header) || size > sizeof(header) + CHUNK_BYTES) {
        return;
    }
    memcpy(&header, bytes, sizeof(header));
    size -= sizeof(header);
    if (header.sequence != sequence || header.offset != offset ||
        header.length > MAX_JPEG || offset > header.length || size > header.length - offset) {
        ESP_LOGE(TAG, "Invalid frame sequence or offset");
        return;
    }
    crc = esp_rom_crc32_le(crc, bytes + sizeof(header), size);
    offset += size;
    processing_us += esp_timer_get_time() - start;
    if (offset == header.length) {
        if (crc != header.crc) {
            ESP_LOGE(TAG, "CRC mismatch");
            return;
        }
        offset = 0;
        phase_add_frame(crc);
        crc = 0;
        ++sequence;
        if (xQueueSend(verified_lengths, &header.length, 0) != pdPASS) {
            ESP_LOGE(TAG, "Verified frame queue full");
        }
    }
}

void guition_bulk_rx(const uint8_t *data, size_t length)
{
    if (!phase_bulk_receive(data, length)) {
        receive_frame(MSG_JPEG, data, length, NULL);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    verified_lengths = xQueueCreate(RUN_FRAMES, sizeof(uint32_t));
    phase_queue = xQueueCreate(1, sizeof(uint32_t));
    phase_stream = xStreamBufferCreate(65536, 1);
    assert(verified_lengths && phase_queue && phase_stream);
    ESP_ERROR_CHECK(esp_hosted_init());
    ESP_ERROR_CHECK(esp_hosted_connect_to_slave());
    ESP_ERROR_CHECK(esp_hosted_register_custom_callback(MSG_JPEG, receive_frame, NULL));
    vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_ERROR_CHECK(esp_hosted_send_custom_data(MSG_START, NULL, 0));
    uint32_t phase;
    if (!xQueueReceive(phase_queue, &phase, pdMS_TO_TICKS(20000))) {
        ESP_LOGE("phase_bench", "No C6 phase marker");
        return;
    }
    ESP_LOGI("phase_bench", "BEGIN phase=%" PRIu32, phase);
    int64_t start = esp_timer_get_time();
    if (phase == 1 || phase == 2) {
        ESP_ERROR_CHECK(phase_parse_relay(phase, start));
        return;
    }
    int64_t first = 0;
    size_t bytes = 0;
    for (uint32_t frame = 1; frame <= RUN_FRAMES; ++frame) {
        uint32_t length;
        if (!xQueueReceive(verified_lengths, &length, pdMS_TO_TICKS(20000))) {
            ESP_LOGE(TAG, "Timeout waiting for frame=%" PRIu32, frame);
            return;
        }
        if (frame == 1) {
            first = esp_timer_get_time();
        }
        bytes += length;
        ESP_LOGI(TAG, "Verified frame=%" PRIu32 " jpeg_bytes=%" PRIu32, frame, length);
        ESP_ERROR_CHECK(esp_hosted_send_custom_data(MSG_ACK, (const uint8_t *)&frame, sizeof(frame)));
    }
    phase_pass(phase, bytes, start);
    ESP_LOGI(TAG, "PASS frames=%d jpeg_bytes=%zu elapsed_us=%" PRId64
             " first_to_last_us=%" PRId64 " crc_callback_us=%" PRId64 " heap_min=%u",
             RUN_FRAMES, bytes, esp_timer_get_time() - start, esp_timer_get_time() - first,
             processing_us, (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}
