#include <inttypes.h>
#include <string.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "esp_hosted_peer_data.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "frame_wire.h"
#include "mjpeg_probe.h"

esp_err_t esp_hosted_coprocessor_init(void);
esp_err_t phase_bench_start(void);
esp_err_t guition_bulk_send(uint8_t *data, size_t length);

static EventGroupHandle_t events;
static TaskHandle_t sender;
static const char *TAG = "mjpeg_offload";
static unsigned frame_window = 1;
static size_t chunk_bytes = 4096;
static uint32_t last_acked;
static int64_t transfer_start;
static struct {
    jpeg_chunk_t header;
    uint8_t payload[CHUNK_BYTES];
} chunk;

void offload_configure(unsigned window, size_t bytes)
{
    if (window >= 1 && window <= 8) {
        frame_window = window;
    }
    if (bytes >= 1024 && bytes <= CHUNK_BYTES) {
        chunk_bytes = bytes;
    }
}

static void got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    xEventGroupSetBits(events, BIT0);
}

static void peer_event(uint32_t id, const uint8_t *data, size_t size, void *context)
{
    if (id == MSG_START && size == 0) {
        xEventGroupSetBits(events, BIT1);
    } else if (id == MSG_ACK && size == sizeof(uint32_t)) {
        uint32_t sequence;
        memcpy(&sequence, data, sizeof(sequence));
        xTaskNotify(sender, sequence, eSetValueWithOverwrite);
    }
}

static esp_err_t wait_through(uint32_t target)
{
    int64_t deadline = esp_timer_get_time() + 15000000;
    while (last_acked < target) {
        int64_t remaining = deadline - esp_timer_get_time();
        uint32_t ack;
        if (remaining <= 0 ||
            !xTaskNotifyWait(0, UINT32_MAX, &ack, pdMS_TO_TICKS((remaining + 999) / 1000))) {
            ESP_LOGE(TAG, "JPEG ACK timeout: wanted=%" PRIu32 " acked=%" PRIu32, target, last_acked);
            return ESP_ERR_TIMEOUT;
        }
        if (ack > last_acked && ack <= RUN_FRAMES) {
            last_acked = ack;
        }
    }
    return ESP_OK;
}

esp_err_t deliver_jpeg(unsigned frame, const uint8_t *jpeg, size_t length)
{
    int64_t start = esp_timer_get_time();
    if (frame == 1) {
        transfer_start = start;
        ESP_LOGI(TAG, "Transport window=%u chunk=%zu", frame_window, chunk_bytes);
    }
    uint32_t checksum = esp_rom_crc32_le(0, jpeg, length);
    for (size_t offset = 0; offset < length;) {
        size_t size = length - offset;
        if (size > chunk_bytes) {
            size = chunk_bytes;
        }
        chunk.header = (jpeg_chunk_t){frame, length, offset, checksum};
        memcpy(chunk.payload, jpeg + offset, size);
        size_t wire_size = sizeof(chunk.header) + size;
        esp_err_t status = chunk_bytes <= 1460
            ? guition_bulk_send((uint8_t *)&chunk, wire_size)
            : esp_hosted_send_custom_data(MSG_JPEG, (void *)&chunk, wire_size);
        if (status != ESP_OK) {
            return status;
        }
        offset += size;
    }
    uint32_t target = frame == RUN_FRAMES ? frame : (frame >= frame_window ? frame + 1 - frame_window : 0);
    esp_err_t err = wait_through(target);
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "Submitted frame=%u acked=%" PRIu32 " bytes=%zu send_wait_us=%" PRId64 " heap_min=%u",
             frame, last_acked, length, esp_timer_get_time() - start,
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (frame == RUN_FRAMES) {
        ESP_LOGI(TAG, "ALL_ACKED frames=%" PRIu32 " transfer_us=%" PRId64,
                 last_acked, esp_timer_get_time() - transfer_start);
    }
    return ESP_OK;
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sender = xTaskGetCurrentTaskHandle();
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, got_ip, NULL));
    ESP_ERROR_CHECK(esp_hosted_register_custom_callback(MSG_START, peer_event, NULL));
    ESP_ERROR_CHECK(esp_hosted_register_custom_callback(MSG_ACK, peer_event, NULL));
    ESP_ERROR_CHECK(esp_hosted_coprocessor_init());
    ESP_LOGI(TAG, "Waiting for native Wi-Fi and host START");
    EventBits_t bits = xEventGroupWaitBits(events, BIT0 | BIT1, pdFALSE, pdTRUE, pdMS_TO_TICKS(45000));
    ESP_ERROR_CHECK((bits & (BIT0 | BIT1)) == (BIT0 | BIT1) ? ESP_OK : ESP_ERR_TIMEOUT);
    ESP_ERROR_CHECK(phase_bench_start());
}
