
"""Temporary LAN/Tailnet comparison for the real P4 viewer."""
from ipaddress import IPv4Address


def instrument(viewer, transport, addresses, edit, rx_ab=False):
    lan, tailnet = map(lambda x: str(IPv4Address(x)), addresses.split(","))
    edit(transport, "typedef struct {", "const char *bench_tcp_address;\n\ntypedef struct {")
    edit(transport, "p4_sdio_socket_open(host, port, timeout_ms)",
         "p4_sdio_socket_open(bench_tcp_address ? bench_tcp_address : host, port, timeout_ms)")
    edit(viewer, 'static const char *TAG = "mjpeg_viewer";',
         'static const char *TAG = "mjpeg_viewer";\nextern const char *bench_tcp_address;\n'
         'static int64_t bench_deadline;')
    edit(viewer, "    while (result == ESP_OK && mjpeg_read_frame_header(&reader, boundary, P4_PANEL_JPEG_CAPACITY, &length)) {",
         "    while (result == ESP_OK && (!bench_deadline || esp_timer_get_time() < bench_deadline) &&\n"
         "           mjpeg_read_frame_header(&reader, boundary, P4_PANEL_JPEG_CAPACITY, &length)) {")
    if rx_ab:
        edit(viewer, 'static int64_t bench_deadline;',
             'static int64_t bench_deadline;\nstatic int64_t bench_stream_us;')
        edit(viewer, '    unsigned interval_frames = 0;',
             '    if (bench_stream_us && result == ESP_OK) {\n'
             '        bench_deadline = esp_timer_get_time() + bench_stream_us;\n'
             '    }\n    unsigned interval_frames = 0;')
        edit(viewer, "    return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;",
             "    if (result == ESP_OK && bench_deadline && esp_timer_get_time() >= bench_deadline) {\n"
             "        return ESP_OK;\n    }\n"
             "    return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;")
        edit(viewer, "void app_main(void)", RX_AB_PROBE + "\nvoid app_main(void)")
        anchor = "    ESP_ERROR_CHECK(load_url(url, sizeof(url)));"
        edit(viewer, anchor, anchor + f"""
    ESP_ERROR_CHECK(p4_sdio_socket_init());
    ESP_LOGI(TAG, "PATH_BENCH camera_tailnet begin");
    bench_stream_us = 20000000;
    for (unsigned attempt = 0; attempt < 18; ++attempt) {{
        bench_deadline = 0;
        if (show_stream(url) == ESP_OK) {{
            ESP_LOGI(TAG, "PATH_BENCH camera_tailnet complete");
            break;
        }}
        vTaskDelay(pdMS_TO_TICKS(2000));
    }}
    bench_stream_us = 0;
    bench_deadline = 0;
    measure_lan_tcp("{lan}");
    ESP_LOGI(TAG, "PATH_BENCH camera_tailnet resume");
""")
        return
    edit(viewer, "void app_main(void)", RAW_PROBE + "\nvoid app_main(void)")
    anchor = "    ESP_ERROR_CHECK(load_url(url, sizeof(url)));"
    edit(viewer, anchor, anchor + f"""
    ESP_ERROR_CHECK(p4_sdio_socket_init());
    ESP_LOGI(TAG, "PATH_BENCH boot");
    vTaskDelay(pdMS_TO_TICKS(25000));
    measure_tcp("lan", "{lan}");
    measure_tcp("tailnet", "{tailnet}");
    ESP_LOGI(TAG, "PATH_BENCH camera_lan begin");
    bench_tcp_address = "{lan}";
    bench_deadline = esp_timer_get_time() + 20000000;
    esp_err_t camera = show_stream(url);
    ESP_LOGI(TAG, "PATH_BENCH camera_lan end %s", esp_err_to_name(camera));
    bench_tcp_address = NULL;
    bench_deadline = 0;
    ESP_LOGI(TAG, "PATH_BENCH camera_tailnet resume");
""")


RAW_PROBE = r"""
static void measure_tcp(const char *name, const char *address)
{
    static uint8_t data[4096];
    ESP_LOGI(TAG, "PATH_BENCH tcp_%s begin", name);
    int error = p4_sdio_socket_open(address, 18765, 10000);
    if (error) {
        ESP_LOGW(TAG, "PATH_BENCH tcp_%s open_error=%d", name, error);
        return;
    }
    int64_t start = esp_timer_get_time();
    int64_t now;
    uint64_t total = 0;
    int count;
    do {
        count = p4_sdio_socket_read(data, sizeof(data), 1000);
        if (count > 0) {
            total += count;
        }
        now = esp_timer_get_time();
    } while (count > 0 && now - start < 8000000);
    p4_sdio_socket_close();
    ESP_LOGI(TAG, "PATH_BENCH tcp_%s dt_us=%" PRId64 " bytes=%" PRIu64 " last_read=%d",
             name, now - start, total, count);
}
"""


RX_AB_PROBE = r"""
void guition_log_sdio_rx_profile(void);

static void measure_lan_tcp(const char *address)
{
    static uint8_t data[4096];
    static uint32_t expected[1024];
    uint32_t word_index = 0;
    size_t expected_offset = sizeof(expected);
    ESP_LOGI(TAG, "PATH_BENCH tcp_lan begin");
    int error = p4_sdio_socket_open(address, 18765, 10000);
    if (error) {
        ESP_LOGW(TAG, "PATH_BENCH tcp_lan open_error=%d", error);
        return;
    }
    guition_log_sdio_rx_profile();
    int64_t start = esp_timer_get_time();
    int64_t now;
    uint64_t total = 0;
    unsigned mismatches = 0;
    int count;
    do {
        count = p4_sdio_socket_read(data, sizeof(data), 1000);
        for (size_t offset = 0; count > 0 && offset < (size_t)count;) {
            if (expected_offset == sizeof(expected)) {
                for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
                    expected[i] = word_index++ * UINT32_C(0x9e3779b1) ^ UINT32_C(0xa5a5a5a5);
                }
                expected_offset = 0;
            }
            size_t step = sizeof(expected) - expected_offset;
            if (step > (size_t)count - offset) {
                step = (size_t)count - offset;
            }
            mismatches += memcmp(data + offset, (const uint8_t *)expected + expected_offset, step) != 0;
            expected_offset += step;
            offset += step;
        }
        if (count > 0) {
            total += count;
        }
        now = esp_timer_get_time();
    } while (count > 0 && now - start < 8000000);
    ESP_LOGI(TAG, "PATH_BENCH tcp_lan dt_us=%" PRId64 " bytes=%" PRIu64 " last_read=%d mismatch_chunks=%u sequence=word32",
             now - start, total, count, mismatches);
    guition_log_sdio_rx_profile();
    p4_sdio_socket_close();
}
"""
