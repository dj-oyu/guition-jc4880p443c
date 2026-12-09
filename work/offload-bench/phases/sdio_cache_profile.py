"""Break down cache synchronization on the P4 SDIO receive path."""


def instrument_cache(bench, driver, edit):
    sdmmc = bench.parent / "idf554/components/esp_driver_sdmmc/src"
    trans = sdmmc / "sdmmc_transaction.c"
    host = sdmmc / "sdmmc_host.c"
    edit(trans, '#include "esp_timer.h"',
         '#include "esp_timer.h"\n#include <inttypes.h>\n#include <stdatomic.h>')
    edit(trans, "static QueueHandle_t s_request_mutex;",
         CACHE_COUNTERS + "\nstatic QueueHandle_t s_request_mutex;")
    acquire = "    xSemaphoreTake(s_request_mutex, portMAX_DELAY);"
    edit(trans, acquire, acquire + '''
    cache_profile_fifo = cmdinfo->data && cmdinfo->opcode == SD_IO_RW_EXTENDED &&
        !(cmdinfo->arg & (1U << 31)) &&
        ((cmdinfo->arg >> SD_ARG_CMD53_FUNC_SHIFT) & SD_ARG_CMD53_FUNC_MASK) == 1 &&
        ((cmdinfo->arg >> SD_ARG_CMD53_REG_SHIFT) & SD_ARG_CMD53_REG_MASK) >= 0x10000;''')
    edit(trans, "ret = esp_cache_msync((void *)cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_C2M);",
         "ret = guition_sdmmc_cache_sync(0, cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_C2M);")
    edit(trans, "ret = esp_cache_msync((void *)cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);",
         "ret = guition_sdmmc_cache_sync(1, cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);")
    edit(trans, "    xSemaphoreGive(s_request_mutex);",
         "    cache_profile_fifo = false;\n    xSemaphoreGive(s_request_mutex);")
    edit(host, "static size_t get_free_descriptors_count(void)",
         "esp_err_t guition_sdmmc_cache_sync(unsigned stage, void *ptr, size_t size, int flags);\n\n"
         "static size_t get_free_descriptors_count(void)")
    edit(host, "esp_cache_msync((void *)desc, sizeof(sdmmc_desc_t), ESP_CACHE_MSYNC_FLAG_DIR_C2M)",
         "guition_sdmmc_cache_sync(2, desc, sizeof(sdmmc_desc_t), ESP_CACHE_MSYNC_FLAG_DIR_C2M)")
    edit(host, "esp_cache_msync((void *)desc, sizeof(sdmmc_desc_t), ESP_CACHE_MSYNC_FLAG_DIR_M2C)",
         "guition_sdmmc_cache_sync(3, desc, sizeof(sdmmc_desc_t), ESP_CACHE_MSYNC_FLAG_DIR_M2C)")
    edit(driver, "void guition_log_sdio_rx_profile(void)\n{",
         "void guition_log_sdmmc_cache_profile(void);\n\nvoid guition_log_sdio_rx_profile(void)\n{"
         "\n    guition_log_sdmmc_cache_profile();")


CACHE_COUNTERS = r'''
enum { CACHE_STAGES = 4 };
static _Atomic uint32_t cache_calls[CACHE_STAGES], cache_us[CACHE_STAGES], cache_bytes[CACHE_STAGES];
/* SDMMC FIFO reads and descriptor operations are serialized by s_request_mutex. */
static bool cache_profile_fifo;

esp_err_t guition_sdmmc_cache_sync(unsigned stage, void *ptr, size_t size, int flags)
{
    if (!cache_profile_fifo) {
        return esp_cache_msync(ptr, size, flags);
    }
    int64_t start = esp_timer_get_time();
    esp_err_t result = esp_cache_msync(ptr, size, flags);
    uint32_t elapsed = esp_timer_get_time() - start;
    atomic_fetch_add_explicit(&cache_calls[stage], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&cache_us[stage], elapsed, memory_order_relaxed);
    atomic_fetch_add_explicit(&cache_bytes[stage], size, memory_order_relaxed);
    return result;
}

void guition_log_sdmmc_cache_profile(void)
{
    uint32_t calls[CACHE_STAGES], us[CACHE_STAGES], bytes[CACHE_STAGES];
    for (unsigned i = 0; i < CACHE_STAGES; ++i) {
        calls[i] = atomic_exchange_explicit(&cache_calls[i], 0, memory_order_relaxed);
        us[i] = atomic_exchange_explicit(&cache_us[i], 0, memory_order_relaxed);
        bytes[i] = atomic_exchange_explicit(&cache_bytes[i], 0, memory_order_relaxed);
    }
    ESP_LOGI("sdio_cache", "FIFO cache counts=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
             " us=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
             " bytes=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32,
             calls[0], calls[1], calls[2], calls[3], us[0], us[1], us[2], us[3],
             bytes[0], bytes[1], bytes[2], bytes[3]);
}
'''
