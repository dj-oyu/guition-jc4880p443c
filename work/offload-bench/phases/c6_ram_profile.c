#include <inttypes.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static volatile uint32_t internal_failures;
static uint32_t next_ram_sample;

static void ram_probe_alloc_failure(size_t size, uint32_t caps, const char *function_name)
{
    (void)function_name;
    if (size && !(caps & MALLOC_CAP_SPIRAM)) {
        __atomic_add_fetch(&internal_failures, 1, __ATOMIC_RELAXED);
    }
}

void ram_probe_log(const char *stage, uint32_t bytes)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI("ram_c6", "%s bytes=%" PRIu32 " free=%u largest=%u min=%u alloc_fail=%" PRIu32,
             stage, bytes, (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps),
             __atomic_load_n(&internal_failures, __ATOMIC_RELAXED));
}

static void ram_probe_progress(uint32_t bytes)
{
    if (next_ram_sample == 0) {
        next_ram_sample = 256 * 1024;
    }
    if (bytes >= next_ram_sample) {
        ram_probe_log("stream", bytes);
        next_ram_sample += 256 * 1024;
    }
}

static void ram_probe_stacks(void)
{
    static const char *const names[] = {"ml_net_io", "ml_wg_mgr", "ml_derp_tx", "ml_coord"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        TaskHandle_t task = xTaskGetHandle(names[i]);
        if (task) {
            ESP_LOGI("ram_stack", "%s min_unused=%u", names[i],
                     (unsigned)uxTaskGetStackHighWaterMark(task));
        }
    }
}
