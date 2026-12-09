"""Compare CPU and DMA costs of cached versus uncached Hosted RX buffers."""


def instrument_read_cost(driver, edit):
    anchor = "static _Atomic uint32_t rx_stats[RX_STAGE_COUNT];"
    edit(driver, anchor, anchor + """
static _Atomic uint32_t rx_cpu_copy_cycles, rx_cpu_copy_bytes, rx_cpu_handoff_us;

static void log_rx_cpu_cost(void)
{
    uint32_t cycles = atomic_exchange_explicit(&rx_cpu_copy_cycles, 0, memory_order_relaxed);
    uint32_t bytes = atomic_exchange_explicit(&rx_cpu_copy_bytes, 0, memory_order_relaxed);
    uint32_t handoff = atomic_exchange_explicit(&rx_cpu_handoff_us, 0, memory_order_relaxed);
    ESP_LOGI(TAG, "RX CPU copy_cycles=%" PRIu32 " copy_bytes=%" PRIu32 " drain_us=%" PRIu32,
             cycles, bytes, handoff);
}
""")
    # The copy helper is earlier in the file than the read-loop statistics.
    edit(driver, "static void bench_copy_stream_packet(void *destination, const void *source, size_t size)",
         "static void record_rx_cpu_copy(uint32_t cycles, uint32_t bytes);\n\n"
         "static void bench_copy_stream_packet(void *destination, const void *source, size_t size)")
    edit(driver, "    if (method == 1) {\n        bench_pie_copy64(destination, source, size / 64);",
         "    uint32_t copy_start = esp_cpu_get_cycle_count();\n"
         "    if (method == 1) {\n        bench_pie_copy64(destination, source, size / 64);")
    edit(driver, "    bench_copy_bytes[method] += size;",
         "    record_rx_cpu_copy(esp_cpu_get_cycle_count() - copy_start, size);\n"
         "    bench_copy_bytes[method] += size;")
    edit(driver, "static void log_rx_cpu_cost(void)", """static void record_rx_cpu_copy(uint32_t cycles, uint32_t bytes)
{
    atomic_fetch_add_explicit(&rx_cpu_copy_cycles, cycles, memory_order_relaxed);
    atomic_fetch_add_explicit(&rx_cpu_copy_bytes, bytes, memory_order_relaxed);
}

static void log_rx_cpu_cost(void)""")
    edit(driver, "static void sdio_data_to_rx_buf_task(void const* pvParameters)\n{",
         "static void record_rx_cpu_handoff(uint32_t elapsed);\n\n"
         "static void sdio_data_to_rx_buf_task(void const* pvParameters)\n{")
    edit(driver, '\t\tif (sdio_push_data_to_queue(buf, len))\n\t\t\tESP_LOGE(TAG, "Failed to push data to rx queue");',
         """        const int64_t drain_start = esp_timer_get_time();
        esp_err_t result = sdio_push_data_to_queue(buf, len);
        record_rx_cpu_handoff(esp_timer_get_time() - drain_start);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "Failed to push data to rx queue");
        }""")
    edit(driver, "static void log_rx_cpu_cost(void)", """static void record_rx_cpu_handoff(uint32_t elapsed)
{
    atomic_fetch_add_explicit(&rx_cpu_handoff_us, elapsed, memory_order_relaxed);
}

static void log_rx_cpu_cost(void)""")
    edit(driver, "    guition_log_sdmmc_cache_profile();",
         "    guition_log_sdmmc_cache_profile();\n    log_rx_cpu_cost();")


def instrument_uncached_rx(bench, driver, edit):
    trans = bench.parent / "idf554/components/esp_driver_sdmmc/src/sdmmc_transaction.c"
    cmake = bench / "p4-bulk/local/espressif__esp_hosted/CMakeLists.txt"
    edit(cmake, "PRIV_REQUIRES soc esp_netif", "PRIV_REQUIRES soc esp_mm esp_hw_support esp_netif")
    include = '#include "mempool.h"'
    edit(driver, include, include + '\n#include "esp_cache.h"\n#include "esp_memory_utils.h"\n#include "hal/cache_ll.h"')
    edit(driver, "static void bench_copy_stream_packet(void *destination, const void *source, size_t size)",
         """static void copy_uncached_packet(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const volatile uint8_t *input = source;
    if ((((uintptr_t)output | (uintptr_t)input) & 3u) == 0) {
        while (size >= sizeof(uint32_t)) {
            uint32_t word = *(const volatile uint32_t *)input;
            memcpy(output, &word, sizeof(word));
            input += sizeof(word);
            output += sizeof(word);
            size -= sizeof(word);
        }
    }
    while (size--) {
        *output++ = *input++;
    }
}

static void bench_copy_stream_packet(void *destination, const void *source, size_t size)""")
    edit(driver, "    if (method == 1) {\n        bench_pie_copy64(destination, source, size / 64);",
         """    uintptr_t address = (uintptr_t)source;
    if (address >= CACHE_LL_L2MEM_NON_CACHE_ADDR(SOC_DRAM_LOW) &&
        address < CACHE_LL_L2MEM_NON_CACHE_ADDR(SOC_DRAM_HIGH)) {
        copy_uncached_packet(destination, source, size);
    } else if (method == 1) {
        bench_pie_copy64(destination, source, size / 64);""")
    import os
    if os.environ.get("GUITION_DIAG_RX_PIE") == "1":
        edit(driver, "        copy_uncached_packet(destination, source, size);",
             """        static bool pie_probe_ran;
        if (method == 1 && !pie_probe_ran) {
            static uint8_t probe_src[128] __attribute__((aligned(128)));
            static uint8_t probe_dst[128] __attribute__((aligned(128)));
            pie_probe_ran = true;
            for (unsigned i = 0; i < sizeof(probe_src); ++i) {
                probe_src[i] = i ^ 0x5a;
            }
            const uint8_t *probe_nc = (const uint8_t *)CACHE_LL_L2MEM_NON_CACHE_ADDR(probe_src);
            ESP_LOGI(TAG, "PIE_PROBE cached=%p uncached=%p dst=%p internal=%d",
                     probe_src, probe_nc, probe_dst, esp_ptr_internal(probe_src));
            bench_pie_copy64(probe_dst, probe_src, 2);
            ESP_LOGI(TAG, "PIE_PROBE cached PIE match=%d", memcmp(probe_src, probe_dst, sizeof(probe_src)) == 0);
            ESP_ERROR_CHECK(esp_cache_msync(probe_src, 128,
                ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE));
            copy_uncached_packet(probe_dst, probe_nc, sizeof(probe_src));
            ESP_LOGI(TAG, "PIE_PROBE uncached scalar match=%d", memcmp(probe_src, probe_dst, sizeof(probe_src)) == 0);
            ESP_LOGI(TAG, "PIE_PROBE starting uncached PIE src=%p dst=%p", probe_nc, probe_dst);
            bench_pie_copy64(probe_dst, probe_nc, 2);
            ESP_LOGI(TAG, "PIE_PROBE uncached PIE match=%d", memcmp(probe_src, probe_dst, sizeof(probe_src)) == 0);
            ESP_LOGI(TAG, "PIE_PROBE starting DMA buffer PIE src=%p dst=%p bytes=%zu", source, destination, size);
            bench_pie_copy64(destination, source, size / 64);
            ESP_LOGI(TAG, "PIE_PROBE DMA buffer PIE finished");
        }
        copy_uncached_packet(destination, source, size);""")
    # The driver already has a double buffer and does not recycle a reader-owned slot.
    edit(driver, "} buf_info_t;", "    bool uncached_ready;\n} buf_info_t;")
    edit(driver, "static uint8_t * sdio_rx_get_buffer(uint32_t len)\n{",
         "void guition_sdmmc_deferred_rx_range(void *buffer, size_t size);\n\n"
         "static uint8_t * sdio_rx_get_buffer(uint32_t len)\n{")
    edit(driver, "\t\t*buf = newbuf;\n\t\tdouble_buf.buffer[index].buf_size = len;",
         "\t\t*buf = newbuf;\n\t\tdouble_buf.buffer[index].buf_size = len;\n"
         "        double_buf.buffer[index].uncached_ready = false;")
    edit(driver, '''\t\tESP_LOGD(TAG, "buf %d size: %ld", index, double_buf.buffer[index].buf_size);
\t}
\treturn *buf;''', '''\t\tESP_LOGD(TAG, "buf %d size: %ld", index, double_buf.buffer[index].buf_size);
\t}
    buf_info_t *slot = &double_buf.buffer[index];
    if (!slot->uncached_ready && esp_ptr_internal(*buf)) {
        slot->uncached_ready = esp_cache_msync(*buf, slot->buf_size,
            ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE) == ESP_OK;
    }
\treturn *buf;''')
    edit(driver, "\tptr->buf = buf;\n\tptr->buf_size = new_buf_size;",
         "\tptr->buf = buf;\n\tptr->buf_size = new_buf_size;\n    ptr->uncached_ready = false;")
    edit(driver, "\t\tbuf = double_buf.buffer[double_buf.read_index].buf;",
         """        const buf_info_t *slot = &double_buf.buffer[double_buf.read_index];
        buf = slot->uncached_ready ? (uint8_t *)CACHE_LL_L2MEM_NON_CACHE_ADDR(slot->buf) : slot->buf;""")
    edit(driver, "\t\tdata_left = len_from_slave;\n\t\tpos = rxbuff;",
         """        const buf_info_t *slot = &double_buf.buffer[double_buf.write_index];
        const bool uncached = slot->uncached_ready;
        if (uncached) {
            guition_sdmmc_deferred_rx_range(rxbuff, slot->buf_size);
        }
\t\tdata_left = len_from_slave;
\t\tpos = rxbuff;""")
    edit(driver, "        rx_measure(RX_DMA, esp_timer_get_time() - dma_start);",
         """        if (uncached) {
            guition_sdmmc_deferred_rx_range(NULL, 0);
            __asm__ volatile("fence iorw, iorw" ::: "memory");
        }
        rx_measure(RX_DMA, esp_timer_get_time() - dma_start);""")
    instrument_fifo_rx_scope(trans, edit)
    for stage, direction in [(0, "C2M"), (1, "M2C")]:
        anchor = f"ret = guition_sdmmc_cache_sync({stage}, cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_{direction});"
        if stage == 0:
            edit(trans, anchor, f"""if (deferred_fifo_contains(cmdinfo->data, cache_sync_len)) {{
            ret = ESP_OK;
        }} else {{
            {anchor}
        }}""")
        else:
            edit(trans, anchor, f"""if (!deferred_fifo_contains(cmdinfo->data, cache_sync_len)) {{
            {anchor}
        }}""")


def instrument_fifo_rx_scope(trans, edit):
    edit(trans, "static bool cache_profile_fifo;", """static bool cache_profile_fifo;
static _Atomic uintptr_t deferred_fifo_base;
static _Atomic size_t deferred_fifo_size;

void guition_sdmmc_deferred_rx_range(void *buffer, size_t size)
{
    atomic_store_explicit(&deferred_fifo_size, size, memory_order_relaxed);
    atomic_store_explicit(&deferred_fifo_base, (uintptr_t)buffer, memory_order_release);
}

static bool deferred_fifo_contains(const void *buffer, size_t size)
{
    uintptr_t base = atomic_load_explicit(&deferred_fifo_base, memory_order_acquire);
    size_t range = atomic_load_explicit(&deferred_fifo_size, memory_order_relaxed);
    uintptr_t offset = (uintptr_t)buffer - base;
    return cache_profile_fifo && base && offset < range && size <= range - offset;
}""")


def instrument_batched_rx_sync(bench, driver, edit):
    trans = bench.parent / "idf554/components/esp_driver_sdmmc/src/sdmmc_transaction.c"
    cmake = bench / "p4-bulk/local/espressif__esp_hosted/CMakeLists.txt"
    edit(cmake, "PRIV_REQUIRES soc esp_netif", "PRIV_REQUIRES soc esp_mm esp_hw_support esp_netif")
    include = '#include "mempool.h"'
    edit(driver, include, include + '\n#include "esp_cache.h"\n#include "esp_memory_utils.h"')

    edit(driver, "} buf_info_t;", "    bool cache_clean;\n} buf_info_t;")
    edit(driver, "\t\t*buf = newbuf;\n\t\tdouble_buf.buffer[index].buf_size = len;",
         "\t\t*buf = newbuf;\n\t\tdouble_buf.buffer[index].buf_size = len;\n"
         "        double_buf.buffer[index].cache_clean = false;")
    edit(driver, "\tptr->buf = buf;\n\tptr->buf_size = new_buf_size;",
         "\tptr->buf = buf;\n\tptr->buf_size = new_buf_size;\n    ptr->cache_clean = false;")

    edit(driver, "static uint8_t * sdio_rx_get_buffer(uint32_t len)\n{",
         """void guition_sdmmc_deferred_rx_range(void *buffer, size_t size);
esp_err_t guition_sdmmc_invalidate_rx_batch(void *buffer, size_t size);

static uint8_t * sdio_rx_get_buffer(uint32_t len)
{""")
    edit(driver, "\t\tdata_left = len_from_slave;\n\t\tpos = rxbuff;",
         """        size_t invalidate_size = 0;
#if H_SDIO_RX_BLOCK_ONLY_XFER && !H_SDIO_CHECKSUM
        /* The stream parser only reads the source in this configuration.
         * Aligned block transfers cannot take the CPU-copy bounce path. */
        const size_t padded = ((len_from_slave + ESP_BLOCK_SIZE - 1) / ESP_BLOCK_SIZE) * ESP_BLOCK_SIZE;
        buf_info_t *slot = &double_buf.buffer[double_buf.write_index];
        if (esp_ptr_internal(rxbuff) && padded <= slot->buf_size &&
            (uintptr_t)rxbuff % HOSTED_MEM_ALIGNMENT == 0 &&
            ESP_BLOCK_SIZE % HOSTED_MEM_ALIGNMENT == 0) {
            /* Drain any dirty lines left by prior users of the allocation once. */
            if (!slot->cache_clean) {
                slot->cache_clean = esp_cache_msync(rxbuff, slot->buf_size,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE) == ESP_OK;
            }
            if (slot->cache_clean) {
                invalidate_size = padded;
                guition_sdmmc_deferred_rx_range(rxbuff, invalidate_size);
            }
        }
#endif
\t\tdata_left = len_from_slave;
\t\tpos = rxbuff;""")
    edit(driver, "        rx_measure(RX_DMA, esp_timer_get_time() - dma_start);",
         """        if (invalidate_size) {
            guition_sdmmc_deferred_rx_range(NULL, 0);
            if (!ret) {
                ret = guition_sdmmc_invalidate_rx_batch(rxbuff, invalidate_size);
            }
        }
        rx_measure(RX_DMA, esp_timer_get_time() - dma_start);""")

    instrument_fifo_rx_scope(trans, edit)
    sync = "esp_err_t guition_sdmmc_cache_sync(unsigned stage, void *ptr, size_t size, int flags)"
    edit(trans, sync + "\n{\n    if (!cache_profile_fifo) {\n        return esp_cache_msync(ptr, size, flags);\n    }",
         "static esp_err_t profile_cache_sync(unsigned stage, void *ptr, size_t size, int flags)\n{")
    edit(trans, "void guition_log_sdmmc_cache_profile(void)",
         sync + """
{
    if (!cache_profile_fifo) {
        return esp_cache_msync(ptr, size, flags);
    }
    return profile_cache_sync(stage, ptr, size, flags);
}

esp_err_t guition_sdmmc_invalidate_rx_batch(void *buffer, size_t size)
{
    return profile_cache_sync(1, buffer, size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

void guition_log_sdmmc_cache_profile(void)""")
    for stage, direction in ((0, "C2M"), (1, "M2C")):
        anchor = f"ret = guition_sdmmc_cache_sync({stage}, cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_{direction});"
        if stage == 0:
            edit(trans, anchor, "ret = deferred_fifo_contains(cmdinfo->data, cache_sync_len) ?\n"
                 f"            ESP_OK : guition_sdmmc_cache_sync({stage}, cmdinfo->data, cache_sync_len, "
                 f"ESP_CACHE_MSYNC_FLAG_DIR_{direction});")
        else:
            edit(trans, anchor, "if (!deferred_fifo_contains(cmdinfo->data, cache_sync_len)) {\n"
                 f"            {anchor}\n        }}")
