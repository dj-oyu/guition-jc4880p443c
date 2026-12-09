"""Let the socket fill the existing C6 SDIO transmit buffer in place."""


def instrument(host, component, work, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 41)", "(phase >= 24 && phase <= 51)")
    # lwIP recv already returns the bytes queued now after the first blocking read.
    edit(phase, "esp_err_t result = drain(NULL, -1, true, true);",
         "esp_err_t result = drain(NULL, -1, true, phase < 50);")
    edit(phase, "receive_only = phase == 13 || phase == 14;",
         "receive_only = phase == 13 || phase == 14 || phase == 43;")
    edit(phase, "bench_cache_rcv_timeout = phase == 40;",
         "bench_cache_rcv_timeout = phase == 40 || phase >= 42;\n    bench_direct_tx = phase == 42 || phase >= 44;\n"
         "    bench_tx_wait_stats = (phase >= 44 && phase <= 48) || phase == 51;\n"
         "    bench_heap_timing = phase == 45 || phase == 46;\n"
         "    bench_trace_tx_done = phase == 47 || phase == 48;\n    bench_trace_tx_live = phase == 48;\n"
         "    bench_ram_progress = phase < 49;\n"
         "    if (phase == 43) {\n        compact_stream = false;\n    }")
    edit(phase, "phase == 37 || phase == 38 ? 24", "phase == 37 || phase == 38 || phase == 46 ? 24")
    edit(phase, "static uint32_t next_ram_sample;",
         "static uint32_t next_ram_sample;\nstatic bool bench_ram_progress = true;")
    edit(phase, "            ram_probe_progress(sent);",
         "            if (bench_ram_progress) {\n                ram_probe_progress(sent);\n            }")
    edit(phase, "static bool compact_stream;", """static bool compact_stream;
static bool bench_direct_tx;
extern bool bench_tx_wait_stats;
extern bool bench_heap_timing;
extern bool bench_trace_tx_done;
extern bool bench_trace_tx_live;
void *bench_sdio_tx_alloc(size_t capacity);
void bench_sdio_tx_release(void *buffer);
esp_err_t bench_sdio_tx_commit(void *buffer, size_t length);
void bench_sdio_tx_report(void);""")
    edit(phase, "    do {\n        size_t available = capacity - used;",
         """    void *dma_buffer = NULL;
    do {
        if (bench_direct_tx && !dma_buffer) {
            dma_buffer = bench_sdio_tx_alloc(capacity);
            if (!dma_buffer) {
                result = ESP_ERR_NO_MEM;
                count = -1;
                break;
            }
            payload = (uint8_t *)dma_buffer + sizeof(struct esp_payload_header);
        }
        size_t available = capacity - used;""")
    edit(phase, "            result = guition_bulk_send(record, record_size);",
         """            if (dma_buffer) {
                result = bench_sdio_tx_commit(dma_buffer, record_size);
                dma_buffer = NULL;
            } else {
                result = guition_bulk_send(record, record_size);
            }""")
    edit(phase, "    } while (count > 0);\n\n    ESP_LOGI(\"dma_c6\",",
         """    } while (count > 0);
    if (dma_buffer) {
        bench_sdio_tx_release(dma_buffer);
    }
    if (bench_tx_wait_stats) {
        bench_sdio_tx_report();
    }
    if (bench_heap_timing) {
        extern void bench_heap_report(void);
        bench_heap_report();
    }

    ESP_LOGI("dma_c6",""")

    driver = host / "main/sdio_slave_api.c"
    source = driver.read_text(encoding="utf-8")
    definition = "static int32_t sdio_write(interface_handle_t *handle, interface_buffer_handle_t *buf_handle)\n{"
    start = source.index("#if !SIMPLIFIED_SDIO_SLAVE", source.index(definition))
    end = source.index("\n#if ESP_PKT_STATS", start)
    queue = source[start:end]
    edit(driver, queue, """    if (sdio_queue_tx_buffer(sendbuf, total_len, false) != ESP_OK) {
        return ESP_FAIL;
    }
""")
    edit(driver, "uint16_t offset = sizeof(struct esp_payload_header);\n\tint ret = 0;",
         "uint16_t offset = sizeof(struct esp_payload_header);")
    acquire = "if (xSemaphoreTake(sdio_send_queue_sem, portMAX_DELAY) != pdTRUE)"
    assert queue.count(acquire) == 1
    edit(driver, definition, QUEUE_API.format(
        queue=queue.replace(acquire, "if (sdio_take_tx_credit(sample_wait) != pdTRUE)")
    ) + "\n" + definition)
    edit(driver, "static const char *TAG = \"SDIO_SLAVE\";",
         """#include "esp_timer.h"
static const char *TAG = "SDIO_SLAVE";
bool bench_trace_tx_done;
bool bench_trace_tx_live;
static volatile bool bench_waiting_for_credit;
static volatile uint32_t bench_first_done_isr_us, bench_first_done_task_us;

void bench_sdio_done_interrupt(void)
{
    if (bench_trace_tx_done && bench_waiting_for_credit && !bench_first_done_isr_us) {
        bench_first_done_isr_us = (uint32_t)esp_timer_get_time();
    }
}""")
    edit(driver, "		xSemaphoreGive(sdio_send_queue_sem);\n		sdio_buffer_tx_free(sendbuf_p);",
         """        if (bench_trace_tx_done && bench_waiting_for_credit && !bench_first_done_task_us) {
            bench_first_done_task_us = (uint32_t)esp_timer_get_time();
        }
		xSemaphoreGive(sdio_send_queue_sem);
		sdio_buffer_tx_free(sendbuf_p);""")
    sdk = work / "idf554/components/esp_driver_sdio/src/sdio_slave.c"
    edit(sdk, "            ret = xQueueSendFromISR(context.ret_queue, &finished_arg, &yield);",
         """            extern void bench_sdio_done_interrupt(void);
            bench_sdio_done_interrupt();
            ret = xQueueSendFromISR(context.ret_queue, &finished_arg, &yield);""")
    wireguard = component / "components/wireguard_lwip/src/wireguardif.c"
    edit(wireguard, "bool bench_wg_inplace;", HEAP_METRICS + "\nbool bench_wg_inplace;")
    edit(wireguard, "                    pbuf = pbuf_alloc(PBUF_TRANSPORT, plaintext_len, PBUF_RAM);",
         """                    int64_t started = bench_heap_timing ? esp_timer_get_time() : 0;
                    pbuf = pbuf_alloc(PBUF_TRANSPORT, plaintext_len, PBUF_RAM);
                    if (started) {
                        uint32_t elapsed = esp_timer_get_time() - started;
                        ++bench_heap_count;
                        bench_heap_us += elapsed;
                        if (elapsed > bench_heap_max) {
                            bench_heap_max = elapsed;
                        }
                    }""")


HEAP_METRICS = r'''
#include "esp_timer.h"
bool bench_heap_timing;
static uint32_t bench_heap_count, bench_heap_max;
static int64_t bench_heap_us;

void bench_heap_report(void)
{
    ESP_LOGI("plain_heap", "count=%lu total_us=%lld max_us=%lu",
             (unsigned long)bench_heap_count, (long long)bench_heap_us, (unsigned long)bench_heap_max);
}
'''


QUEUE_API = r'''
#include "esp_timer.h"

bool bench_tx_wait_stats;
static uint32_t bench_waits, bench_wait_max_us, bench_reserve_empty;
static int64_t bench_wait_us;
static uint32_t bench_irq_samples, bench_task_samples, bench_irq_max_us, bench_recycle_max_us;
static uint64_t bench_irq_us, bench_recycle_us;

void bench_sdio_tx_report(void)
{{
    ESP_LOGI(TAG, "media_tx_queue waits=%lu total_us=%lld max_us=%lu reserve_empty=%lu",
             (unsigned long)bench_waits, (long long)bench_wait_us,
             (unsigned long)bench_wait_max_us, (unsigned long)bench_reserve_empty);
    if (bench_trace_tx_done) {{
        ESP_LOGI(TAG, "media_tx_stages irq_samples=%lu before_irq_us=%llu before_irq_max=%lu"
                      " task_samples=%lu irq_to_recycle_us=%llu irq_to_recycle_max=%lu",
                 (unsigned long)bench_irq_samples, (unsigned long long)bench_irq_us,
                 (unsigned long)bench_irq_max_us, (unsigned long)bench_task_samples,
                 (unsigned long long)bench_recycle_us, (unsigned long)bench_recycle_max_us);
    }}
}}

static BaseType_t sdio_take_tx_credit(bool sample)
{{
    if (!sample) {{
        return xSemaphoreTake(sdio_send_queue_sem, portMAX_DELAY);
    }}
    if (xSemaphoreTake(sdio_send_queue_sem, 0) == pdTRUE) {{
        return pdTRUE;
    }}
    if (bench_trace_tx_live) {{
        ESP_LOGI("sdio_trace", "c6_begin id=%lu", (unsigned long)bench_waits);
    }}
    int64_t start = esp_timer_get_time();
    if (bench_trace_tx_done) {{
        bench_first_done_isr_us = 0;
        bench_first_done_task_us = 0;
        bench_waiting_for_credit = true;
    }}
    BaseType_t result = xSemaphoreTake(sdio_send_queue_sem, portMAX_DELAY);
    uint32_t elapsed = esp_timer_get_time() - start;
    if (bench_trace_tx_done) {{
        bench_waiting_for_credit = false;
        const uint32_t isr = bench_first_done_isr_us;
        const uint32_t task = bench_first_done_task_us;
        if (isr) {{
            const uint32_t until_irq = isr - (uint32_t)start;
            ++bench_irq_samples;
            bench_irq_us += until_irq;
            if (until_irq > bench_irq_max_us) {{
                bench_irq_max_us = until_irq;
            }}
            if (task && task - isr <= elapsed) {{
                const uint32_t recycle = task - isr;
                ++bench_task_samples;
                bench_recycle_us += recycle;
                if (recycle > bench_recycle_max_us) {{
                    bench_recycle_max_us = recycle;
                }}
            }}
        }}
    }}
    ++bench_waits;
    bench_wait_us += elapsed;
    if (elapsed > bench_wait_max_us) {{
        bench_wait_max_us = elapsed;
    }}
    if (bench_trace_tx_live) {{
        ESP_LOGI("sdio_trace", "c6_end id=%lu us=%lu",
                 (unsigned long)(bench_waits - 1), (unsigned long)elapsed);
    }}
    return result;
}}

// Takes ownership of the pool block on both success and failure.
static esp_err_t sdio_queue_tx_buffer(uint8_t *sendbuf, size_t total_len, bool sample_wait)
{{
    esp_err_t ret;
{queue}
    return ESP_OK;
}}

void *bench_sdio_tx_alloc(size_t capacity)
{{
    void *buffer = sdio_buffer_tx_alloc(sizeof(struct esp_payload_header) + capacity, 0);
    if (!buffer && bench_tx_wait_stats) {{
        ++bench_reserve_empty;
    }}
    return buffer;
}}

void bench_sdio_tx_release(void *buffer)
{{
    sdio_buffer_tx_free(buffer);
}}

esp_err_t bench_sdio_tx_commit(void *buffer, size_t length)
{{
    if (if_handle_g.state < ACTIVE || is_host_power_saving()) {{
        sdio_buffer_tx_free(buffer);
        return ESP_ERR_INVALID_STATE;
    }}
    interface_buffer_handle_t packet = {{.if_type = ESP_TEST_IF, .payload_len = length}};
    update_tx_header(buffer, &packet);
    return sdio_queue_tx_buffer(buffer, sizeof(struct esp_payload_header) + length, bench_tx_wait_stats);
}}
'''
