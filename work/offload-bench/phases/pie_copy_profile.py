"""Compare scalar and PIE copies on the same aligned SDIO packets."""


def instrument(bench, phase, edit, compare, timed=True):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    edit(driver, "// extract packets from the stream and push on to the queue", r'''
#include "esp_cpu.h"

/* Called only with both pointers 16-byte aligned and whole 64-byte groups. */
extern void bench_pie_copy64(void *destination, const void *source, size_t groups);
__asm__(
    ".pushsection .text.bench_pie_copy64,\"ax\",@progbits\n"
    ".p2align 2\n"
    ".global bench_pie_copy64\n"
    ".type bench_pie_copy64,@function\n"
    "bench_pie_copy64:\n"
    "1:\n"
    "esp.vld.128.ip q0, a1, 16\n"
    "esp.vld.128.ip q1, a1, 16\n"
    "esp.vld.128.ip q2, a1, 16\n"
    "esp.vld.128.ip q3, a1, 16\n"
    "esp.vst.128.ip q0, a0, 16\n"
    "esp.vst.128.ip q1, a0, 16\n"
    "esp.vst.128.ip q2, a0, 16\n"
    "esp.vst.128.ip q3, a0, 16\n"
    "addi a2, a2, -1\n"
    "bnez a2, 1b\n"
    "ret\n"
    ".size bench_pie_copy64, .-bench_pie_copy64\n"
    ".popsection\n");

uint32_t bench_copy_packets[3], bench_copy_cycles[3], bench_copy_bytes[3];

static void bench_copy_stream_packet(void *destination, const void *source, size_t size)
{
    unsigned method = 2;
    if (size == 1536 && (((uintptr_t)destination | (uintptr_t)source) & 15u) == 0) {
        method = (bench_copy_packets[0] + bench_copy_packets[1]) & 1u;
    }

    uint32_t start = esp_cpu_get_cycle_count();
    if (method == 1) {
        bench_pie_copy64(destination, source, size / 64);
    } else {
        memcpy(destination, source, size);
    }
    bench_copy_cycles[method] += esp_cpu_get_cycle_count() - start;
    bench_copy_bytes[method] += size;
    ++bench_copy_packets[method];
}

// extract packets from the stream and push on to the queue''')
    edit(driver, "\t\tmemcpy(pkt_rxbuff, buf, packet_size);",
         "\t\tbench_copy_stream_packet(pkt_rxbuff, buf, packet_size);")
    if not compare:
        edit(driver, "        method = (bench_copy_packets[0] + bench_copy_packets[1]) & 1u;", "        method = 1;")
    if not timed:
        edit(driver, "    uint32_t start = esp_cpu_get_cycle_count();\n", "")
        edit(driver, "    bench_copy_cycles[method] += esp_cpu_get_cycle_count() - start;\n", "")
    edit(phase, "    ESP_LOGI(\"dma_p4\",", '''    extern uint32_t bench_copy_packets[3], bench_copy_cycles[3], bench_copy_bytes[3];
    for (unsigned method = 0; method < 3; ++method) {
        static const char *const names[] = {"scalar", "pie", "fallback"};
        ESP_LOGI("pie_p4", "%s packets=%" PRIu32 " bytes=%" PRIu32 " cycles=%" PRIu32,
                 names[method], bench_copy_packets[method], bench_copy_bytes[method], bench_copy_cycles[method]);
    }
    ESP_LOGI("dma_p4",''')
