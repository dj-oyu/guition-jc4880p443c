"""Check whether the stream length is nonzero after a read without a new IRQ."""


def instrument(bench, sink, edit, drain):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "static void sdio_read_task(void const* pvParameters)\n{",
         """volatile uint32_t bench_pending_no_irq, bench_pending_no_irq_max;

static void sdio_read_task(void const* pvParameters)
{""")
    edit(driver, "\t\tif (!pending) {\n\t\t\t// wait for sdio interrupt from slave",
         """        const bool continue_drain = pending;
		if (!pending) {
			// wait for sdio interrupt from slave""")
    edit(driver, "\t\tif (!(BIT(SDIO_INT_NEW_PACKET) & interrupts)) {\n",
         """        const bool packet_irq = (BIT(SDIO_INT_NEW_PACKET) & interrupts) != 0;
        if (!packet_irq && !continue_drain) {
""")
    edit(driver, '\t\t\tESP_LOGD(TAG, "len_from_slave: %ld", len_from_slave);\n\t\t}\n#endif',
         """            if (!packet_irq) {
                ++bench_pending_no_irq;
                if (len_from_slave > bench_pending_no_irq_max) {
                    bench_pending_no_irq_max = len_from_slave;
                }
""" + ("" if drain else """                SDIO_DRV_UNLOCK();
                continue;
""") + """            }
			ESP_LOGD(TAG, "len_from_slave: %ld", len_from_slave);
		}
#endif""")
    edit(sink, "static uint32_t relay_offset, relay_packets;",
         """static uint32_t relay_offset, relay_packets;
extern volatile uint32_t bench_pending_no_irq, bench_pending_no_irq_max;
static uint32_t pending_no_irq_begin;""")
    edit(sink, "        dma_starts_begin = bench_dma_starts;",
         """        pending_no_irq_begin = bench_pending_no_irq;
        bench_pending_no_irq_max = 0;
        dma_starts_begin = bench_dma_starts;""")
    edit(sink, '    ESP_LOGI("dma_p4",',
         """    ESP_LOGI("sdio_pending", "no_irq=%" PRIu32 " max_unread=%" PRIu32,
             bench_pending_no_irq - pending_no_irq_begin, bench_pending_no_irq_max);
    ESP_LOGI("dma_p4",""")
