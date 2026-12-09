"""Measure P4 wait stages and record where long waits occur in the stream."""


def instrument(bench, sink, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    signature = "static void sdio_read_task(void const* pvParameters)\n{"
    edit(driver, signature, COUNTERS + "\n" + signature)
    edit(driver, "			res = g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, HOSTED_BLOCK_MAX);",
         """            int64_t irq_start = bench_timeline_start();
			res = g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, HOSTED_BLOCK_MAX);
            bench_timeline_stop(0, irq_start);""")
    edit(driver, "            g_h.funcs->_h_msleep(6);", """            int64_t hold_start = bench_timeline_start();
            g_h.funcs->_h_msleep(6);
            bench_timeline_stop(1, hold_start);""")
    edit(driver, "		pending = false;\n\n		SDIO_DRV_LOCK();",
         """		pending = false;

        int64_t register_start = bench_timeline_start();
		SDIO_DRV_LOCK();""")
    edit(driver, "		rxbuff = sdio_rx_get_buffer(len_from_slave);", """        bench_timeline_stop(2, register_start);
		rxbuff = sdio_rx_get_buffer(len_from_slave);""")
    edit(driver, "		data_left = len_from_slave;\n		pos = rxbuff;",
         """        int64_t read_start = bench_timeline_start();
		data_left = len_from_slave;
		pos = rxbuff;""")
    edit(driver, "		} while (data_left);\n\n		SDIO_DRV_UNLOCK();", """		} while (data_left);
        bench_timeline_stop(3, read_start);

		SDIO_DRV_UNLOCK();""")
    edit(sink, "static uint32_t relay_offset, relay_packets;",
         """static uint32_t relay_offset, relay_packets;
extern volatile bool bench_timeline_active;
extern uint32_t bench_timeline_baseline;
extern uint32_t bench_timeline_count[4], bench_timeline_total[4], bench_timeline_long[4];
extern uint32_t bench_timeline_max[4], bench_timeline_max_offset[4];""")
    edit(sink, "        dma_starts_begin = bench_dma_starts;",
         """        bench_timeline_baseline = bench_dma_bytes;
        bench_timeline_active = true;
        dma_starts_begin = bench_dma_starts;""")
    edit(sink, '    ESP_LOGI("dma_p4",', """    bench_timeline_active = false;
    const char *const names[] = {"irq_wait", "hold", "registers", "dma"};
    for (unsigned stage = 0; stage < 4; ++stage) {
        ESP_LOGI("sdio_timeline", "%s count=%" PRIu32 " total_us=%" PRIu32 " long=%" PRIu32
                 " max_us=%" PRIu32 " offset=%" PRIu32,
                 names[stage], bench_timeline_count[stage], bench_timeline_total[stage],
                 bench_timeline_long[stage], bench_timeline_max[stage], bench_timeline_max_offset[stage]);
    }
    ESP_LOGI("dma_p4",""")


def live_samples(bench, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "uint32_t bench_timeline_baseline;",
         "uint32_t bench_timeline_baseline;\nstatic uint32_t last_wire_sample;")
    edit(driver, "        bench_timeline_stop(3, read_start);",
         """        bench_timeline_stop(3, read_start);
        if (bench_timeline_active && !ret && bench_dma_bytes - last_wire_sample >= 8192) {
            last_wire_sample = bench_dma_bytes;
            ESP_LOGI("sdio_trace", "p4_read offset=%" PRIu32, last_wire_sample - bench_timeline_baseline);
        }""")


COUNTERS = r'''
extern volatile uint32_t bench_dma_bytes;
volatile bool bench_timeline_active;
uint32_t bench_timeline_baseline;
uint32_t bench_timeline_count[4], bench_timeline_total[4], bench_timeline_long[4];
uint32_t bench_timeline_max[4], bench_timeline_max_offset[4];

static int64_t bench_timeline_start(void)
{
    return bench_timeline_active ? esp_timer_get_time() : 0;
}

static void bench_timeline_stop(unsigned stage, int64_t start)
{
    if (!start) {
        return;
    }
    const uint32_t elapsed = esp_timer_get_time() - start;
    ++bench_timeline_count[stage];
    bench_timeline_total[stage] += elapsed;
    if (elapsed >= 20000) {
        ++bench_timeline_long[stage];
    }
    if (elapsed > bench_timeline_max[stage]) {
        bench_timeline_max[stage] = elapsed;
        bench_timeline_max_offset[stage] = bench_dma_bytes - bench_timeline_baseline;
    }
}
'''


def instrument_socket_rx(driver, viewer, edit, hold_ms):
    """Measure the production read loop without adding bus transactions."""
    edit(driver, '#include "esp_cpu.h"',
         '#include "esp_cpu.h"\n#include <stdatomic.h>\n#include "esp_timer.h"')
    signature = "static void sdio_read_task(void const* pvParameters)\n{"
    edit(driver, signature, SOCKET_COUNTERS + "\n" + signature)
    edit(driver, "\t\tif (!pending) {\n\t\t\t// wait for sdio interrupt from slave",
         "        bool woke_from_irq = !pending;\n"
         "        int64_t ready_at = 0;\n"
         "\t\tif (!pending) {\n\t\t\t// wait for sdio interrupt from slave")
    irq = "\t\t\tres = g_h.funcs->_h_sdio_wait_slave_intr(sdio_handle, HOSTED_BLOCK_MAX);"
    edit(driver, irq, "            int64_t irq_start = esp_timer_get_time();\n" + irq +
         "\n            ready_at = esp_timer_get_time();\n"
         "            rx_measure(RX_IRQ_WAIT, ready_at - irq_start);")
    if hold_ms is not None:
        hold = f"            g_h.funcs->_h_msleep({hold_ms});"
        edit(driver, hold, hold + "\n            rx_measure(RX_HOLD, esp_timer_get_time() - ready_at);")
    edit(driver, "\t\tif (!(BIT(SDIO_INT_NEW_PACKET) & interrupts)) {\n",
         """\t\tif (!(BIT(SDIO_INT_NEW_PACKET) & interrupts)) {
#if DO_COMBINED_REG_READ
            uint32_t readable = 0;
            uint32_t *length_register = (uint32_t *)&reg_buf[PACKET_LEN_INDEX];
            if (!sdio_get_len_from_slave(&readable, *length_register, ACQUIRE_LOCK) && readable) {
                rx_measure(RX_NO_IRQ, 1);
                rx_measure(RX_NO_IRQ_BYTES, readable);
            }
#endif
""")
    edit(driver, "\t\tdata_left = len_from_slave;\n\t\tpos = rxbuff;",
         """        int64_t dma_start = esp_timer_get_time();
        if (woke_from_irq) {
            rx_measure(RX_IRQ_PULLS, 1);
            rx_measure(RX_READY, dma_start - ready_at);
        }
\t\tdata_left = len_from_slave;
\t\tpos = rxbuff;""")
    edit(driver, "\t\t} while (data_left);\n\n\t\tSDIO_DRV_UNLOCK();",
         """\t\t} while (data_left);
        rx_measure(RX_DMA, esp_timer_get_time() - dma_start);
        if (!ret) {
            rx_measure(RX_PULLS, 1);
            rx_measure(RX_BYTES, len_from_slave);
        }

\t\tSDIO_DRV_UNLOCK();""")
    edit(driver, "        g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, HOSTED_BLOCK_MAX);",
         """        int64_t handoff_start = esp_timer_get_time();
        g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, HOSTED_BLOCK_MAX);
        rx_measure(RX_HANDOFF, esp_timer_get_time() - handoff_start);""")
    edit(viewer, 'static const char *TAG = "mjpeg_viewer";',
         'static const char *TAG = "mjpeg_viewer";\nvoid guition_log_sdio_rx_profile(void);')
    edit(viewer, "    p4_sdio_socket_take_stats();\n",
         "    p4_sdio_socket_take_stats();\n    guition_log_sdio_rx_profile();\n")
    edit(viewer, "            interval_start = now;",
         "            guition_log_sdio_rx_profile();\n            interval_start = now;")


SOCKET_COUNTERS = r"""
enum rx_stage {
    RX_IRQ_WAIT, RX_HOLD, RX_IRQ_PULLS, RX_READY, RX_DMA, RX_HANDOFF,
    RX_NO_IRQ, RX_NO_IRQ_BYTES, RX_PULLS, RX_BYTES, RX_STAGE_COUNT
};
static _Atomic uint32_t rx_stats[RX_STAGE_COUNT];

static void rx_measure(enum rx_stage stage, uint32_t value)
{
    atomic_fetch_add_explicit(&rx_stats[stage], value, memory_order_relaxed);
}

void guition_log_sdio_rx_profile(void)
{
    uint32_t value[RX_STAGE_COUNT];
    for (unsigned i = 0; i < RX_STAGE_COUNT; ++i) {
        value[i] = atomic_exchange_explicit(&rx_stats[i], 0, memory_order_relaxed);
    }
    ESP_LOGI(TAG, "RX profile irq_wait_us=%" PRIu32 " hold_us=%" PRIu32 " irq_pulls=%" PRIu32
             " irq_to_dma_us=%" PRIu32 " dma_us=%" PRIu32 " handoff_us=%" PRIu32
             " no_irq=%" PRIu32 " no_irq_bytes=%" PRIu32 " pulls=%" PRIu32 " wire_bytes=%" PRIu32,
             value[RX_IRQ_WAIT], value[RX_HOLD], value[RX_IRQ_PULLS], value[RX_READY], value[RX_DMA],
             value[RX_HANDOFF], value[RX_NO_IRQ], value[RX_NO_IRQ_BYTES], value[RX_PULLS], value[RX_BYTES]);
}
"""
