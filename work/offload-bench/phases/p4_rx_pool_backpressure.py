"""Wait for a Hosted buffer while retaining the unread SDIO burst."""


def instrument(bench, sink, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, '#include "mempool.h"', '''#include "mempool.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"''')
    edit(driver, "static inline void sdio_mempool_create", POOL_STATS + "\nstatic inline void sdio_mempool_create")
    edit(driver, "\tassert(buf_mp_g);", """\tassert(buf_mp_g);
    sdio_pool_slots = xSemaphoreCreateCounting(config.num_blocks, config.num_blocks);
    assert(sdio_pool_slots);
    sdio_rx_pool_waits = 0;
    sdio_rx_pool_wait_us = 0;
    sdio_rx_pool_max_us = 0;""")
    edit(driver, "\thosted_mempool_destroy(buf_mp_g);", """    if (sdio_pool_slots) {
        vSemaphoreDelete(sdio_pool_slots);
        sdio_pool_slots = NULL;
    }
\thosted_mempool_destroy(buf_mp_g);""")
    edit(driver, """static inline void *sdio_buffer_alloc(uint need_memset)
{
\tMEMPOOL_ALLOC(buf_mp_g, curr_transfer_size, need_memset);
}

static inline void sdio_buffer_free(void *buf)
{
\tMEMPOOL_FREE(buf_mp_g, buf);
}""", POOL_ALLOC)

    source = driver.read_text(encoding="utf-8")
    start = source.index("\t\t/* Allocate rx buffer */", source.index("// extract packets from the stream"))
    copy_args = source.index("(pkt_rxbuff, buf, packet_size);", start)
    end = source.rindex("\n", start, copy_args) + 1
    edit(driver, source[start:end], """        packet_size = len + offset;
        if (packet_size > buf_len) {
            ESP_LOGE(TAG, "packet size[%lu]>[%lu] too big for remaining stream data", packet_size, buf_len);
            return ESP_FAIL;
        }

        pkt_rxbuff = sdio_rx_buffer_alloc();
        if (!pkt_rxbuff) {
            ESP_LOGE(TAG, "SDIO RX pool wait failed");
            return ESP_ERR_NO_MEM;
        }

""")
    edit(driver, """\t\tif (sdio_push_pkt_to_queue(pkt_rxbuff, len, offset)) {
\t\t\tESP_LOGI(TAG, "Failed to push a packet to queue from stream");
\t\t}""", """        if (sdio_push_pkt_to_queue(pkt_rxbuff, len, offset)) {
            sdio_buffer_free(pkt_rxbuff);
            ESP_LOGE(TAG, "Failed to push a packet to queue from stream");
            return ESP_FAIL;
        }""")
    edit(sink, '    ESP_LOGI("phase_bench", "PASS', """    extern void bench_sdio_rx_pool_report(void);
    bench_sdio_rx_pool_report();
    ESP_LOGI("phase_bench", "PASS""")


POOL_STATS = r'''
#if H_USE_MEMPOOL
static SemaphoreHandle_t sdio_pool_slots;
static uint32_t sdio_rx_pool_waits, sdio_rx_pool_wait_us, sdio_rx_pool_max_us;
#endif

void bench_sdio_rx_pool_report(void)
{
#if H_USE_MEMPOOL
    ESP_LOGI("sdio_rx_pool", "waits=%u total_us=%u max_us=%u",
             (unsigned)__atomic_load_n(&sdio_rx_pool_waits, __ATOMIC_RELAXED),
             (unsigned)__atomic_load_n(&sdio_rx_pool_wait_us, __ATOMIC_RELAXED),
             (unsigned)__atomic_load_n(&sdio_rx_pool_max_us, __ATOMIC_RELAXED));
#endif
}
'''


POOL_ALLOC = r'''
#if H_USE_MEMPOOL
static void *sdio_buffer_alloc_after_take(uint need_memset)
{
    void *buffer = hosted_mempool_alloc(buf_mp_g, curr_transfer_size, need_memset);
    if (!buffer) {
        xSemaphoreGive(sdio_pool_slots);
    }
    return buffer;
}
#endif

static inline void *sdio_buffer_alloc(uint need_memset)
{
#if H_USE_MEMPOOL
    if (xSemaphoreTake(sdio_pool_slots, 0) != pdTRUE) {
        return NULL;
    }
    return sdio_buffer_alloc_after_take(need_memset);
#else
    MEMPOOL_ALLOC(buf_mp_g, curr_transfer_size, need_memset);
#endif
}

static inline void sdio_buffer_free(void *buf)
{
#if H_USE_MEMPOOL
    if (buf && hosted_mempool_free(buf_mp_g, buf) == MEMPOOL_OK) {
        xSemaphoreGive(sdio_pool_slots);
    }
#else
    MEMPOOL_FREE(buf_mp_g, buf);
#endif
}

static void *sdio_rx_buffer_alloc(void)
{
    void *buffer = sdio_buffer_alloc(MEMSET_REQUIRED);
#if H_USE_MEMPOOL
    if (!buffer) {
        // The fenced DMA buffer remains owned by this task while it waits.
        const int64_t start = esp_timer_get_time();
        const bool acquired = xSemaphoreTake(sdio_pool_slots, pdMS_TO_TICKS(3000)) == pdTRUE;
        const uint32_t elapsed = esp_timer_get_time() - start;
        const uint32_t longest = __atomic_load_n(&sdio_rx_pool_max_us, __ATOMIC_RELAXED);
        __atomic_fetch_add(&sdio_rx_pool_waits, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&sdio_rx_pool_wait_us, elapsed, __ATOMIC_RELAXED);
        if (elapsed > longest) {
            __atomic_store_n(&sdio_rx_pool_max_us, elapsed, __ATOMIC_RELAXED);
        }
        if (acquired) {
            buffer = sdio_buffer_alloc_after_take(MEMSET_REQUIRED);
        }
    }
#endif
    return buffer;
}
'''
