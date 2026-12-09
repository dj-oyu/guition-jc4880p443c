"""Apply backpressure when a completed second receive buffer awaits the consumer."""


def fence(bench, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, """#if !H_SDIO_RX_DOUBLE_BUFFERING
// sem to trigger sdio_read_task() from sdio_data_to_rx_buf_task()
// signals that buffer is free to receive more data
static semaphore_handle_t sem_double_buf_read_data;
#endif""", """// Signals that the consumer can accept another filled receive buffer.
static semaphore_handle_t sem_double_buf_read_data;""")
    edit(driver, """#if !H_SDIO_RX_DOUBLE_BUFFERING
	if (sem_double_buf_read_data) {
		g_h.funcs->_h_destroy_semaphore(sem_double_buf_read_data);
		sem_double_buf_read_data = NULL;
	}
#endif""", """	if (sem_double_buf_read_data) {
		g_h.funcs->_h_destroy_semaphore(sem_double_buf_read_data);
		sem_double_buf_read_data = NULL;
	}""")
    edit(driver, """#if !H_SDIO_RX_DOUBLE_BUFFERING
	// create also gives the semaphore, so ready to be taken on first pass through `sdio_read_task()`
	sem_double_buf_read_data = g_h.funcs->_h_create_semaphore(1);
	assert(sem_double_buf_read_data);
#endif""", """	// The initial token allows the first filled buffer to be published.
	sem_double_buf_read_data = g_h.funcs->_h_create_semaphore(1);
	assert(sem_double_buf_read_data);""")
    edit(driver, """#if !H_SDIO_RX_DOUBLE_BUFFERING
			// trigger task to transfer data from co-processor
			g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);
#endif""", """			g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);""")
    edit(driver, """		double_buf.read_index = -1;
#if !H_SDIO_RX_DOUBLE_BUFFERING
		// trigger task to transfer data from co-processor
		g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);
#endif""", """		double_buf.read_index = -1;
		g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);""")
    edit(driver, """#if !H_SDIO_RX_DOUBLE_BUFFERING
		// drain and post to reset single buffer implementation
		while (g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, 0) == ESP_OK);
		g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);
#endif""", """		// Reset the receive-buffer handoff token together with the indices.
		while (g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, 0) == ESP_OK);
		g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);""")
    edit(driver, """		if (double_buf.read_index < 0) {
			double_buf.read_index = double_buf.write_index;""", """#if H_SDIO_RX_DOUBLE_BUFFERING
        // DMA used the other slot. Keep the completed data there until the
        // consumer releases its current slot, with the SDIO bus lock free.
        g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, HOSTED_BLOCK_MAX);
#endif
		if (double_buf.read_index < 0) {
			double_buf.read_index = double_buf.write_index;""")
    edit(driver, """			// don't send data to task, or update write_index
#if !H_SDIO_RX_DOUBLE_BUFFERING
			g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);
#endif""", """			// don't send data to task, or update write_index
			g_h.funcs->_h_post_semaphore(sem_double_buf_read_data);""")


def measure_handoff(bench, sink, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "static semaphore_handle_t sem_double_buf_read_data;",
         """volatile uint32_t bench_handoff_waits, bench_handoff_us;
static semaphore_handle_t sem_double_buf_read_data;""")
    edit(driver, "        g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, HOSTED_BLOCK_MAX);",
         """        if (g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, 0) != ESP_OK) {
            const int64_t start = esp_timer_get_time();
            ++bench_handoff_waits;
            g_h.funcs->_h_get_semaphore(sem_double_buf_read_data, HOSTED_BLOCK_MAX);
            bench_handoff_us += esp_timer_get_time() - start;
        }""")
    edit(driver, '#include "esp_cpu.h"', '#include "esp_cpu.h"\n#include "esp_timer.h"')
    edit(sink, "static uint32_t relay_offset, relay_packets;",
         """static uint32_t relay_offset, relay_packets;
extern volatile uint32_t bench_handoff_waits, bench_handoff_us;
static uint32_t handoff_waits_begin, handoff_us_begin;""")
    edit(sink, "        dma_starts_begin = bench_dma_starts;",
         """        handoff_waits_begin = bench_handoff_waits;
        handoff_us_begin = bench_handoff_us;
        dma_starts_begin = bench_dma_starts;""")
    edit(sink, '    ESP_LOGI("dma_p4",',
         """    ESP_LOGI("sdio_handoff", "waits=%" PRIu32 " guest_us=%" PRIu32,
             bench_handoff_waits - handoff_waits_begin, bench_handoff_us - handoff_us_begin);
    ESP_LOGI("dma_p4",""")
