"""Exercise a bounded SDIO IRQ wait using the existing register/FIFO path."""


def instrument(bench, edit, wait_ms):
    host = bench / "p4-bulk/local/espressif__esp_hosted"
    driver = host / "host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "static void sdio_read_task(void const* pvParameters)\n{",
         f"""volatile uint32_t bench_sdio_irq_wakes;
volatile uint32_t bench_sdio_poll_data;
volatile uint32_t bench_sdio_poll_empty;
#define BENCH_SDIO_IRQ_WAIT_TICKS pdMS_TO_TICKS({wait_ms})

static void sdio_read_task(void const* pvParameters)
{{""")
    text = driver.read_text(encoding="utf-8")
    start = text.index("\n\t\tif (!pending) {", text.index("static void sdio_read_task(void const* pvParameters)\n{"))
    end = text.index("\n\t\tpending = false;", start)
    edit(driver, text[start:end], """
        bool timeout_poll = false;
        if (!pending) {
            res = g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, BENCH_SDIO_IRQ_WAIT_TICKS);
            if (res == ESP_ERR_TIMEOUT) {
                // A timed-out IRQ wait falls through to a single register read.
                timeout_poll = true;
            } else if (res != ESP_OK) {
                ESP_LOGE(TAG, "wait_slave_intr error: %d", res);
                continue;
            } else {
                ++bench_sdio_irq_wakes;
            }
        }""")
    edit(driver, "\t\tsdio_clear_intr(interrupts);\n\n\t\tESP_LOGV",
         """        if (timeout_poll) {
            if (BIT(SDIO_INT_NEW_PACKET) & interrupts) {
                ++bench_sdio_poll_data;
            } else {
                ++bench_sdio_poll_empty;
            }
        }
        if (!timeout_poll || interrupts) {
            sdio_clear_intr(interrupts);
        }

\t\tESP_LOGV""")

    sink = bench / "p4-bulk/main/p4_phase.h"
    edit(sink, "static uint32_t relay_offset, relay_packets;", """static uint32_t relay_offset, relay_packets;
extern volatile uint32_t bench_sdio_irq_wakes, bench_sdio_poll_data, bench_sdio_poll_empty;
static uint32_t irq_begin, poll_data_begin, poll_empty_begin;""")
    edit(sink, "        dma_starts_begin = bench_dma_starts;", """        irq_begin = bench_sdio_irq_wakes;
        poll_data_begin = bench_sdio_poll_data;
        poll_empty_begin = bench_sdio_poll_empty;
        dma_starts_begin = bench_dma_starts;""")
    edit(sink, '    ESP_LOGI("phase_bench", "PASS',
         f"""    ESP_LOGI("sdio_irq", "wait_ms={wait_ms} wakes=%" PRIu32
             " poll_data=%" PRIu32 " poll_empty=%" PRIu32,
             bench_sdio_irq_wakes - irq_begin, bench_sdio_poll_data - poll_data_begin,
             bench_sdio_poll_empty - poll_empty_begin);
    ESP_LOGI("phase_bench", "PASS""")


def delay_after_irq(bench, edit, hold_ms):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "static void sdio_read_task(void const* pvParameters)\n{",
         "volatile uint32_t bench_sdio_holds;\n\nstatic void sdio_read_task(void const* pvParameters)\n{")
    edit(driver, """\t\t\tif (res != ESP_OK) {
\t\t\t\tESP_LOGE(TAG, "wait_slave_intr error: %d", res);
\t\t\t\tcontinue;
\t\t\t}
\t\t}
\t\tpending = false;""", f"""\t\t\tif (res != ESP_OK) {{
\t\t\t\tESP_LOGE(TAG, "wait_slave_intr error: %d", res);
\t\t\t\tcontinue;
\t\t\t}}
            // Let C6 enqueue more data before the first read in this burst.
            // pending bypasses this delay while draining queued packets.
            ++bench_sdio_holds;
            g_h.funcs->_h_msleep({hold_ms});
\t\t}}
\t\tpending = false;""")
    sink = bench / "p4-bulk/main/p4_phase.h"
    edit(sink, "static uint32_t relay_offset, relay_packets;", """static uint32_t relay_offset, relay_packets;
extern volatile uint32_t bench_sdio_holds;
static uint32_t irq_hold_begin;""")
    edit(sink, "        dma_starts_begin = bench_dma_starts;",
         "        irq_hold_begin = bench_sdio_holds;\n        dma_starts_begin = bench_dma_starts;")
    edit(sink, '    ESP_LOGI("phase_bench", "PASS',
         f"""    ESP_LOGI("sdio_hold", "hold_ms={hold_ms} bursts=%" PRIu32,
             bench_sdio_holds - irq_hold_begin);
    ESP_LOGI("phase_bench", "PASS""")
